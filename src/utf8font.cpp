#include <string>
#include <iostream>
#include "utf8font.h"
#include "vectorfont.h"
#include "arduino.h"
#include "sd.h"
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include "esp_heap_caps.h"
#include "FastEPD.h"

static constexpr uint16_t kPagedIndexVersion = 0x0400;
static constexpr unsigned kUnicodePages = 256, kGlyphsPerGroup = 32;

struct PagedFontHeader {
    FontIndexHeader base;
    uint16_t page_count;
    uint16_t exception_count;
};

struct FontPage {
    uint16_t first_glyph;
    uint8_t present[32];
};

struct __attribute__((packed)) GlyphGroup {
    uint32_t data_offset;
    uint32_t exceptions;
    uint16_t first_exception;
};

struct GlyphException {
    uint8_t width, x, advance;
};

static_assert(sizeof(PagedFontHeader) == 14 && sizeof(FontPage) == 34 &&
    sizeof(GlyphGroup) == 10 && sizeof(GlyphException) == 3, "FDX layout");

struct PagedFontIndex {
    const uint16_t* directory;
    const FontPage* pages;
    const GlyphGroup* groups;
    const uint8_t* y_offsets;
    const GlyphException* exceptions;
};

struct FontSlot {
    const uint8_t* index;
    size_t index_size;
    FILE* data;
    char path[128];
    const FontSlot* ascii;
    const uint8_t* flash_pixels;
    PagedFontIndex paged;
};

static constexpr uint8_t kLastFont = UTF8FONT_COVER;
static constexpr uint8_t kSdFonts[] = {UTF8FONT_BODY, UTF8FONT_HEADING, UTF8FONT_SMALL, UTF8FONT_COVER};
static FontSlot g_fonts[kLastFont + 1] = {};
static constexpr int kMaxCoverFontPx = 128;
static constexpr uint32_t kFirstAscii = 0x21, kLastAscii = 0x7e;
static constexpr uint32_t kAsciiGlyphs = kLastAscii - kFirstAscii + 1;
static uint8_t g_active_font = UTF8FONT_BODY;
#define g_font_index      (g_fonts[g_active_font].index)
#define g_font_index_size (g_fonts[g_active_font].index_size)
#define g_font_data       (g_fonts[g_active_font].data)
#define g_font_path       (g_fonts[g_active_font].path)
static void (*g_set_pixel)(int px, int py, uint8_t color) = nullptr;
static utf8font_get_mode_fn g_get_mode = nullptr;
static bool g_blend_existing_background = false;
static int g_rotation = 0;
static int g_native_width = 0;
static int g_native_height = 0;


// Scoped by the styled draw API; cached source pixels remain unchanged.
static uint8_t g_synthetic_style = 0;
static bool g_ink_only = false;

static bool validate_paged_font(FontSlot& slot);
static void bind_flash_ascii(FontSlot& slot);
static void glyph_cache_clear();
static int synthetic_bold_width(int height) {
    return (g_synthetic_style & UTF8FONT_STYLE_BOLD) ? max(1, (height + 15) / 30) : 0;
}
static int synthetic_row_shift(int row, int height) {
    if (!(g_synthetic_style & UTF8FONT_STYLE_ITALIC)) return 0;
    // tan(12 degrees) ~= 0.2126, centered on the em including bearings.
    const int shift = (height - 1 - 2 * row) * 1063;
    return shift >= 0 ? (shift + 5000) / 10000 : -((-shift + 5000) / 10000);
}
static uint8_t synthetic_pixel(const uint8_t* row, int col, int width, int bold) {
    uint8_t result = 15;
    for (int k = 0; k <= bold; ++k) {
        const int sx = col - k;
        if (sx < 0 || sx >= width) continue;
        const uint8_t v = row[sx >> 1];
        result = min(result, (uint8_t)((sx & 1) ? (v & 15) : (v >> 4)));
    }
    return result;
}

// ── 字形缓存（按字节预算的 LRU 双向链表） ──
#define GLYPH_CACHE_MAX_BYTES (512 * 1024)  // 512KB 上限

typedef struct GlyphCacheEntry {
    uint8_t font_id;
    uint16_t cp;
    uint16_t data_size;
    uint8_t* data;                  // ps_malloc 的字形位图
    struct GlyphCacheEntry* prev;
    struct GlyphCacheEntry* next;
} GlyphCacheEntry;

static GlyphCacheEntry* g_cache_head = nullptr;  // 最近使用 (MRU)
static GlyphCacheEntry* g_cache_tail = nullptr;  // 最久未用 (LRU)
static size_t g_cache_bytes = 0;

// 将节点移到链表头部（标记为最近使用）
static void cache_move_to_head(GlyphCacheEntry* e) {
    if (e == g_cache_head) return;
    // 从当前位置摘除
    if (e->prev) e->prev->next = e->next;
    if (e->next) e->next->prev = e->prev;
    if (e == g_cache_tail) g_cache_tail = e->prev;
    // 插入头部
    e->prev = nullptr;
    e->next = g_cache_head;
    if (g_cache_head) g_cache_head->prev = e;
    g_cache_head = e;
    if (!g_cache_tail) g_cache_tail = e;
}

// 淘汰最旧的节点，直到缓存字节数 <= max_bytes
static void cache_evict(size_t max_bytes) {
    while (g_cache_tail && g_cache_bytes > max_bytes) {
        GlyphCacheEntry* victim = g_cache_tail;
        // 摘除尾节点
        g_cache_tail = victim->prev;
        if (g_cache_tail) g_cache_tail->next = nullptr;
        else g_cache_head = nullptr;
        // 释放
        g_cache_bytes -= victim->data_size;
        free(victim->data);
        free(victim);
    }
}

static uint8_t* glyph_cache_get(uint32_t cp, uint16_t* out_size) {
    for (GlyphCacheEntry* e = g_cache_head; e; e = e->next) {
        if (e->font_id == g_active_font && e->cp == cp && e->data) {
            cache_move_to_head(e);
            *out_size = e->data_size;
            return e->data;
        }
    }
    return nullptr;
}

// Ownership transfers only on success; the caller can still draw on OOM.
static bool glyph_cache_put(uint32_t cp, uint8_t* data, uint16_t size) {
    // 如果已存在同码点，先删旧
    for (GlyphCacheEntry* e = g_cache_head; e; e = e->next) {
        if (e->font_id == g_active_font && e->cp == cp && e->data) {
            g_cache_bytes -= e->data_size;
            free(e->data);
            e->data = data;
            e->data_size = size;
            g_cache_bytes += size;
            cache_move_to_head(e);
            cache_evict(GLYPH_CACHE_MAX_BYTES);
            return true;
        }
    }
    // 新建节点（节点本身用 malloc，字形位图已在 PSRAM）
    GlyphCacheEntry* e = (GlyphCacheEntry*)malloc(sizeof(GlyphCacheEntry));
    if (!e) return false;
    e->font_id = g_active_font;
    e->cp = cp;
    e->data_size = size;
    e->data = data;
    e->prev = nullptr;
    e->next = g_cache_head;
    if (g_cache_head) g_cache_head->prev = e;
    g_cache_head = e;
    if (!g_cache_tail) g_cache_tail = e;
    g_cache_bytes += size;
    cache_evict(GLYPH_CACHE_MAX_BYTES);
    return true;
}

// 从 SD 读取 .fdx 索引到 PSRAM，后续所有查表都只用内存
static bool load_font_index_internal(uint8_t font_id, const char* idx_path) {
    FILE* f = fopen(idx_path, "rb");
    if (!f) {
        Serial.printf("无法打开索引文件: %s\n", idx_path);
        return false;
    }

    fseek(f, 0, SEEK_END);     // 文件指针移到末尾
    size_t file_size = ftell(f); // 取当前位置 = 文件大小
    fseek(f, 0, SEEK_SET);     // 再回到文件开头，准备读取

    uint8_t* buffer = (uint8_t*)ps_malloc(file_size);
    if (!buffer) {
        Serial.println("PSRAM 分配失败！");
        fclose(f);
        return false;
    }

    size_t bytes_read = fread(buffer, 1, file_size, f);
    fclose(f);

    if (bytes_read != file_size) {
        Serial.println("索引文件读取不完整！");
        free(buffer);
        return false;
    }

    g_fonts[font_id].index = buffer;
    g_fonts[font_id].index_size = file_size;
    Serial.printf("字库索引已加载到 PSRAM，font=%u 大小: %u 字节\n",
                  (unsigned)font_id, (unsigned)file_size);
    return true;
}

// 初始化字库：加载索引(.fdx)到 PSRAM，并打开字形数据文件(.fnt)
bool utf8font_init(const char* idx_path, const char* fnt_path) {
    utf8font_deinit();
    return utf8font_load_font(UTF8FONT_BODY, idx_path, fnt_path);
}

bool utf8font_load_font(uint8_t font_id, const char* idx_path,
                        const char* fnt_path) {
    if ((font_id != UTF8FONT_BODY && font_id != UTF8FONT_HEADING &&
         font_id != UTF8FONT_SMALL && font_id != UTF8FONT_COVER) || !idx_path || !fnt_path) return false;
    FontSlot& slot = g_fonts[font_id];
    if (slot.index) glyph_cache_clear();
    if (slot.data) fclose(slot.data);
    free((void*)slot.index);
    memset(&slot, 0, sizeof(slot));
    if (!load_font_index_internal(font_id, idx_path)) return false;
    strncpy(slot.path, fnt_path, sizeof(slot.path) - 1);
    slot.data = fopen(slot.path, "rb");
    if (!slot.data) {
        Serial.printf("无法打开字形数据文件: %s\n", fnt_path);
        free((void*)slot.index);
        memset(&slot, 0, sizeof(slot));
        return false;
    }
    const auto* hdr = reinterpret_cast<const FontIndexHeader*>(slot.index);
    const bool valid = slot.index_size >= 8 &&
        ((hdr->version == 0x0200) ||
         (hdr->version == 0x0300 && slot.index_size >= sizeof(*hdr)) ||
         (hdr->version == kPagedIndexVersion && validate_paged_font(slot)));
    if (!valid) {
        Serial.printf("字库索引无效 font=%u\n", (unsigned)font_id);
        fclose(slot.data);
        free((void*)slot.index);
        memset(&slot, 0, sizeof(slot));
        return false;
    }
    bind_flash_ascii(slot);
    return true;
}

bool utf8font_select_font(uint8_t font_id) {
    if (!utf8font_font_loaded(font_id)) return false;
    g_active_font = font_id;
    return true;
}

bool utf8font_load_reader_small() {
    return utf8font_font_height(UTF8FONT_SMALL) == READER_SMALL_FONT_PX ||
        utf8font_load_font(UTF8FONT_SMALL, "/sdcard/font/default_font_72.fdx",
                          "/sdcard/font/default_font_72.fnt");
}

void utf8font_prepare_cover_bitmap(int em) {
    if (em < 1 || em > kMaxCoverFontPx) return;
    for (uint8_t id : kSdFonts) if (utf8font_font_height(id) == em) return;
    char index[48], bitmap[48];
    snprintf(index, sizeof(index), "/sdcard/font/default_font_%d.fdx", em);
    snprintf(bitmap, sizeof(bitmap), "/sdcard/font/default_font_%d.fnt", em);
    FILE* f = fopen(index, "rb");
    if (!f) return;
    fclose(f);
    f = fopen(bitmap, "rb");
    if (!f) return;
    fclose(f);
    utf8font_load_font(UTF8FONT_COVER, index, bitmap);
}

uint8_t utf8font_current_font() { return g_active_font; }

bool utf8font_font_loaded(uint8_t font_id) {
    return font_id <= kLastFont && g_fonts[font_id].index &&
        (g_fonts[font_id].data || g_fonts[font_id].flash_pixels);
}

int utf8font_font_height(uint8_t font_id) {
    if (!utf8font_font_loaded(font_id)) return 0;
    const FontIndexHeader* hdr =
        (const FontIndexHeader*)g_fonts[font_id].index;
    return hdr ? hdr->glyph_height : 0;
}

// 释放字库资源
void utf8font_deinit() {
    for (unsigned id : kSdFonts) {
        FontSlot& slot = g_fonts[id];
        if (slot.data) fclose(slot.data);
        free((void*)slot.index);
        memset(&slot, 0, sizeof(slot));
    }
    g_active_font = UTF8FONT_BODY;
    utf8font_trim_glyph_cache();
}


// 工具函数：根据 UTF-8 首字节，计算这个字符的总字节数
uint8_t utf8_char_length(uint8_t first_byte) {
    if (first_byte < 0x80) return 1;                // ASCII
    if (first_byte >= 0xC2 && first_byte <= 0xDF) return 2; // 2字节，排除 0xC0、0xC1
    if (first_byte >= 0xE0 && first_byte <= 0xEF) return 3; // 3字节
    if (first_byte >= 0xF0 && first_byte <= 0xF4) return 4; // 4字节，上限 0xF4
    return 0; // 非法首字节
}

/**
 * 将 UTF-8 多字节序列解码为 Unicode 码点。
 * @param s     指向 UTF-8 字符的第一个字节
 * @param len   该字符占用的字节数（可由 UTF-8 首字节计算得出）
 * @return      解码出的 Unicode 码点；如果序列无效，返回 0xFFFD（替换字符）
 */
uint32_t decode_utf8_to_codepoint(const char* s, uint8_t len) {
    if (!s || len < 1 || len > 4) return 0xfffd;
    const uint8_t* p = (const uint8_t*)s;
    uint32_t cp = 0;

    if (len == 1) {
        // ASCII
        return p[0] < 0x80 ? p[0] : 0xfffd;
    }

    // 检查首字节的合法前缀
    if ((len == 2 && (*p & 0xE0) != 0xC0) ||
        (len == 3 && (*p & 0xF0) != 0xE0) ||
        (len == 4 && (*p & 0xF8) != 0xF0)) {
        return 0xFFFD; // 无效首字节
    }

    // 提取首字节中的有效数据位
    if (len == 2) cp = *p & 0x1F;
    else if (len == 3) cp = *p & 0x0F;
    else if (len == 4) cp = *p & 0x07;

    // 依次提取后续字节的低 6 位
    for (uint8_t i = 1; i < len; ++i) {
        if ((p[i] & 0xC0) != 0x80) {
            return 0xFFFD; // 无效后续字节
        }
        cp = (cp << 6) | (p[i] & 0x3F);
    }

    const uint32_t minimum[] = {0, 0, 0x80, 0x800, 0x10000};
    if (cp < minimum[len] || cp > 0x10ffff ||
        (cp >= 0xd800 && cp <= 0xdfff)) return 0xfffd;
    return cp;
}

static uint32_t read_u32(const uint8_t* p) {
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static uint32_t lower_bits(unsigned bits) {
    return (uint32_t{1} << bits) - 1;
}

static bool validate_paged_font(FontSlot& slot) {
    const uint8_t* bytes = slot.index;
    if (slot.index_size < sizeof(PagedFontHeader)) return false;
    const auto& header = *reinterpret_cast<const PagedFontHeader*>(bytes);
    const unsigned count = header.base.glyph_count;
    const unsigned height = header.base.glyph_height;
    if (!count || !height || height > UINT8_MAX || header.base.bpp != 4 ||
        !header.base.space_advance || header.base.space_advance > UINT8_MAX ||
        !header.page_count || header.page_count > kUnicodePages ||
        header.exception_count > count) return false;
    const unsigned group_count = (count + kGlyphsPerGroup - 1) / kGlyphsPerGroup;
    const size_t expected = sizeof(header) + kUnicodePages * sizeof(uint16_t) +
        header.page_count * sizeof(FontPage) + group_count * sizeof(GlyphGroup) +
        count + header.exception_count * sizeof(GlyphException);
    if (slot.index_size != expected) return false;

    PagedFontIndex index{};
    index.directory = reinterpret_cast<const uint16_t*>(bytes + sizeof(header));
    index.pages = reinterpret_cast<const FontPage*>(index.directory + kUnicodePages);
    index.groups = reinterpret_cast<const GlyphGroup*>(index.pages + header.page_count);
    index.y_offsets = reinterpret_cast<const uint8_t*>(index.groups + group_count);
    index.exceptions = reinterpret_cast<const GlyphException*>(index.y_offsets + count);

    unsigned page_count = 0, glyph_count = 0;
    for (unsigned i = 0; i < kUnicodePages; ++i) {
        if (index.directory[i] == UINT16_MAX) continue;
        if (page_count >= header.page_count || index.directory[i] != page_count) return false;
        const FontPage& page = index.pages[page_count++];
        if (page.first_glyph != glyph_count) return false;
        unsigned present = 0;
        for (unsigned j = 0; j < sizeof(page.present); j += 4)
            present += __builtin_popcount(read_u32(page.present + j));
        if (!present) return false;
        glyph_count += present;
    }
    if (page_count != header.page_count || glyph_count != count) return false;

    const unsigned pitch = (height + 1) / 2;
    unsigned ex = 0;
    uint32_t bytes_used = 0;
    for (unsigned i = 0; i < group_count; ++i) {
        const GlyphGroup& group = index.groups[i];
        const unsigned n = min(kGlyphsPerGroup, count - i * kGlyphsPerGroup);
        const uint32_t mask = group.exceptions;
        const unsigned exceptions = __builtin_popcount(mask);
        if (group.data_offset != bytes_used || group.first_exception != ex ||
            ex + exceptions > header.exception_count || (n < 32 && (mask >> n))) return false;
        unsigned pitches = (n - exceptions) * pitch;
        for (unsigned j = 0; j < exceptions; ++j) {
            const unsigned width = index.exceptions[ex++].width;
            if (!width) return false;
            pitches += (width + 1) / 2;
        }
        bytes_used += pitches * height;
    }
    if (ex != header.exception_count || fseek(slot.data, 0, SEEK_END) != 0 ||
        ftell(slot.data) != (long)bytes_used) return false;
    slot.paged = index;
    return true;
}

const FontIndexHeader* utf8font_header() {
    if (g_font_index_size < 8) return nullptr;
    return reinterpret_cast<const FontIndexHeader*>(g_font_index);
}

static uint32_t paged_glyph(const FontSlot& slot, uint16_t cp, GlyphInfo& glyph,
                            bool locate_bitmap) {
    const auto& index = slot.paged;
    const unsigned page_id = index.directory[cp >> 8];
    if (page_id == UINT16_MAX) return 0;
    const FontPage& page = index.pages[page_id];
    const unsigned low = cp & 255;
    const unsigned word = low / 32, bit = low % 32;
    const uint32_t present = read_u32(page.present + word * 4);
    if (!(present & (uint32_t{1} << bit))) return 0;
    unsigned ordinal = page.first_glyph + __builtin_popcount(present & lower_bits(bit));
    for (unsigned i = 0; i < word; ++i)
        ordinal += __builtin_popcount(read_u32(page.present + i * 4));

    const auto height = (uint8_t)utf8font_header()->glyph_height;
    const GlyphGroup& group = index.groups[ordinal / kGlyphsPerGroup];
    const unsigned pos = ordinal % kGlyphsPerGroup;
    const unsigned earlier = __builtin_popcount(group.exceptions & lower_bits(pos));
    const GlyphException* exceptions = index.exceptions + group.first_exception;
    GlyphException metrics{height, 0, height};
    if (group.exceptions & (uint32_t{1} << pos)) metrics = exceptions[earlier];
    uint32_t offset = 0;
    if (locate_bitmap) {
        unsigned pitches = (pos - earlier) * ((height + 1) / 2);
        for (unsigned i = 0; i < earlier; ++i)
            pitches += (exceptions[i].width + 1) / 2;
        offset = group.data_offset + pitches * height;
    }
    glyph = {cp, offset, metrics.width,
             metrics.x, index.y_offsets[ordinal], metrics.advance};
    return ((metrics.width + 1) / 2) * height;
}

static bool is_printable_ascii(uint32_t cp) {
    return cp >= kFirstAscii && cp <= kLastAscii;
}

static const GlyphInfo* legacy_glyphs(const FontSlot& slot, uint16_t& count) {
    if (slot.index_size < 8) return nullptr;
    const auto* hdr = reinterpret_cast<const FontIndexHeader*>(slot.index);
    const unsigned header_size = hdr->version == 0x0200 ? 8 : sizeof(FontIndexHeader);
    count = hdr->glyph_count;
    if (slot.index_size < header_size + count * sizeof(GlyphInfo) + sizeof(uint32_t))
        return nullptr;
    return reinterpret_cast<const GlyphInfo*>(slot.index + header_size);
}

static uint32_t stored_glyph(uint32_t cp, GlyphInfo& glyph, bool locate_bitmap = true) {
    if (cp > UINT16_MAX) return 0;
    const FontSlot& slot = g_fonts[g_active_font];
    if (slot.ascii && is_printable_ascii(cp)) {
        const auto* data = slot.ascii->index + sizeof(FontIndexHeader);
        const auto* records = reinterpret_cast<const GlyphInfo*>(data);
        const unsigned i = cp - kFirstAscii;
        glyph = records[i];
        const uint32_t end = i + 1 < kAsciiGlyphs ? records[i + 1].data_offset :
            read_u32(data + kAsciiGlyphs * sizeof(GlyphInfo));
        return end - glyph.data_offset;
    }
    if (!slot.data) return 0;
    if (slot.paged.directory) return paged_glyph(slot, (uint16_t)cp, glyph, locate_bitmap);

    uint16_t count = 0;
    const GlyphInfo* glyphs = legacy_glyphs(slot, count);
    if (!glyphs) return 0;
    unsigned low = 0, high = count;
    while (low < high) {
        const unsigned mid = low + (high - low) / 2;
        if (glyphs[mid].codepoint < cp) low = mid + 1;
        else high = mid;
    }
    if (low == count || glyphs[low].codepoint != cp) return 0;
    glyph = glyphs[low];
    const uint32_t end = low + 1 < count ? glyphs[low + 1].data_offset :
        read_u32(reinterpret_cast<const uint8_t*>(glyphs + count));
    return end >= glyph.data_offset ? end - glyph.data_offset : 0;
}

bool utf8font_find_glyph(uint32_t cp, GlyphInfo* out) {
    GlyphInfo glyph{};
    if (!stored_glyph(cp, glyph)) return false;
    if (out) *out = glyph;
    return true;
}

int utf8font_flash_ascii_size(Utf8FontId font_id) {
    static constexpr int sizes[] = {40, 60, 80, 72, 100, 120};
    return font_id >= UTF8FONT_ASCII_40 && font_id <= UTF8FONT_ASCII_120
        ? sizes[font_id - UTF8FONT_ASCII_40] : 0;
}

bool utf8font_register_flash_ascii(Utf8FontId font_id, const uint8_t* index,
    size_t index_size, const uint8_t* pixels, size_t pixel_size) {
    const int em = utf8font_flash_ascii_size(font_id);
    if (!em ||
        !index || reinterpret_cast<uintptr_t>(index) % alignof(FontIndexHeader) ||
        !pixels || index_size != sizeof(FontIndexHeader) +
            kAsciiGlyphs * sizeof(GlyphInfo) + sizeof(uint32_t)) return false;
    FontSlot& slot = g_fonts[font_id];
    if (slot.index) return false;
    const FontIndexHeader* header = reinterpret_cast<const FontIndexHeader*>(index);
    if (header->version != 0x0300 || header->glyph_count != kAsciiGlyphs ||
        header->glyph_height != em || header->bpp != 4 ||
        !header->space_advance || header->space_advance > em) return false;
    const uint32_t end = read_u32(index + index_size - sizeof(uint32_t));
    if (end != pixel_size) return false;
    const GlyphInfo* glyphs = reinterpret_cast<const GlyphInfo*>(index + sizeof(*header));
    if (glyphs[0].data_offset != 0) return false;
    for (uint32_t i = 0; i < kAsciiGlyphs; ++i) {
        const GlyphInfo& glyph = glyphs[i];
        const uint32_t next = i + 1 < kAsciiGlyphs ? glyphs[i + 1].data_offset : end;
        const uint32_t pitch = (glyph.glyph_width + 1) / 2;
        if (glyph.codepoint != kFirstAscii + i || !pitch || !glyph.advance_width ||
            next <= glyph.data_offset || next > end) return false;
        const uint32_t length = next - glyph.data_offset;
        if (length > pitch * em || length % pitch != 0) return false;
    }
    slot.index = index;
    slot.index_size = index_size;
    slot.ascii = &slot;
    slot.flash_pixels = pixels;
    for (unsigned id : kSdFonts)
        if (g_fonts[id].index) bind_flash_ascii(g_fonts[id]);
    return true;
}

static void bind_flash_ascii(FontSlot& slot) {
    const auto* header = reinterpret_cast<const FontIndexHeader*>(slot.index);
    for (uint8_t id = UTF8FONT_ASCII_40; id <= UTF8FONT_ASCII_120; ++id) {
        if (utf8font_font_height(id) == header->glyph_height) {
            slot.ascii = &g_fonts[id];
            return;
        }
    }
}

static const uint8_t* flash_glyph_pixels(const GlyphInfo& glyph) {
    const FontSlot* ascii = g_fonts[g_active_font].ascii;
    return ascii && is_printable_ascii(glyph.codepoint)
        ? ascii->flash_pixels + glyph.data_offset : nullptr;
}


bool utf8font_is_line_break(uint32_t cp) {
    return cp == '\n' || cp == 0x0085 || cp == 0x2028 || cp == 0x2029;
}

bool utf8font_is_ignorable(uint32_t cp) {
    return cp == '\r' || cp == '\v' || cp == 0x00AD ||
           cp == 0x061C || cp == 0x180E ||
           (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x202A && cp <= 0x202E) ||
           (cp >= 0x2060 && cp <= 0x2064) ||
           (cp >= 0x2066 && cp <= 0x206F) || cp == 0xFEFF;
}

// Return -1 for a visible glyph, otherwise the blank advance.  Exact Unicode
// spacing metrics are unnecessary for this bitmap renderer; use full, half,
// and narrow-em buckets so uncommon spaces degrade cleanly instead of showing
// a missing-glyph box.
static int unicode_blank_advance(uint32_t cp, int em) {
    em = max(1, em);
    if (utf8font_is_line_break(cp) || utf8font_is_ignorable(cp) ||
        cp == '\f') return 0;
    if (cp == 0x2001 || cp == 0x2003 || cp == 0x3000)
        return em;
    if ((cp >= 0x2004 && cp <= 0x2006) ||
        (cp >= 0x2008 && cp <= 0x200A) ||
        cp == 0x202F || cp == 0x205F)
        return max(1, em / 4);
    if (cp == 0x20 || cp == 0x00A0) {
        const FontSlot& slot = g_fonts[g_active_font];
        const FontSlot& source = slot.ascii ? *slot.ascii : slot;
        const auto* hdr = reinterpret_cast<const FontIndexHeader*>(source.index);
        if (hdr && source.index_size >= sizeof(FontIndexHeader) &&
            hdr->version != 0x0200 && hdr->space_advance)
            return min(255, (int)hdr->space_advance);
        return max(1, em / 2);
    }
    if (cp == 0x1680 || cp == 0x2000 || cp == 0x2002 || cp == 0x2007)
        return max(1, em / 2);
    return -1;
}

// 获取字形的 advance_width，用于排版
uint8_t get_glyph_adv_width(uint32_t cp) {
    const FontIndexHeader* hdr = utf8font_header();
    if (!hdr) return 0;
    const int blank = unicode_blank_advance(cp, hdr->glyph_height);
    if (blank >= 0) return (uint8_t)min(255, blank);
    if (cp == 0x09) return (uint8_t)min(255, (int)hdr->glyph_height * 2);
    GlyphInfo gi{};
    // Missing characters occupy one full em. The drawing paths render a
    // generated box-and-cross placeholder using the same advance.
    if (!stored_glyph(cp, gi, false))
        return (uint8_t)min(255, max(1, (int)hdr->glyph_height));
    return gi.advance_width;
}

// 从 .fnt 读取某个字形的 4bpp 位图数据（带缓存）
bool utf8font_read_glyph(uint32_t cp, uint8_t* out_buf, size_t buf_len, GlyphInfo* out_info) {
    GlyphInfo glyph{};
    const GlyphInfo* gi = &glyph;
    const uint32_t data_size = stored_glyph(cp, glyph);
    if (data_size == 0 || data_size > UINT16_MAX) return false;
    if (!out_buf || buf_len < data_size) return false;

    if (out_info) {
        *out_info = *gi;
    }

    if (const uint8_t* mapped = flash_glyph_pixels(*gi)) {
        memcpy(out_buf, mapped, data_size);
        return true;
    }
    if (!g_font_data) return false;

    // 查缓存
    uint16_t sz;
    uint8_t* cached = glyph_cache_get(cp, &sz);
    if (cached && sz == data_size) {
        memcpy(out_buf, cached, sz);
        return true;
    }

    // 缓存未命中，从SD读取
    if (fseek(g_font_data, gi->data_offset, SEEK_SET) != 0) return false;
    size_t n = fread(out_buf, 1, data_size, g_font_data);
    if (n != data_size) return false;

    // 存入缓存
    uint8_t* copy = (uint8_t*)ps_malloc(data_size);
    if (copy) {
        memcpy(copy, out_buf, data_size);
        if (!glyph_cache_put(cp, copy, (uint16_t)data_size)) free(copy);
    }
    return true;
}

// Buffer renderers are synchronous and cannot evict the glyph while drawing.
// Borrow cache hits directly; on a miss the decoded allocation becomes the
// cache entry. If its node cannot be allocated, retain it just for this draw.
// The public pixel-callback path keeps its copy because callbacks may reenter.
class GlyphBitmap {
public:
    const uint8_t* data;
    GlyphBitmap(uint32_t cp, const GlyphInfo* gi, uint32_t size)
        : data(nullptr), owned(nullptr) {
        if (!gi || !size || size > UINT16_MAX) return;
        data = flash_glyph_pixels(*gi);
        if (data || !g_font_data) return;
        uint16_t cached_size = 0;
        const uint8_t* cached = glyph_cache_get(cp, &cached_size);
        if (cached && cached_size == size) { data = cached; return; }
        owned = (uint8_t*)ps_malloc(size);
        if (!owned) return;
        if (fseek(g_font_data, gi->data_offset, SEEK_SET) != 0 ||
            fread(owned, 1, size, g_font_data) != size) return;
        data = owned;
        if (glyph_cache_put(cp, owned, (uint16_t)size)) owned = nullptr;
    }
    ~GlyphBitmap() { free(owned); }
    GlyphBitmap(const GlyphBitmap&) = delete;
    GlyphBitmap& operator=(const GlyphBitmap&) = delete;
private:
    uint8_t* owned;
};

static void glyph_cache_clear() {
    GlyphCacheEntry* e = g_cache_head;
    while (e) {
        GlyphCacheEntry* next = e->next;
        if (e->data) free(e->data);
        free(e);
        e = next;
    }
    g_cache_head = nullptr;
    g_cache_tail = nullptr;
    g_cache_bytes = 0;
}

int utf8font_measure_text(const char* str) {
    if (!str) return 0;
    int width = 0;
    int line_width = 0;
    const char* p = str;
    while (*p) {
        if (*p == '\n') {
            if (line_width > width) width = line_width;
            line_width = 0;
            ++p;
            continue;
        }
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) {
            ++p;
            continue;
        }
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) {
            if (line_width > width) width = line_width;
            line_width = 0;
            p += len;
            continue;
        }
        line_width += get_glyph_adv_width(cp);
        p += len;
    }
    return line_width > width ? line_width : width;
}

void utf8font_trim_glyph_cache() {
    glyph_cache_clear();
    vectorfont_close();
}

// 设置像素回调，用于简化绘制入口
void utf8font_set_pixel_callback(void (*set_pixel)(int px, int py, uint8_t color)) {
    g_set_pixel = set_pixel;
}

static int glyph_render_rows(const GlyphInfo* gi, const uint8_t* glyph_data,
                             uint32_t data_size, int bytes_per_row) {
    if (!gi || !glyph_data || gi->glyph_width == 0 || bytes_per_row <= 0) {
        return 0;
    }

    // Offset moves the destination; it must not shorten the source bitmap.
    // Ignore the unused low nibble on odd-width rows while locating the last
    // row that contains actual (non-white) glyph coverage.
    const int stored_rows = (int)data_size / bytes_per_row;
    for (int row = stored_rows - 1; row >= 0; --row) {
        const uint8_t* src = glyph_data + row * bytes_per_row;
        for (int col = 0; col < gi->glyph_width; ++col) {
            const uint8_t packed = src[col >> 1];
            const uint8_t pixel =
                (col & 1) ? (packed & 0x0F) : (packed >> 4);
            if (pixel != 0x0F) return row + 1;
        }
    }
    return 0;
}

static bool draw_cover_bitmap(uint32_t cp, const GlyphInfo& glyph, uint32_t length,
                             int em, int x, int baseline,
                             const VectorFontSurface& surface) {
    const int pitch = (glyph.glyph_width + 1) / 2;
    if (!pitch || length % pitch != 0) return false;
    const GlyphBitmap bitmap(cp, &glyph, length);
    if (!bitmap.data) return false;
    const int rows = length / pitch;
    const int left = x + glyph.glyph_offset_width;
    const int top = baseline - (em * 85 + 99) / 100 + glyph.glyph_offset_height;
    const int first_col = max(0, -left), last_col = min(int(glyph.glyph_width), surface.width - left);
    for (int dy = max(0, -top); dy < min(rows, surface.height - top); ++dy) {
        const uint8_t* row = bitmap.data + dy * pitch;
        int run_start = first_col;
        int run_color = 15;
        for (int dx = first_col; dx < last_col; ++dx) {
            const int gray = (dx & 1) ? row[dx / 2] & 15 : row[dx / 2] >> 4;
            if (gray == run_color) continue;
            if (run_color < 15) surface.span(surface.context, left + run_start, top + dy,
                                             dx - run_start, run_color);
            run_start = dx;
            run_color = gray;
        }
        if (run_color < 15) surface.span(surface.context, left + run_start, top + dy,
                                         last_col - run_start, run_color);
    }
    return true;
}

int utf8font_cover_bitmap(uint32_t cp, int em, int x, int baseline,
                          const VectorFontSurface* surface) {
    if (em < 1 || em > kMaxCoverFontPx || cp > UINT16_MAX || (surface && !surface->span)) return -1;
    if (utf8font_is_ignorable(cp)) return 0;
    const uint8_t previous = g_active_font;
    const bool ascii = is_printable_ascii(cp) || cp == ' ';
    int advance = -1;
    for (uint8_t id = 0; id <= kLastFont; ++id) {
        if ((!ascii && !g_fonts[id].data) || utf8font_font_height(id) != em) continue;
        g_active_font = id;
        const int blank = unicode_blank_advance(cp, em);
        if (blank >= 0) { advance = blank; break; }
        GlyphInfo glyph{};
        const uint32_t bytes = stored_glyph(cp, glyph, surface != nullptr);
        if (!bytes || (surface && !draw_cover_bitmap(cp, glyph, bytes, em, x, baseline, *surface))) continue;
        advance = glyph.advance_width;
        break;
    }
    g_active_font = previous;
    return advance;
}

static uint8_t missing_glyph_advance(const FontIndexHeader* hdr);
static bool missing_glyph_mark(int col, int row, int side, int height,
                               int inset, int stroke);
static uint8_t draw_missing_glyph_buf(int x, int y, uint8_t* buf,
                                      int buf_w, int buf_h, int mode,
                                      bool inverted);

static const uint8_t* vector_glyph(uint32_t cp, int em, GlyphInfo& info) {
    const uint8_t* pixels = vectorfont_reader_glyph(cp, em);
    if (pixels) info = {0, 0, (uint8_t)em, 0, 0, (uint8_t)em};
    return pixels;
}

// 通过回调绘制单个字形（4bpp 灰度值 0..15）
uint8_t utf8font_draw_glyph(uint32_t cp, int x, int y, void (*set_pixel)(int px, int py, uint8_t color)) {
    if (!set_pixel) return 0;
    const FontIndexHeader* hdr = utf8font_header();
    if (!hdr) return 0;
    const int blank = unicode_blank_advance(cp, hdr->glyph_height);
    if (blank >= 0) return (uint8_t)min(255, blank);
    GlyphInfo info{};
    const GlyphInfo* gi = &info;
    uint32_t data_size = stored_glyph(cp, info);
    const uint8_t* fallback = data_size ? nullptr : vector_glyph(cp, hdr->glyph_height, info);
    if (!data_size && !fallback) {
        const uint8_t advance = missing_glyph_advance(hdr);
        const int height = hdr->glyph_height;
        const int inset = max(1, height / 16);
        const int stroke = max(1, height / 32);
        for (int row = 0; row < height; ++row)
            for (int col = 0; col < advance; ++col)
                if (missing_glyph_mark(col, row, advance, height, inset, stroke))
                    set_pixel(x + col, y + row, 0);
        return advance;
    }

    if (fallback) data_size = hdr->glyph_height * ((info.glyph_width + 1) / 2);
    const uint8_t* buf = fallback ? nullptr : flash_glyph_pixels(*gi);
    uint8_t* owned = nullptr;
    if (!buf) {
        owned = (uint8_t*)ps_malloc(data_size);
        if (!owned) return 0;
        // Callbacks may reenter the renderer and invalidate the vector cell.
        if (fallback) memcpy(owned, fallback, data_size);
        else if (!utf8font_read_glyph(cp, owned, data_size, nullptr)) {
            free(owned);
            return 0;
        }
        buf = owned;
    }

    int w = gi->glyph_width;
    int bytes_per_row = (w + 1) / 2;
    int h = glyph_render_rows(gi, buf, data_size, bytes_per_row);
    for (int row = 0; row < h; row++) {
        const uint8_t* p = buf + row * bytes_per_row;
        for (int col = 0; col < w; col++) {
            uint8_t v = p[col >> 1];
            uint8_t pix = (col & 1) ? (v & 0x0F) : (v >> 4);
            if (fallback && pix == 15) continue;
            set_pixel(x + col + gi->glyph_offset_width,
                      y + row + gi->glyph_offset_height,
                      pix);
        }
    }

    free(owned);
    return gi->advance_width;
}

// 使用已注册的回调绘制单字
uint8_t utf8font_draw_glyph_at(uint32_t cp, int x, int y) {
    return utf8font_draw_glyph(cp, x, y, g_set_pixel);
}

// 旋转支持：设置旋转角度和本地分辨率
void utf8font_set_display_rotation(int angle, int native_w, int native_h) {
    g_rotation = angle % 360;
    if (g_rotation % 90 != 0) g_rotation = 0;
    g_native_width = native_w;
    g_native_height = native_h;
}

// 将逻辑坐标 (lx,ly) 变换为本地位图坐标 (nx,ny)
static inline void logical_to_native(int lx, int ly, int logical_w, int logical_h,
                                     int* nx, int* ny) {
    switch (g_rotation) {
        case 0:
            *nx = lx;
            *ny = ly;
            break;
        case 90:
            *nx = ly;
            *ny = logical_w - 1 - lx;
            break;
        case 180:
            *nx = logical_w - 1 - lx;
            *ny = logical_h - 1 - ly;
            break;
        case 270:
            *nx = logical_h - 1 - ly;
            *ny = lx;
            break;
        default:
            *nx = lx;
            *ny = ly;
            break;
    }
}

// 将字形直接写入 4bpp 帧缓冲（2 像素/字节，高 nibble 为左像素）
uint8_t utf8font_draw_glyph_4bpp(uint32_t cp, int x, int y,
                                 uint8_t* buf, int buf_w, int buf_h) {
    if (!buf || buf_w <= 0 || buf_h <= 0) return 0;
    const FontIndexHeader* hdr = utf8font_header();
    if (!hdr) return 0;

    const int blank = unicode_blank_advance(cp, hdr->glyph_height);
    if (blank >= 0) return (uint8_t)min(255, blank);
    // 制表符：渲染宽度为字体高度的两倍，对齐到制表位（从x=0开始计算）
    if (cp == 0x09) {
        int tab_width = hdr->glyph_height * 2;
        if (tab_width <= 0) tab_width = 1;
        return tab_width - (x % tab_width);
    }

    GlyphInfo info{};
    const GlyphInfo* gi = &info;
    const uint32_t data_size = stored_glyph(cp, info);
    const uint8_t* fallback = data_size ? nullptr : vector_glyph(cp, hdr->glyph_height, info);
    if (!data_size && !fallback)
        return draw_missing_glyph_buf(x, y, buf, buf_w, buf_h, 3, false);

    GlyphBitmap glyph(cp, gi, data_size);
    const uint8_t* glyph_buf = fallback ? fallback : glyph.data;
    if (!glyph_buf) return 0;
    const bool ink_only = g_ink_only || fallback;

    int w = gi->glyph_width;
    int src_pitch = (w + 1) / 2;
    int h = fallback ? hdr->glyph_height : glyph_render_rows(gi, glyph_buf, data_size, src_pitch);
    int native_w = (g_native_width > 0) ? g_native_width : buf_w;
    int dst_pitch = (native_w + 1) / 2;

    const int bold = synthetic_bold_width(hdr->glyph_height);
    for (int row = 0; row < h; row++) {
        int py = y + row + gi->glyph_offset_height;
        if (py < 0 || py >= buf_h) continue;
        const uint8_t* s = glyph_buf + row * src_pitch;
        for (int col = 0; col < w + bold; col++) {
            int px = x + col + gi->glyph_offset_width +
                synthetic_row_shift(row + gi->glyph_offset_height, hdr->glyph_height);
            if (px < 0 || px >= buf_w) continue;
            uint8_t pix = synthetic_pixel(s, col, w, bold);
            if (ink_only && pix == 15) continue;

            int nx, ny;
            logical_to_native(px, py, buf_w, buf_h, &nx, &ny);
            if (nx < 0 || nx >= native_w || ny < 0 || ny >= g_native_height) continue;

            int di = (ny * dst_pitch) + (nx >> 1);
            uint8_t d = buf[di];
            // nibble 分配跟随 FastEPD 旋转规则
            int low_nibble;
            switch (g_rotation) {
                case 90:  low_nibble = (py & 1); break;
                case 180: low_nibble = !(px & 1); break;
                case 270: low_nibble = !(py & 1); break;
                default:  low_nibble = (px & 1); break;  // 0°
            }
            if (low_nibble) {
                if (g_blend_existing_background) {
                    const uint8_t background = d & 0x0F;
                    pix = (uint8_t)(((uint16_t)pix * background + 7) / 15);
                }
                if (ink_only) pix = min(pix, (uint8_t)(d & 15));
                d = (d & 0xF0) | (pix & 0x0F);
            } else {
                if (g_blend_existing_background) {
                    const uint8_t background = d >> 4;
                    pix = (uint8_t)(((uint16_t)pix * background + 7) / 15);
                }
                if (ink_only) pix = min(pix, (uint8_t)(d >> 4));
                d = (d & 0x0F) | (pix << 4);
            }
            buf[di] = d;
        }
    }

    return gi->advance_width;
}

// 将字形写入 1bpp 帧缓冲（8像素/字节，MSB优先）
// 源字形数据为4bpp（0=黑，15=白）：0..5 截断为黑，6..15 截断为白。
uint8_t utf8font_draw_glyph_1bpp(uint32_t cp, int x, int y,
                                 uint8_t* buf, int buf_w, int buf_h) {
    if (!buf || buf_w <= 0 || buf_h <= 0) return 0;
    const FontIndexHeader* hdr = utf8font_header();
    if (!hdr) return 0;

    const int blank = unicode_blank_advance(cp, hdr->glyph_height);
    if (blank >= 0) return (uint8_t)min(255, blank);
    // 制表符：渲染宽度为字体高度的两倍，对齐到制表位（从x=0开始计算）
    if (cp == 0x09) {
        int tab_width = hdr->glyph_height * 2;
        if (tab_width <= 0) tab_width = 1;
        return tab_width - (x % tab_width);
    }

    GlyphInfo info{};
    const GlyphInfo* gi = &info;
    const uint32_t data_size = stored_glyph(cp, info);
    const uint8_t* fallback = data_size ? nullptr : vector_glyph(cp, hdr->glyph_height, info);
    if (!data_size && !fallback)
        return draw_missing_glyph_buf(x, y, buf, buf_w, buf_h, 1, false);

    GlyphBitmap glyph(cp, gi, data_size);
    const uint8_t* glyph_buf = fallback ? fallback : glyph.data;
    if (!glyph_buf) return 0;
    const bool ink_only = g_ink_only || fallback;

    int w = gi->glyph_width;
    int h = fallback ? hdr->glyph_height : glyph_render_rows(gi, glyph_buf, data_size, (w + 1) / 2);
    int src_pitch = (w + 1) / 2;       // 源数据：4bpp，2像素/字节
    int native_w = (g_native_width > 0) ? g_native_width : buf_w;
    int dst_pitch = (native_w + 7) / 8;   // 目标缓冲：1bpp，8像素/字节

    const int bold = synthetic_bold_width(hdr->glyph_height);
    for (int row = 0; row < h; row++) {
        int py = y + row + gi->glyph_offset_height;
        if (py < 0 || py >= buf_h) continue;
        const uint8_t* s = glyph_buf + row * src_pitch;
        for (int col = 0; col < w + bold; col++) {
            int px = x + col + gi->glyph_offset_width +
                synthetic_row_shift(row + gi->glyph_offset_height, hdr->glyph_height);
            if (px < 0 || px >= buf_w) continue;
            uint8_t pix = synthetic_pixel(s, col, w, bold);
            if (ink_only && pix == 15) continue;

            int nx, ny;
            logical_to_native(px, py, buf_w, buf_h, &nx, &ny);
            if (nx < 0 || nx >= native_w || ny < 0 || ny >= g_native_height) continue;

            int di = (ny * dst_pitch) + (nx >> 3);
            // mask 跟随 FastEPD 旋转规则
            uint8_t mask;
            switch (g_rotation) {
                case 90:  mask = 0x80 >> (py & 7); break;
                case 180: mask = 1 << (px & 7);    break;
                case 270: mask = 1 << (py & 7);    break;
                default:  mask = 0x80 >> (px & 7); break;  // 0°
            }
            if (pix > 5) {
                if (!ink_only) buf[di] |= mask;   // 白色
            } else {
                buf[di] &= ~mask;  // 黑色
            }
        }
    }

    return gi->advance_width;
}

void utf8font_drawSentance_1bpp(const char* str, int x, int y, int max_width, int line_height,
                                uint8_t* buf, int buf_w, int buf_h) {
    const char* p = str;
    int cur_x = x;
    int cur_y = y;
    while (*p) {
        if (*p == '\n') {
            cur_x = x;
            cur_y += line_height;
            p++;
            continue;
        }
        uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) {
            p++;
            continue;
        }
        uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) {
            cur_x = x;
            cur_y += line_height;
            p += len;
            continue;
        }
        int expected = get_glyph_adv_width(cp);
        const int blank = unicode_blank_advance(cp, line_height);
        if (blank >= 0) expected = blank;
        else if (cp == 0x09) {
            const int tab_width = max(1, line_height * 2);
            expected = tab_width - (cur_x % tab_width);
        }
        // Choose the line before painting. Previously an overflowing glyph
        // was drawn at the old position and then drawn again on the next line.
        if (expected > 0 && cur_x + expected > max_width && cur_x > x) {
            cur_x = x;
            cur_y += line_height;
        }
        int adv = blank >= 0
            ? expected
            : utf8font_draw_glyph_1bpp(cp, cur_x, cur_y, buf, buf_w, buf_h);
        if (adv > 0) cur_x += adv;
        p += len;
    }
}

void utf8font_set_mode_callback(utf8font_get_mode_fn fn) {
    g_get_mode = fn;
}

// 万能入口：根据模式回调自动分发到 1bpp 或 4bpp 绘制
uint8_t utf8font_draw_missing_buf(int x, int y, uint8_t* buf, int buf_w, int buf_h) {
    return draw_missing_glyph_buf(x, y, buf, buf_w, buf_h,
                                  g_get_mode && g_get_mode() == 1 ? 1 : 3, false);
}

uint8_t utf8font_draw_glyph_buf(uint32_t cp, int x, int y,
                                uint8_t* buf, int buf_w, int buf_h) {
    if (!g_get_mode) {
        // 未设置模式回调，默认用 4bpp
        return utf8font_draw_glyph_4bpp(cp, x, y, buf, buf_w, buf_h);
    }
    int mode = g_get_mode();
    if (mode == 1) { // BB_MODE_1BPP
        return utf8font_draw_glyph_1bpp(cp, x, y, buf, buf_w, buf_h);
    }
    // 默认 4bpp（BB_MODE_4BPP=3 或其他）
    return utf8font_draw_glyph_4bpp(cp, x, y, buf, buf_w, buf_h);
}

uint8_t utf8font_draw_glyph_buf_blended(uint32_t cp, int x, int y,
                                        uint8_t* buf, int buf_w, int buf_h) {
    if (g_get_mode && g_get_mode() == 1)
        return utf8font_draw_glyph_buf(cp, x, y, buf, buf_w, buf_h);
    g_blend_existing_background = true;
    const uint8_t advance = utf8font_draw_glyph_4bpp(
        cp, x, y, buf, buf_w, buf_h);
    g_blend_existing_background = false;
    return advance;
}

static uint8_t utf8font_draw_glyph_inverted_buf(uint32_t cp, int x, int y,
                                                uint8_t* buf, int buf_w,
                                                int buf_h) {
    if (!buf || buf_w <= 0 || buf_h <= 0) return 0;
    const FontIndexHeader* hdr = utf8font_header();
    if (!hdr) return 0;
    const int blank = unicode_blank_advance(cp, hdr->glyph_height);
    if (blank >= 0) return (uint8_t)min(255, blank);
    if (cp == 0x09) {
        const int tab_width = max(1, (int)hdr->glyph_height * 2);
        return tab_width - (x % tab_width);
    }

    GlyphInfo info{};
    const GlyphInfo* gi = &info;
    const uint32_t data_size = stored_glyph(cp, info);
    const uint8_t* fallback = data_size ? nullptr : vector_glyph(cp, hdr->glyph_height, info);
    const int mode = g_get_mode ? g_get_mode() : 3;
    if (!data_size && !fallback)
        return draw_missing_glyph_buf(x, y, buf, buf_w, buf_h, mode, true);

    GlyphBitmap glyph(cp, gi, data_size);
    const uint8_t* glyph_buf = fallback ? fallback : glyph.data;
    if (!glyph_buf) return 0;
    const int native_w = (g_native_width > 0) ? g_native_width : buf_w;
    const int src_pitch = (gi->glyph_width + 1) / 2;
    const int render_rows = fallback ? hdr->glyph_height :
        glyph_render_rows(gi, glyph_buf, data_size, src_pitch);
    const int dst_pitch = mode == 1
        ? (native_w + 7) / 8
        : (native_w + 1) / 2;

    for (int row = 0; row < render_rows; ++row) {
        const int py = y + row + gi->glyph_offset_height;
        if (py < 0 || py >= buf_h) continue;
        const uint8_t* src = glyph_buf + row * src_pitch;
        for (int col = 0; col < gi->glyph_width; ++col) {
            const int px = x + col + gi->glyph_offset_width;
            if (px < 0 || px >= buf_w) continue;
            const uint8_t packed = src[col >> 1];
            const uint8_t pix = (col & 1) ? (packed & 0x0F) : (packed >> 4);

            if (fallback && pix == 15) continue;

            int nx;
            int ny;
            logical_to_native(px, py, buf_w, buf_h, &nx, &ny);
            if (nx < 0 || nx >= native_w || ny < 0 || ny >= g_native_height)
                continue;

            if (mode == 1) {
                // The footer is already black. Any glyph coverage becomes
                // pure white; untouched pure-white source is background.
                if (pix < 0x0F) {
                    const int index = ny * dst_pitch + (nx >> 3);
                    buf[index] |= (uint8_t)(0x80 >> (nx & 7));
                }
            } else {
                const int index = ny * dst_pitch + (nx >> 1);
                const uint8_t inverted = (uint8_t)(0x0F - pix);
                if (nx & 1) {
                    buf[index] = (uint8_t)((buf[index] & 0xF0) | inverted);
                } else {
                    buf[index] =
                        (uint8_t)((buf[index] & 0x0F) | (inverted << 4));
                }
            }
        }
    }

    return gi->advance_width;
}

void utf8font_drawSentance_inverted_buf(const char* str, int x, int y,
                                        int max_width, int line_height,
                                        uint8_t* buf, int buf_w, int buf_h) {
    if (!str || !buf) return;
    const char* p = str;
    int cur_x = x;
    int cur_y = y;
    while (*p) {
        if (*p == '\n') {
            cur_x = x;
            cur_y += line_height;
            ++p;
            continue;
        }
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) {
            ++p;
            continue;
        }
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) {
            cur_x = x;
            cur_y += line_height;
            p += len;
            continue;
        }
        int expected = get_glyph_adv_width(cp);
        const int blank = unicode_blank_advance(cp, line_height);
        if (blank >= 0) expected = blank;
        else if (cp == 0x09) {
            const int tab_width = max(1, line_height * 2);
            expected = tab_width - (cur_x % tab_width);
        }
        if (expected > 0 && cur_x + expected > max_width && cur_x > x) {
            cur_x = x;
            cur_y += line_height;
        }
        const int advance = blank >= 0
            ? expected
            : utf8font_draw_glyph_inverted_buf(
                  cp, cur_x, cur_y, buf, buf_w, buf_h);
        if (advance > 0) cur_x += advance;
        p += len;
    }
}

static uint8_t missing_glyph_advance(const FontIndexHeader* hdr) {
    return hdr ? (uint8_t)min(255, max(1, (int)hdr->glyph_height)) : 0;
}

static bool missing_glyph_mark(int col, int row, int side, int height,
                               int inset, int stroke) {
    const int right = side - inset - 1;
    const int bottom = height - inset - 1;
    if (right <= inset || bottom <= inset) return true;
    const bool border =
        ((col >= inset && col < inset + stroke) ||
         (col <= right && col > right - stroke) ||
         (row >= inset && row < inset + stroke) ||
         (row <= bottom && row > bottom - stroke)) &&
        col >= inset && col <= right && row >= inset && row <= bottom;
    if (border) return true;
    const int inner_w = right - inset;
    const int inner_h = bottom - inset;
    const int lhs = (col - inset) * inner_h;
    const int down = (row - inset) * inner_w;
    const int up = (bottom - row) * inner_w;
    const int tolerance = max(inner_w, inner_h) * stroke;
    return abs(lhs - down) <= tolerance || abs(lhs - up) <= tolerance;
}

static uint8_t draw_missing_glyph_buf(int x, int y, uint8_t* buf,
                                      int buf_w, int buf_h, int mode,
                                      bool inverted) {
    const FontIndexHeader* hdr = utf8font_header();
    const uint8_t advance = missing_glyph_advance(hdr);
    if (!buf || !hdr || advance == 0) return 0;
    const int height = max(1, (int)hdr->glyph_height);
    const int side = advance;
    const int inset = max(1, height / 16);
    const int stroke = max(1, height / 32);
    const int native_w = (g_native_width > 0) ? g_native_width : buf_w;
    const int pitch = mode == 1 ? (native_w + 7) / 8
                                : (native_w + 1) / 2;
    for (int row = 0; row < height; ++row) {
        for (int col = 0; col < side; ++col) {
            if (!missing_glyph_mark(col, row, side, height, inset, stroke))
                continue;
            const int px = x + col;
            const int py = y + row;
            if (px < 0 || px >= buf_w || py < 0 || py >= buf_h) continue;
            int nx, ny;
            logical_to_native(px, py, buf_w, buf_h, &nx, &ny);
            if (nx < 0 || nx >= native_w || ny < 0 || ny >= g_native_height)
                continue;
            if (mode == 1) {
                const int index = ny * pitch + (nx >> 3);
                uint8_t mask;
                if (inverted) {
                    mask = (uint8_t)(0x80 >> (nx & 7));
                } else {
                    switch (g_rotation) {
                        case 90:  mask = 0x80 >> (py & 7); break;
                        case 180: mask = 1 << (px & 7);    break;
                        case 270: mask = 1 << (py & 7);    break;
                        default:  mask = 0x80 >> (px & 7); break;
                    }
                }
                if (inverted) buf[index] |= mask;
                else buf[index] &= (uint8_t)~mask;
            } else {
                const int index = ny * pitch + (nx >> 1);
                const uint8_t value = inverted ? 0x0F : 0x00;
                int low_nibble;
                if (inverted) {
                    low_nibble = nx & 1;
                } else {
                    switch (g_rotation) {
                        case 90:  low_nibble = py & 1;    break;
                        case 180: low_nibble = !(px & 1); break;
                        case 270: low_nibble = !(py & 1); break;
                        default:  low_nibble = px & 1;    break;
                    }
                }
                if (low_nibble)
                    buf[index] = (uint8_t)((buf[index] & 0xF0) | value);
                else
                    buf[index] = (uint8_t)((buf[index] & 0x0F) | (value << 4));
            }
        }
    }
    return advance;
}

void utf8font_drawSentance_buf(const char* str, int x, int y, int max_width, int line_height,
                               uint8_t* buf, int buf_w, int buf_h) {
    if (!g_get_mode) {
        utf8font_drawSentance_4bpp(str, x, y, max_width, line_height, buf, buf_w, buf_h);
        return;
    }
    int mode = g_get_mode();
    if (mode == 1) { // BB_MODE_1BPP
        utf8font_drawSentance_1bpp(str, x, y, max_width, line_height, buf, buf_w, buf_h);
    } else {
        utf8font_drawSentance_4bpp(str, x, y, max_width, line_height, buf, buf_w, buf_h);
    }
}

namespace {
struct FooterGlyphFont {
    uint8_t previous = g_active_font;
    explicit FooterGlyphFont(uint32_t cp) {
        if (cp >= 0x20 && cp <= kLastAscii)
            utf8font_select_font(UTF8FONT_ASCII_72);
    }
    ~FooterGlyphFont() { g_active_font = previous; }
};

FooterGlyphMetrics footer_glyph_metrics(uint32_t cp) {
    const int advance = get_glyph_adv_width(cp);
    if (!advance) return {0, 0};
    GlyphInfo glyph{};
    const int ink = utf8font_find_glyph(cp, &glyph) ? glyph.glyph_offset_width + glyph.glyph_width : 0;
    return {advance, max(advance, ink)};
}

int footer_glyph_y(int y, int line_height) {
    const int em = utf8font_font_height(g_active_font);
    // The SD and Flash glyphs are both generated against the fzyx baseline.
    return y + max(0, (line_height * 85 + 99) / 100 - (em * 85 + 99) / 100);
}
}

int utf8font_footer_ascii_height() {
    return utf8font_font_height(UTF8FONT_ASCII_72);
}

int utf8font_footer_height(int line_height) {
    return max(line_height, utf8font_footer_ascii_height());
}

FooterGlyphMetrics utf8font_footer_glyph_metrics(uint32_t cp) {
    const FooterGlyphFont font(cp);
    return footer_glyph_metrics(cp);
}

int utf8font_measure_footer_text(const char* text) {
    if (!text) return 0;
    int pen = 0, right = 0;
    const char* end = text + strlen(text);
    for (const char* p = text; p < end;) {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (!len) { ++p; continue; }
        if (len > end - p) break;
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) break;
        const FooterGlyphMetrics glyph = utf8font_footer_glyph_metrics(cp);
        right = max(right, pen + glyph.right);
        pen += glyph.advance;
        p += len;
    }
    return right;
}

void utf8font_draw_footer_line(const char* text, int x, int y, int right_x,
    int line_height, uint8_t* buf, int buf_w, int buf_h, bool inverted) {
    if (!text || !buf) return;
    right_x = min(right_x, buf_w);
    const int height = utf8font_footer_height(line_height);
    const char* end = text + strlen(text);
    for (const char* p = text; p < end && x < right_x;) {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (!len) { ++p; continue; }
        if (len > end - p) break;
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) break;
        const FooterGlyphFont font(cp);
        const FooterGlyphMetrics glyph = footer_glyph_metrics(cp);
        if (glyph.right > right_x - x) break;
        if (glyph.advance && cp != '\t') {
            const int top = footer_glyph_y(y, height);
            if (inverted) utf8font_draw_glyph_inverted_buf(cp, x, top, buf, buf_w, buf_h);
            else utf8font_draw_glyph_buf(cp, x, top, buf, buf_w, buf_h);
        }
        x += glyph.advance;
        p += len;
    }
}

uint8_t utf8font_draw_footer_glyph(uint32_t cp, int x, int y, int line_height,
    void (*set_pixel)(int px, int py, uint8_t color)) {
    const FooterGlyphFont font(cp);
    return utf8font_draw_glyph(cp, x, footer_glyph_y(y, line_height), set_pixel);
}

void utf8font_drawSingleLine_buf(const char* str, int x, int y, int right_x,
                                 int line_height, uint8_t* buf,
                                 int buf_w, int buf_h) {
    if (!str || !buf || right_x <= x) return;
    const char* p = str;
    int cur_x = x;
    while (*p && *p != '\n') {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) { ++p; continue; }
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) break;
        int advance = get_glyph_adv_width(cp);
        const FontIndexHeader* hdr = utf8font_header();
        const int blank = unicode_blank_advance(cp, hdr ? hdr->glyph_height : line_height);
        if (blank >= 0) advance = blank;
        else if (cp == 0x09) {
            const int tab_width = max(1, line_height * 2);
            advance = tab_width - (cur_x % tab_width);
        }
        if (advance > 0 && cur_x + advance > right_x) break;
        GlyphInfo glyph{};
        if (blank < 0 && utf8font_find_glyph(cp, &glyph) &&
            cur_x + glyph.glyph_offset_width + glyph.glyph_width > right_x)
            break;
        const int drawn = blank >= 0
            ? advance
            : utf8font_draw_glyph_buf(cp, cur_x, y, buf, buf_w, buf_h);
        if (drawn > 0) cur_x += drawn;
        p += len;
    }
}

void utf8font_drawSingleLine_inverted_buf(const char* str, int x, int y,
                                          int right_x, int line_height,
                                          uint8_t* buf, int buf_w, int buf_h) {
    if (!str || !buf || right_x <= x) return;
    const char* p = str;
    int cur_x = x;
    while (*p && *p != '\n') {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) { ++p; continue; }
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) break;
        int advance = get_glyph_adv_width(cp);
        const FontIndexHeader* hdr = utf8font_header();
        const int blank = unicode_blank_advance(cp, hdr ? hdr->glyph_height : line_height);
        if (blank >= 0) advance = blank;
        else if (cp == 0x09) {
            const int tab_width = max(1, line_height * 2);
            advance = tab_width - (cur_x % tab_width);
        }
        if (advance > 0 && cur_x + advance > right_x) break;
        GlyphInfo glyph{};
        if (blank < 0 && utf8font_find_glyph(cp, &glyph) &&
            cur_x + glyph.glyph_offset_width + glyph.glyph_width > right_x)
            break;
        const int drawn = blank >= 0
            ? advance
            : utf8font_draw_glyph_inverted_buf(
                  cp, cur_x, y, buf, buf_w, buf_h);
        if (drawn > 0) cur_x += drawn;
        p += len;
    }
}

void utf8font_drawSentance_4bpp(const char* str, int x, int y, int max_width, int line_height,
                                uint8_t* buf, int buf_w, int buf_h) {
    const char* p = str;
    int cur_x = x;
    int cur_y = y;
    while (*p) {
        if (*p == '\n') {
            cur_x = x;
            cur_y += line_height;
            p++;
            continue;
        }
        uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) {
            p++; // 跳过无效字节
            continue;
        }
        uint32_t cp = decode_utf8_to_codepoint(p, len);
        if (utf8font_is_line_break(cp)) {
            cur_x = x;
            cur_y += line_height;
            p += len;
            continue;
        }
        int expected = get_glyph_adv_width(cp);
        const int blank = unicode_blank_advance(cp, line_height);
        if (blank >= 0) expected = blank;
        else if (cp == 0x09) {
            const int tab_width = max(1, line_height * 2);
            expected = tab_width - (cur_x % tab_width);
        }
        if (expected > 0 && cur_x + expected > max_width && cur_x > x) {
            cur_x = x;
            cur_y += line_height;
        }
        int adv = blank >= 0
            ? expected
            : utf8font_draw_glyph_4bpp(cp, cur_x, cur_y, buf, buf_w, buf_h);
        if (adv > 0) cur_x += adv;
        p += len;
    }
}

// 从 SD 卡读取 BMP 文件并加载到屏幕缓冲区
bool load_bmp_from_sd(FASTEPD& disp, const char* path, int x, int y, int fg, int bg) {
    if (!path || !path[0]) return false;
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        return false;
    }
    uint8_t* buf = (uint8_t*)malloc((size_t)size);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t n = fread(buf, 1, (size_t)size, f);
    fclose(f);
    if (n != (size_t)size) {
        free(buf);
        return false;
    }
    int rc = disp.loadBMP(buf, x, y, fg, bg);
    free(buf);
    return rc == BBEP_SUCCESS;
}

uint8_t utf8font_draw_glyph_styled_buf(uint32_t cp, int x, int y,
    uint8_t* buf, int buf_w, int buf_h, uint8_t style, bool blend_background) {
    const uint8_t saved_style = g_synthetic_style;
    const bool saved_ink = g_ink_only, saved_blend = g_blend_existing_background;
    g_synthetic_style = style;
    g_ink_only = true;
    g_blend_existing_background = blend_background;
    const uint8_t advance = utf8font_draw_glyph_buf(cp, x, y, buf, buf_w, buf_h);
    g_synthetic_style = saved_style;
    g_ink_only = saved_ink;
    g_blend_existing_background = saved_blend;
    return advance;
}
