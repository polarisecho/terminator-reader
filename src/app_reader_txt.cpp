#include "app_reader_txt.h"
#include "app_settings.h"
#include "app_reader.h"
#include "utf8font.h"
#include "FastEPD.h"
#include "sysmode.h"
#include "power.h"
#include "btn.h"
#include "loading_ui.h"
#include "reader_document.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <SD_MMC.h>
#include "esp_heap_caps.h"
#include <Arduino.h>

// ═══════════════════════════════════
//  索引文件结构（0.1 版，全 u32）
// ═══════════════════════════════════

#define IDX_FILE_VER    1
#define IDX_HEADER_SLOTS 16      // 0-15 为头部保留
#define IDX_MAGIC        0x31584449  // "IDX1"
#define PAGE_FLAG_INDENT 0x80000000  // 页偏移高位=1 表示该页首行缩进

// 头部各槽位
enum {
    IDX_SCREEN_W    = 0,
    IDX_SCREEN_H    = 1,
    IDX_VERSION     = 2,
    IDX_LAYOUT      = 3,
    IDX_TOTAL_PAGES = 4,
    IDX_SOURCE_LO   = 5,
    IDX_SOURCE_HI   = 6,
    IDX_SOURCE_TIME = 7,
    IDX_MAGIC_SLOT  = 12,
    // 12-15 留空
};

static const uint32_t BOOKMARK_EMPTY = 0xFFFFFFFFU;

// ═══════════════════════════════════
//  全局状态
// ═══════════════════════════════════

static FASTEPD* g_disp = nullptr;
static int g_x = 0, g_y = 0, g_max_w = 0, g_line_h = 0;
static int g_cur_page = 0;
static int g_page_number_offset = 0;

static uint32_t* g_page_offsets = nullptr;  // PSRAM
static uint32_t  g_total_pages  = 0;
static char      g_txt_path[512] = {0};
static char      g_idx_path[512] = {0};
static char      g_storage_id[17] = {0};
static FILE*     g_txt_file = nullptr;
static ReaderTxtExternalPageFn g_external_page = nullptr;
static ReaderTxtExternalRenderFn g_external_render = nullptr;
static const ReaderTextStyleSpan* g_style_spans = nullptr;
static int g_style_span_count = 0;
static const ReaderTextDecorationSpan* g_decoration_spans = nullptr;
static int g_decoration_span_count = 0;

static uint32_t g_last_turn_ms = 0;
static bool g_footer_show_rtc = false;
static char g_footer_chapter_once[256] = {};
static bool g_skip_pre_render_once = false;
static uint32_t g_bookmarks[READER_BOOKMARK_COUNT] = {
    BOOKMARK_EMPTY, BOOKMARK_EMPTY, BOOKMARK_EMPTY,
    BOOKMARK_EMPTY, BOOKMARK_EMPTY
};

static void reset_bookmarks() {
    for (int i = 0; i < READER_BOOKMARK_COUNT; ++i) {
        g_bookmarks[i] = BOOKMARK_EMPTY;
    }
}

static void fit_footer_ellipsis(const char* source, char* out,
                                size_t out_size, int max_width) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (!source || max_width <= 0) return;
    if (utf8font_measure_text(source) <= max_width) {
        strncpy(out, source, out_size - 1);
        out[out_size - 1] = 0;
        return;
    }
    static const char dots[] = "...";
    const int dots_width = utf8font_measure_text(dots);
    const char* p = source;
    size_t used = 0;
    int width = 0;
    while (*p) {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) { ++p; continue; }
        const uint16_t cp = decode_utf8_to_codepoint(p, len);
        int advance = get_glyph_adv_width(cp);
        if (cp == 0x20) advance = g_line_h / 2;
        if (advance < 0) advance = 0;
        if (width + advance + dots_width > max_width ||
            used + len + sizeof(dots) > out_size) break;
        memcpy(out + used, p, len);
        used += len;
        width += advance;
        p += len;
    }
    out[used] = 0;
    if (used + sizeof(dots) <= out_size)
        memcpy(out + used, dots, sizeof(dots));
}

// 预渲染中断标志
static volatile bool g_pre_abort = false;
static bool g_in_pre_render = false;  // 区分预渲染和正常渲染
#define PCA9535_INT 1

static void IRAM_ATTR btn_isr() { g_pre_abort = true; }

static bool pre_render_should_abort() {
    if (!g_in_pre_render || !g_pre_abort) return false;

    // PCA9535 INT reports a change on the whole expander input bank, not
    // necessarily one of the four reader buttons. Confirm the physical keys
    // before discarding an expensive pre-render. A queued release also counts
    // in case a very quick press has already ended.
    t2_btn_capture_poll();
    const uint8_t keys = t2_btnReadAll() & 0x0F;
    const bool real_button = keys != 0x0F || t2_btn_capture_pending();
    if (!real_button) {
        g_pre_abort = false;
        return false;
    }
    t2_btn_capture_record_current();
    utf8font_select_font(UTF8FONT_BODY);
    return true;
}

// 前向声明
static void pre_render_next_page();

static bool is_external_page(int page) {
    return g_external_page && g_external_page(page);
}

static bool render_page_content(int page) {
    if (is_external_page(page) && g_external_render)
        return g_external_render(page);
    reader_txt_render();
    return true;
}

// ═══════════════════════════════════
//  路径工具
// ═══════════════════════════════════

static void make_idx_path(char* out, size_t sz) {
    if (!g_storage_id[0]) {
        if (sz) out[0] = 0;
        return;
    }
    snprintf(out, sz, "/sdcard/temp/reader/%s/pages.idx", g_storage_id);
}

static void mkdir_p(const char* path) {
    char tmp[512];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    // SD_MMC.mkdir 不认 /sdcard 前缀，从第 8 字节（跳过 "/sdcard/"）开始
    char* sd_root = tmp + 7;  // 指向 "/sdcard" 的末尾 '\0'→'/'
    for (char* p = tmp + 8; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (!SD_MMC.exists(sd_root)) SD_MMC.mkdir(sd_root);
            *p = '/';
        }
    }
    if (!SD_MMC.exists(sd_root)) SD_MMC.mkdir(sd_root);
}

static uint32_t index_layout_signature() {
    const uint32_t values[] = {
        (uint32_t)g_x, (uint32_t)g_y, (uint32_t)g_max_w,
        (uint32_t)g_line_h,
        (uint32_t)utf8font_font_height(UTF8FONT_BODY),
        (uint32_t)utf8font_font_height(UTF8FONT_HEADING),
        READER_LINE_HEIGHT_NUMERATOR,
        READER_LINE_HEIGHT_DENOMINATOR,
        READER_PARAGRAPH_HEIGHT_NUMERATOR,
        READER_PARAGRAPH_HEIGHT_DENOMINATOR,
        (uint32_t)READER_INDENT,
        0x494e0001U, // paragraph layout control-record format
    };
    uint32_t hash = 2166136261U;
    for (uint32_t value : values) {
        for (int shift = 0; shift < 32; shift += 8) {
            hash ^= (uint8_t)(value >> shift);
            hash *= 16777619U;
        }
    }
    for (int i = 0; i < g_style_span_count; ++i) {
        const uint32_t style_values[] = {
            g_style_spans[i].start_offset, g_style_spans[i].end_offset,
            g_style_spans[i].font_id};
        for (uint32_t value : style_values) {
            for (int shift = 0; shift < 32; shift += 8) {
                hash ^= (uint8_t)(value >> shift);
                hash *= 16777619U;
            }
        }
    }
    return hash;
}

// ═══════════════════════════════════
//  索引读写
// ═══════════════════════════════════

static bool load_index() {
    Serial.printf("reader: 尝试加载 %s\n", g_idx_path);
    FILE* f = fopen(g_idx_path, "rb");
    if (!f) { Serial.println("reader: idx 文件不存在"); return false; }

    uint32_t hdr[IDX_HEADER_SLOTS];
    if (fread(hdr, sizeof(hdr), 1, f) != 1) { Serial.println("reader: idx 头读取失败"); fclose(f); return false; }
    struct stat source = {};
    const bool have_source = stat(g_txt_path, &source) == 0;
    const uint64_t source_size = have_source ? (uint64_t)source.st_size : 0;
    if (hdr[IDX_VERSION] != IDX_FILE_VER || hdr[IDX_MAGIC_SLOT] != IDX_MAGIC ||
        hdr[IDX_SCREEN_W] != (uint32_t)g_disp->width() ||
        hdr[IDX_SCREEN_H] != (uint32_t)g_disp->height() ||
        hdr[IDX_LAYOUT] != index_layout_signature() || !have_source ||
        hdr[IDX_SOURCE_LO] != (uint32_t)source_size ||
        hdr[IDX_SOURCE_HI] != (uint32_t)(source_size >> 32) ||
        hdr[IDX_SOURCE_TIME] != (uint32_t)source.st_mtime) {
        Serial.printf("reader: index format/layout mismatch version=%u\n",
                      (unsigned)hdr[IDX_VERSION]);
        fclose(f);
        return false;
    }

    g_cur_page   = 0;
    g_total_pages = hdr[IDX_TOTAL_PAGES];
    reset_bookmarks();
    if (g_total_pages == 0) { fclose(f); return false; }

    g_page_offsets = (uint32_t*)ps_malloc(g_total_pages * sizeof(uint32_t));
    if (!g_page_offsets) { fclose(f); return false; }

    if (fread(g_page_offsets, sizeof(uint32_t), g_total_pages, f) != g_total_pages) {
        free(g_page_offsets);
        g_page_offsets = nullptr;
        fclose(f);
        return false;
    }

    fclose(f);
    if (g_cur_page >= g_total_pages) g_cur_page = 0;
    Serial.printf("reader: 加载索引 %u 页\n", g_total_pages);
    return true;
}

static bool save_index() {
    char dir[512];
    strncpy(dir, g_idx_path, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = 0;
    char* ls = strrchr(dir, '/');
    if (ls) { *ls = 0; mkdir_p(dir); }

    FILE* f = fopen(g_idx_path, "wb");
    if (!f) { Serial.println("reader: 保存索引失败 fopen"); return false; }

    uint32_t hdr[IDX_HEADER_SLOTS] = {0};
    hdr[IDX_SCREEN_W]    = (uint32_t)g_disp->width();
    hdr[IDX_SCREEN_H]    = (uint32_t)g_disp->height();
    hdr[IDX_VERSION]     = IDX_FILE_VER;
    hdr[IDX_LAYOUT]      = index_layout_signature();
    hdr[IDX_TOTAL_PAGES] = g_total_pages;
    hdr[IDX_MAGIC_SLOT]   = IDX_MAGIC;
    struct stat source = {};
    if (stat(g_txt_path, &source) == 0) {
        const uint64_t source_size = (uint64_t)source.st_size;
        hdr[IDX_SOURCE_LO] = (uint32_t)source_size;
        hdr[IDX_SOURCE_HI] = (uint32_t)(source_size >> 32);
        hdr[IDX_SOURCE_TIME] = (uint32_t)source.st_mtime;
    }
    // reading_time 留 0；12-15 保留为 0

    fwrite(hdr, sizeof(hdr), 1, f);
    fwrite(g_page_offsets, sizeof(uint32_t), g_total_pages, f);
    fclose(f);
    Serial.printf("reader: 保存索引 %u 页\n", g_total_pages);
    return true;
}

// ═══════════════════════════════════
//  标点避头尾
// ═══════════════════════════════════

// 不能出现在行首的标点（除 " 和 ——）
static bool is_line_start_forbidden(uint16_t cp) {
    // 中文标点
    if (cp >= 0x3000 && cp <= 0x303F) {
        // 、。，．：；！？…～＠＃＄％＾＆＊＋｜＼＝～
        // 只禁闭口标点：，。、；：！？」
        if (cp == 0x3001 || cp == 0x3002 ||  // 、。
            cp == 0xFF0C || cp == 0x300C ||  // ，（全角）
            cp == 0x300D ||                    // 」
            cp == 0xFF01 || cp == 0xFF1A ||   // ！：
            cp == 0xFF1B || cp == 0xFF1F)      // ；？
            return true;
    }
    // 全角逗号句号
    if (cp == 0xFF0C || cp == 0xFF0E ||   // ，．
        cp == 0xFF1A || cp == 0xFF1B ||   // ：；
        cp == 0xFF01 || cp == 0xFF1F)      // ！？
        return true;
    // 中文右引号右括号等
    if (cp == 0x300D || cp == 0x300F ||   // 」』
        cp == 0x300B || cp == 0x3009 ||   // 》）
        cp == 0x3011 || cp == 0x3015)      // 】〕
        return true;
    return false;
}

// ═══════════════════════════════════
//  排版建索引
// ═══════════════════════════════════

static uint8_t font_for_offset(uint32_t offset) {
    int low = 0;
    int high = g_style_span_count - 1;
    while (low <= high) {
        const int mid = low + (high - low) / 2;
        const ReaderTextStyleSpan& span = g_style_spans[mid];
        if (offset < span.start_offset) high = mid - 1;
        else if (offset >= span.end_offset) low = mid + 1;
        else return span.font_id;
    }
    return UTF8FONT_BODY;
}

static void select_font_for_offset(uint32_t offset) {
    const uint8_t wanted = font_for_offset(offset);
    if (!utf8font_select_font(wanted))
        utf8font_select_font(UTF8FONT_BODY);
}

static uint8_t decorations_for_offset(uint32_t offset,
                                      uint32_t* next_boundary) {
    uint8_t flags = 0;
    uint32_t next = UINT32_MAX;
    for (int i = 0; i < g_decoration_span_count; ++i) {
        const ReaderTextDecorationSpan& span = g_decoration_spans[i];
        if (offset >= span.start_offset && offset < span.end_offset)
            flags |= span.flags;
        if (span.start_offset > offset && span.start_offset < next)
            next = span.start_offset;
        if (span.end_offset > offset && span.end_offset < next)
            next = span.end_offset;
    }
    if (next_boundary) *next_boundary = next;
    return flags;
}

static void draw_patterned_rule(int x, int y, int width, int on, int period) {
    if (!g_disp || width <= 0 || on <= 0 || period <= 0) return;
    const int end = x + width;
    int cursor = x;
    while (cursor < end) {
        const int phase = cursor % period;
        if (phase < on) {
            const int length = min(end - cursor, on - phase);
            g_disp->fillRect(cursor, y, length, 2, BBEP_BLACK);
            cursor += length;
        } else {
            cursor += min(end - cursor, period - phase);
        }
    }
}

static inline int current_font_height() {
    const FontIndexHeader* header = utf8font_header();
    return header ? max(1, (int)header->glyph_height) : max(1, g_line_h);
}

// These are top-to-top advances, not additional blank spacing.
static inline int line_step() {
    return current_font_height() * READER_LINE_HEIGHT_NUMERATOR /
           READER_LINE_HEIGHT_DENOMINATOR;
}
static inline int paragraph_step() {
    return current_font_height() * READER_PARAGRAPH_HEIGHT_NUMERATOR /
           READER_PARAGRAPH_HEIGHT_DENOMINATOR;
}

static constexpr int NOTE_TEXT_INSET_X = 20;
static constexpr int NOTE_PADDING_TOP = 14;
static constexpr int NOTE_PADDING_BOTTOM = 18;
static constexpr int NOTE_BOX_GAP = 24;

static constexpr uint8_t LAYOUT_RECORD = 0x1c;
static constexpr size_t LAYOUT_RECORD_SIZE = 7;

struct ParagraphLayout {
    int first_indent;
    int left_indent;
};

static bool parse_layout_record(const char* data, size_t available,
                                ParagraphLayout* layout) {
    if (!data || available < LAYOUT_RECORD_SIZE ||
        (uint8_t)data[0] != LAYOUT_RECORD || data[1] != 'I' ||
        data[2] != 'N') return false;
    const int16_t first = (int16_t)((uint8_t)data[3] |
                                    ((uint16_t)(uint8_t)data[4] << 8));
    const int16_t left = (int16_t)((uint8_t)data[5] |
                                   ((uint16_t)(uint8_t)data[6] << 8));
    if (layout) {
        layout->first_indent = first;
        layout->left_indent = max(0, (int)left);
    }
    return true;
}

static ParagraphLayout layout_before_offset(uint32_t offset) {
    ParagraphLayout result = {READER_INDENT, 0};
    if (!g_txt_file || offset == 0) return result;
    const long restore = ftell(g_txt_file);
    static uint8_t* scan = nullptr;
    if (!scan) scan = (uint8_t*)ps_malloc(4096);
    if (!scan) return result;
    constexpr uint32_t scan_size = 4096;
    uint32_t end = offset;
    while (end > 0) {
        const uint32_t begin = end > scan_size ? end - scan_size : 0;
        const size_t size = end - begin;
        if (fseek(g_txt_file, begin, SEEK_SET) != 0 ||
            fread(scan, 1, size, g_txt_file) != size) break;
        for (size_t i = size; i-- > 0;) {
            if (i + LAYOUT_RECORD_SIZE <= size &&
                parse_layout_record((const char*)scan + i,
                                    size - i, &result)) {
                if (restore >= 0) fseek(g_txt_file, restore, SEEK_SET);
                return result;
            }
        }
        // Overlap records split across adjacent scan blocks.
        if (begin == 0) break;
        end = begin + LAYOUT_RECORD_SIZE - 1;
    }
    if (restore >= 0) fseek(g_txt_file, restore, SEEK_SET);
    return result;
}

static inline int note_text_left() { return g_x + NOTE_TEXT_INSET_X; }
static inline int note_text_width() {
    const int width = g_max_w - NOTE_TEXT_INSET_X * 2;
    return width > g_line_h ? width : g_max_w;
}

static int note_line_count(const char* text, size_t size) {
    utf8font_select_font(UTF8FONT_BODY);
    int lines = 1;
    const int left = note_text_left();
    const int right = left + note_text_width();
    int x = left;
    size_t i = 0;
    while (i < size) {
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) { ++i; continue; }
        const uint16_t cp = decode_utf8_to_codepoint(text + i, len);
        i += len;
        if (cp == '\n') { ++lines; x = left; continue; }
        uint8_t adv = get_glyph_adv_width(cp);
        if (adv == 0) adv = (uint8_t)(g_line_h / 2);
        if (x + adv > right && x > left) { ++lines; x = left; }
        x += adv;
    }
    return lines;
}

static void draw_note_text(const char* text, size_t size, int y,
                           uint8_t* screen, int screen_w, int screen_h) {
    utf8font_select_font(UTF8FONT_BODY);
    const int left = note_text_left();
    const int right = left + note_text_width();
    int x = left;
    size_t i = 0;
    while (i < size) {
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) { ++i; continue; }
        const uint16_t cp = decode_utf8_to_codepoint(text + i, len);
        i += len;
        if (cp == '\n') { x = left; y += line_step(); continue; }
        uint8_t adv = get_glyph_adv_width(cp);
        if (adv == 0) adv = (uint8_t)(g_line_h / 2);
        if (x + adv > right && x > left) {
            x = left;
            y += line_step();
        }
        utf8font_draw_glyph_buf(cp, x, y, screen, screen_w, screen_h);
        x += adv;
    }
}

static bool build_page_index() {
    FILE* f = fopen(g_txt_path, "rb");
    if (!f) return false;

    utf8font_select_font(UTF8FONT_BODY);
    int cap = 256, cnt = 0;
    uint32_t* offs = (uint32_t*)ps_malloc(cap * sizeof(uint32_t));
    if (!offs) { fclose(f); return false; }

    offs[cnt++] = PAGE_FLAG_INDENT;  // 第 0 页，首行缩进
    uint32_t fpos = 0;
    int cur_x = g_x + READER_INDENT;
    int cur_y = g_y;
    int step = line_step();
    int bottom = g_disp->height() - READER_MARGIN_BOTTOM;
    int content_bottom = bottom;
    bool page_has_content = false;
    ParagraphLayout paragraph = {READER_INDENT, 0};
    uint32_t note_records = 0;
    uint32_t note_next_page = 0;
    bool indent_next = false;
    static char buf[4096];  // static 避免栈溢出
    size_t remain = 0;

    while (true) {
        loading_ui_poll();
        size_t n = fread(buf + remain, 1, sizeof(buf) - remain, f);
        if (n == 0) break;
        n += remain;
        remain = 0;

        size_t i = 0;
        while (i < n) {
            if ((uint8_t)buf[i] == LAYOUT_RECORD &&
                n - i < LAYOUT_RECORD_SIZE) {
                memmove(buf, buf + i, n - i);
                remain = n - i;
                break;
            }
            ParagraphLayout next_layout = {};
            if (parse_layout_record(buf + i, n - i, &next_layout)) {
                paragraph = next_layout;
                cur_x = g_x + paragraph.left_indent +
                        paragraph.first_indent;
                indent_next = false;
                i += LAYOUT_RECORD_SIZE;
                fpos += LAYOUT_RECORD_SIZE;
                continue;
            }
            if ((uint8_t)buf[i] == 0x1d) {
                utf8font_select_font(UTF8FONT_BODY);
                step = line_step();
                if (i + 3 > n) {
                    memmove(buf, buf + i, n - i);
                    remain = n - i;
                    break;
                }
                const size_t note_size = (uint8_t)buf[i + 1] |
                    ((size_t)(uint8_t)buf[i + 2] << 8);
                const size_t record_size = 3 + note_size;
                if (i + record_size > n) {
                    memmove(buf, buf + i, n - i);
                    remain = n - i;
                    break;
                }
                ++note_records;
                const uint32_t record_offset = fpos;
                const int note_height = note_line_count(buf + i + 3,
                                                        note_size) * step +
                    NOTE_PADDING_TOP + NOTE_PADDING_BOTTOM;
                const int note_reserve = note_height + NOTE_BOX_GAP;
                if (page_has_content &&
                    cur_y + step > content_bottom - note_reserve) {
                    ++note_next_page;
                    if (cnt >= cap) {
                        cap *= 2;
                        uint32_t* grown = (uint32_t*)ps_realloc(
                            offs, cap * sizeof(uint32_t));
                        if (!grown) { free(offs); fclose(f); return false; }
                        offs = grown;
                    }
                    offs[cnt++] = record_offset;
                    cur_x = g_x + paragraph.left_indent;
                    cur_y = g_y + note_height + NOTE_BOX_GAP;
                    content_bottom = bottom;
                    page_has_content = true;
                } else if (!page_has_content) {
                    cur_y += note_height + NOTE_BOX_GAP;
                    page_has_content = true;
                } else {
                    content_bottom -= note_reserve;
                }
                i += record_size;
                fpos += record_size;
                continue;
            }
            uint8_t len = utf8_char_length((uint8_t)buf[i]);
            if (len == 0) { i++; fpos++; continue; }
            if (i + len > n) {
                memmove(buf, buf + i, n - i);
                remain = n - i;
                break;
            }

            uint16_t cp = decode_utf8_to_codepoint(&buf[i], len);
            i += len;
            select_font_for_offset(fpos);
            step = line_step();
            // fpos 暂不推进，保持指向当前字开头

            if (cp == '\f') {
                fpos += len;
                if (cnt >= cap) {
                    cap *= 2;
                    uint32_t* grown = (uint32_t*)ps_realloc(
                        offs, cap * sizeof(uint32_t));
                    if (!grown) { free(offs); fclose(f); return false; }
                    offs = grown;
                }
                const uint32_t next = fpos | PAGE_FLAG_INDENT;
                if ((offs[cnt - 1] & ~PAGE_FLAG_INDENT) != fpos)
                    offs[cnt++] = next;
                cur_x = g_x + paragraph.left_indent +
                        paragraph.first_indent;
                cur_y = g_y;
                content_bottom = bottom;
                page_has_content = false;
                indent_next = false;
                continue;
            }

            if (cp == '\n') {
                indent_next = true;
                cur_x = g_x + paragraph.left_indent;
                cur_y += paragraph_step();
                fpos += len;  // \n 之后才推进，页断点指向下一字
                if (cur_y + step > content_bottom) {
                    new_page_indent:
                    if (cnt >= cap) {
                        cap *= 2;
                        offs = (uint32_t*)ps_realloc(offs, cap * sizeof(uint32_t));
                        if (!offs) { fclose(f); return false; }
                    }
                    offs[cnt++] = fpos | PAGE_FLAG_INDENT;  // 段间断页，缩进
                    cur_y = g_y;
                    content_bottom = bottom;
                    page_has_content = false;
                    indent_next = true;
                }
                continue;
            }
            if (cp == '\r') { fpos += len; continue; }

            const bool heading_font =
                utf8font_current_font() == UTF8FONT_HEADING;
            if (heading_font &&
                (indent_next || (!page_has_content &&
                                 cur_x == g_x + paragraph.left_indent +
                                          paragraph.first_indent))) {
                cur_x = g_x + paragraph.left_indent;
                indent_next = false;
            } else if (indent_next) {
                cur_x = g_x + paragraph.left_indent +
                        paragraph.first_indent;
                indent_next = false;
            }

            uint8_t adv = get_glyph_adv_width(cp);
            if (adv == 0) adv = (uint8_t)(g_line_h / 2);

            if (cur_x + adv > g_x + g_max_w && cur_x > g_x) {
                if (!is_line_start_forbidden(cp)) {
                    cur_x = g_x + paragraph.left_indent;
                    cur_y += step;
                    if (cur_y + step > content_bottom) {
                        // fpos 指向当前字开头，正是下页第一字（换行断页，不缩进）
                        if (cnt >= cap) {
                            cap *= 2;
                            offs = (uint32_t*)ps_realloc(offs, cap * sizeof(uint32_t));
                            if (!offs) { fclose(f); return false; }
                        }
                        offs[cnt++] = fpos;  // 无 PAGE_FLAG_INDENT
                        cur_y = g_y;
                        content_bottom = bottom;
                        page_has_content = false;
                        indent_next = false;
                    }
                }
            }
            page_has_content = true;
            cur_x += adv;
            fpos += len;  // 字处理完，推进文件位置
        }
    }
    fclose(f);
    utf8font_select_font(UTF8FONT_BODY);

    g_page_offsets = offs;
    g_total_pages = cnt;
    if (note_records > 0) {
        Serial.printf("reader: notes indexed=%u page-bottom=%u next-page-top=%u\n",
                      (unsigned)note_records,
                      (unsigned)(note_records - note_next_page),
                      (unsigned)note_next_page);
    }
    Serial.printf("reader: 建索引完成 %u 页\n", cnt);
    return true;
}

// ═══════════════════════════════════
//  公共接口
// ═══════════════════════════════════

void reader_txt_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_disp = &disp;
    g_x = x;
    g_y = y;
    g_max_w = max_w;
    g_line_h = line_h;
    g_page_number_offset = 0;
    g_last_turn_ms = millis();
    g_pre_abort = false;
    pinMode(PCA9535_INT, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(PCA9535_INT), btn_isr, FALLING);
}

void reader_txt_set_storage_id(const char* book_id) {
    if (!book_id) book_id = "";
    strncpy(g_storage_id, book_id, sizeof(g_storage_id) - 1);
    g_storage_id[sizeof(g_storage_id) - 1] = 0;
}

void reader_txt_set_style_spans(const ReaderTextStyleSpan* spans, int count) {
    g_style_spans = spans;
    g_style_span_count = spans && count > 0 ? count : 0;
    utf8font_select_font(UTF8FONT_BODY);
}

void reader_txt_set_decoration_spans(const ReaderTextDecorationSpan* spans,
                                     int count) {
    g_decoration_spans = spans;
    g_decoration_span_count = spans && count > 0 ? count : 0;
}

bool reader_txt_open(const char* txt_path) {
    const uint32_t open_start = millis();
    reader_txt_close();

    strncpy(g_txt_path, txt_path, sizeof(g_txt_path) - 1);
    g_txt_path[sizeof(g_txt_path) - 1] = 0;
    make_idx_path(g_idx_path, sizeof(g_idx_path));
    if (!g_idx_path[0]) {
        Serial.println("reader: missing path-independent storage id");
        return false;
    }
    struct stat index_stat = {};
    const bool index_existed = stat(g_idx_path, &index_stat) == 0 &&
                               S_ISREG(index_stat.st_mode);

    // 尝试加载已有索引
#ifdef READER_FORCE_REBUILD
    Serial.println("reader: 强制重建索引");
#else
    const uint32_t load_start = millis();
    if (load_index()) {
        Serial.printf("reader: timing index-load=%lums\n",
                      (unsigned long)(millis() - load_start));
        // 加载成功，打开文本文件用于渲染
        g_txt_file = fopen(g_txt_path, "rb");
        if (!g_txt_file) {
            Serial.printf("reader: 无法打开 %s\n", g_txt_path);
            free(g_page_offsets);
            g_page_offsets = nullptr;
            return false;
        }
        if (g_cur_page >= g_total_pages) g_cur_page = 0;
        Serial.printf("reader: timing open-total=%lums source=index-cache\n",
                      (unsigned long)(millis() - open_start));
        return true;
    }
    Serial.printf("reader: timing index-load-miss=%lums\n",
                  (unsigned long)(millis() - load_start));
#endif
    // 建索引
    loading_ui_promote(index_existed ? LOADING_UI_INDEX_UPGRADE
                                     : LOADING_UI_BOOK_INDEX);
    g_txt_file = fopen(g_txt_path, "rb");
    if (!g_txt_file) {
        Serial.printf("reader: 无法打开 %s\n", g_txt_path);
        return false;
    }
    const uint32_t build_start = millis();
    if (!build_page_index()) {
        fclose(g_txt_file);
        g_txt_file = nullptr;
        return false;
    }
    Serial.printf("reader: timing index-build=%lums pages=%u\n",
                  (unsigned long)(millis() - build_start),
                  (unsigned)g_total_pages);
    const uint32_t save_start = millis();
    const bool index_saved = save_index();
    Serial.printf("reader: timing index-save=%lums\n",
                  (unsigned long)(millis() - save_start));
    if (!index_saved) {
        Serial.println("reader: 索引保存失败");
    }
    // 重新打开（build 已 close）
    g_txt_file = fopen(g_txt_path, "rb");
    if (!g_txt_file) {
        Serial.printf("reader: 无法打开 %s\n", g_txt_path);
        free(g_page_offsets);
        g_page_offsets = nullptr;
        return false;
    }

    if (g_cur_page >= g_total_pages) g_cur_page = 0;
    Serial.printf("reader: timing open-total=%lums source=rebuild\n",
                  (unsigned long)(millis() - open_start));
    return true;
}

void reader_txt_close() {
    if (g_txt_file) { fclose(g_txt_file); g_txt_file = nullptr; }
    if (g_page_offsets) { free(g_page_offsets); g_page_offsets = nullptr; }
    g_total_pages = 0;
    g_cur_page = 0;
    g_txt_path[0] = 0;
    g_idx_path[0] = 0;
    g_footer_show_rtc = false;
    g_footer_chapter_once[0] = 0;
    g_skip_pre_render_once = false;
    reset_bookmarks();
}

bool reader_txt_rebuild_index() {
    if (!g_txt_path[0] || !g_idx_path[0] || !g_page_offsets ||
        g_total_pages == 0) return false;

    const uint32_t offset = reader_txt_current_offset();
    char text_path[sizeof(g_txt_path)] = {};
    char index_path[sizeof(g_idx_path)] = {};
    strncpy(text_path, g_txt_path, sizeof(text_path) - 1);
    strncpy(index_path, g_idx_path, sizeof(index_path) - 1);

    reader_txt_close();
    if (remove(index_path) != 0 && errno != ENOENT) {
        Serial.printf("reader: cannot remove index %s errno=%d\n",
                      index_path, errno);
        return false;
    }
    if (!reader_txt_open(text_path)) return false;
    const bool restored = reader_txt_restore_offset(offset);
    Serial.printf("reader: rebuilt index offset=%u page=%d restored=%d\n",
                  (unsigned)offset, reader_txt_current_page(),
                  restored ? 1 : 0);
    return restored;
}

void reader_txt_set_page_number_offset(int offset) {
    g_page_number_offset = offset < 0 ? 0 : offset;
}

void reader_txt_set_footer_chapter_once(const char* title) {
    if (!title) title = "";
    strncpy(g_footer_chapter_once, title,
            sizeof(g_footer_chapter_once) - 1);
    g_footer_chapter_once[sizeof(g_footer_chapter_once) - 1] = 0;
}

void reader_txt_skip_pre_render_once() {
    g_skip_pre_render_once = true;
}

// ═══════════════════════════════════
//  预渲染（整页画到 pCurrent，翻页时秒开）
// ═══════════════════════════════════

static int g_pre_rendered_page = -1;  // pCurrent 里是第几页
static void draw_footer_time(bool advance_rotation, bool footer_warning);

static void format_footer_center(char* out, size_t out_size) {
    const int current = max(0, reader_document_current_page());
    const int total = max(1, reader_document_total_pages());
    const ReaderFooterCenterMode mode = app_settings_footer_center_mode();
    if (mode == READER_FOOTER_CENTER_TOTAL_PAGES) {
        snprintf(out, out_size, "%d / %d", current + 1, total);
        return;
    }
    if (mode == READER_FOOTER_CENTER_TOTAL_PERCENT) {
        const int percent = total <= 1 ? 100 : current * 100 / (total - 1);
        snprintf(out, out_size, "%d%%", min(100, percent));
        return;
    }

    // Chapter ranges use the navigation table when available. TXT and EPUBs
    // without a TOC gracefully fall back to the whole document.
    int start = 0, end = total;
    const int toc_count = reader_document_toc_count();
    for (int i = 0; i < toc_count; ++i) {
        const int page = reader_document_toc_page(i);
        if (page <= current && page >= start) start = page;
        if (page > current && page < end) end = page;
    }
    if (end <= start) end = total;
    const int chapter_total = max(1, end - start);
    const int chapter_current = min(chapter_total - 1, max(0, current - start));
    if (mode == READER_FOOTER_CENTER_CHAPTER_PAGES) {
        snprintf(out, out_size, "%d / %d", chapter_current + 1,
                 chapter_total);
    } else {
        const int percent = chapter_total <= 1
            ? 100 : chapter_current * 100 / (chapter_total - 1);
        snprintf(out, out_size, "%d%%", min(100, percent));
    }
}

void reader_txt_set_external_page_callbacks(ReaderTxtExternalPageFn is_external,
                                            ReaderTxtExternalRenderFn render) {
    g_external_page = is_external;
    g_external_render = render;
    g_pre_rendered_page = -1;
}

static void pre_render_next_page() {
    int next = g_cur_page + 1;
    if (next >= (int)g_total_pages) {
        g_pre_rendered_page = -1;
        power_request_light_sleep();
        return;
    }
    if (is_external_page(next)) {
        g_pre_rendered_page = -1;
        power_request_light_sleep();
        return;
    }
    g_pre_abort = false;
    g_in_pre_render = true;
    t2_btn_capture_begin();
    unsigned long t0 = millis();

    int save = g_cur_page;
    g_cur_page = next;
    g_disp->setMode(BB_MODE_4BPP);
    g_disp->fillScreen(0x0F);
    render_page_content(next);
    g_cur_page = save;

    g_in_pre_render = false;
    // Coalesce a quick sequence (for example DOWN, DOWN) after the first
    // interrupt aborts pre-rendering, so the next main render can jump
    // directly to the final requested page.
    if (g_pre_abort && t2_btn_capture_pending()) {
        const uint32_t burst_start = millis();
        while ((uint32_t)(millis() - burst_start) < 280) {
            t2_btn_capture_poll();
            delay(5);
        }
    }
    t2_btn_capture_end();

    if (g_pre_abort) {
        g_pre_rendered_page = -1;
        Serial.printf("pre: aborted %lums\n", millis() - t0);
    } else {
        g_pre_rendered_page = next;
        Serial.printf("pre: page %d ready %lums\n", next, millis() - t0);
        power_request_light_sleep();
    }
}

// ═══════════════════════════════════
//  翻页
// ═══════════════════════════════════

static void turn_page(int new_page) {
    g_last_turn_ms = millis();
    loading_ui_begin();

    g_cur_page = new_page;
    g_disp->setMode(BB_MODE_4BPP);
    t2_btn_capture_begin();

    const bool pre_render_hit = (g_pre_rendered_page == new_page);
    const bool external = is_external_page(new_page);
    if (pre_render_hit) {
        // Keep the pre-rendered footer unchanged. Avoiding an RTC read and a
        // footer redraw here keeps the cache-hit page turn as short as possible.
    } else if (external) {
        g_disp->fillScreen(0x0f);
        render_page_content(new_page);
    } else {
        g_disp->clearWhite(false);
        render_page_content(new_page);
    }

    // A cache miss has already performed the complete black/white clear in
    // clearWhite(). Do not repeat CLEAR_FAST before sending the final page.
    // A cache hit has not cleared the physical panel, so it still needs it.
    const bool had_loading_overlay = loading_ui_take_shown();
    const int clear_mode = (had_loading_overlay || external)
        ? CLEAR_SLOW : (pre_render_hit ? CLEAR_FAST : CLEAR_NONE);
    g_disp->fullUpdate(clear_mode, false);
    g_disp->backupPlane();
    loading_ui_end();
    if (pre_render_hit) g_footer_show_rtc = !g_footer_show_rtc;
    t2_btn_capture_end();

    const bool skip_pre_render = g_skip_pre_render_once;
    g_skip_pre_render_once = false;
    if (!skip_pre_render && !app_is_shift() &&
        !t2_btn_capture_pending())
        pre_render_next_page();
}

void reader_txt_next_page() {
    if (g_cur_page + 1 < (int)g_total_pages) turn_page(g_cur_page + 1);
}

void reader_txt_prev_page() {
    if (g_cur_page > 0) turn_page(g_cur_page - 1);
}

void reader_txt_move_pages(int delta) {
    if (delta == 0 || g_total_pages == 0) return;
    int target = g_cur_page + delta;
    if (target < 0) target = 0;
    if (target >= (int)g_total_pages) target = (int)g_total_pages - 1;
    if (target != g_cur_page) turn_page(target);
}

bool reader_txt_jump_page(int page) {
    if (page < 0 || page >= (int)g_total_pages) return false;
    if (page != g_cur_page || g_footer_chapter_once[0]) turn_page(page);
    return true;
}

uint32_t reader_txt_page_offset(int page) {
    if (!g_page_offsets || page < 0 || page >= (int)g_total_pages) return 0;
    return g_page_offsets[page] & ~PAGE_FLAG_INDENT;
}

int reader_txt_page_for_offset(uint32_t offset) {
    if (!g_page_offsets || g_total_pages == 0) return -1;
    int lo = 0;
    int hi = (int)g_total_pages - 1;
    while (lo <= hi) {
        const int mid = lo + (hi - lo) / 2;
        const uint32_t value = g_page_offsets[mid] & ~PAGE_FLAG_INDENT;
        if (value <= offset) lo = mid + 1;
        else hi = mid - 1;
    }
    return hi < 0 ? 0 : hi;
}

uint32_t reader_txt_current_offset() {
    return reader_txt_page_offset(g_cur_page);
}

bool reader_txt_restore_offset(uint32_t offset) {
    const int page = reader_txt_page_for_offset(offset);
    if (page < 0) return false;
    g_cur_page = page;
    g_pre_rendered_page = -1;
    return true;
}

bool reader_txt_jump_offset(uint32_t offset) {
    const int page = reader_txt_page_for_offset(offset);
    return page >= 0 && reader_txt_jump_page(page);
}

void reader_txt_pre_render() {
    if (!app_is_shift() && !t2_btn_capture_pending()) pre_render_next_page();
}

void reader_txt_invalidate_pre_render() {
    g_pre_rendered_page = -1;
}

void reader_txt_save_page() {
    // pages.idx is disposable. User progress is saved by reader_document.
}

int reader_txt_current_page() { return g_cur_page; }
int reader_txt_total_pages()  { return (int)g_total_pages; }
uint32_t reader_txt_reading_time_sec() {
    return reader_document_reading_time_sec();
}

int reader_txt_bookmark_page(int slot) {
    if (slot < 0 || slot >= READER_BOOKMARK_COUNT) return -1;
    uint32_t page = g_bookmarks[slot];
    return page < g_total_pages ? (int)page : -1;
}

bool reader_txt_bookmark_set_current(int slot) {
    if (slot < 0 || slot >= READER_BOOKMARK_COUNT || !g_idx_path[0] ||
        g_cur_page < 0 || g_cur_page >= (int)g_total_pages) return false;

    g_bookmarks[slot] = (uint32_t)g_cur_page;
    Serial.printf("reader: bookmark %d = page %d\n", slot + 1,
                  g_cur_page + 1);
    return true;
}

bool reader_txt_bookmark_jump(int slot) {
    int page = reader_txt_bookmark_page(slot);
    if (page < 0) return false;
    g_cur_page = page;
    g_pre_rendered_page = -1;
    g_last_turn_ms = millis();
    return true;
}

// 重新显示当前页（从设置菜单等界面返回时调用）
void reader_txt_show_current() {
    if (!g_disp || !g_txt_file || !g_page_offsets) return;
    loading_ui_begin();
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_4BPP);
    const bool external = is_external_page(g_cur_page);
    if (external) g_disp->fillScreen(0x0f);
    else g_disp->clearWhite(false);
    render_page_content(g_cur_page);
    const bool had_loading_overlay = loading_ui_take_shown();
    g_disp->fullUpdate(had_loading_overlay || external
                           ? CLEAR_SLOW : CLEAR_NONE,
                       false);
    g_disp->backupPlane();
    loading_ui_end();
    t2_btn_capture_end();
    // 恢复后重新预渲染下一页
    if (!app_is_shift() && !t2_btn_capture_pending()) pre_render_next_page();
}

// ═══════════════════════════════════
//  页渲染
// ═══════════════════════════════════

void reader_txt_render() {
    if (!g_disp || !g_txt_file || !g_page_offsets) return;
    if (g_cur_page >= (int)g_total_pages) return;

    utf8font_select_font(UTF8FONT_BODY);
    g_disp->setMode(BB_MODE_4BPP);
    uint8_t* buf = g_disp->currentBuffer();
    int scr_w = g_disp->width();
    int scr_h = g_disp->height();
    int step  = line_step();
    int bottom = scr_h - READER_MARGIN_BOTTOM;
    int content_bottom = bottom;
    bool page_has_content = false;

    uint32_t raw = g_page_offsets[g_cur_page];
    bool page_indent = (raw & PAGE_FLAG_INDENT) != 0;
    uint32_t off = raw & ~PAGE_FLAG_INDENT;
    ParagraphLayout paragraph = layout_before_offset(off);
    fseek(g_txt_file, off, SEEK_SET);

    int cur_x = g_x + paragraph.left_indent +
                (page_indent ? paragraph.first_indent : 0);
    int cur_y = g_y;
    bool indent_next = false;
    bool page_full = false;
    static char rbuf[4096];
    size_t remain = 0;
    uint16_t capture_divider = 0;
    uint32_t decoration_next_boundary = 0;
    uint8_t decoration_flags = 0;

    struct PendingBottomNote {
        char* text;
        size_t size;
        int height;
    };
    static constexpr int MAX_BOTTOM_NOTES = 32;
    PendingBottomNote bottom_notes[MAX_BOTTOM_NOTES] = {};
    int bottom_note_count = 0;
    auto free_bottom_notes = [&]() {
        for (int n = 0; n < bottom_note_count; ++n) {
            free(bottom_notes[n].text);
            bottom_notes[n].text = nullptr;
        }
        bottom_note_count = 0;
    };

    while (!page_full && cur_y + step <= content_bottom) {
        if (pre_render_should_abort()) {
            free_bottom_notes();
            return;
        }
        size_t n = fread(rbuf + remain, 1, sizeof(rbuf) - remain, g_txt_file);
        if (n == 0) break;
        n += remain;
        remain = 0;

        size_t i = 0;
        while (i < n && !page_full && cur_y + step <= content_bottom) {
            if ((++capture_divider & 63U) == 0) t2_btn_capture_poll();
            if (pre_render_should_abort()) {
                free_bottom_notes();
                return;
            }
            if ((uint8_t)rbuf[i] == LAYOUT_RECORD &&
                n - i < LAYOUT_RECORD_SIZE) {
                memmove(rbuf, rbuf + i, n - i);
                remain = n - i;
                break;
            }
            ParagraphLayout next_layout = {};
            if (parse_layout_record(rbuf + i, n - i, &next_layout)) {
                paragraph = next_layout;
                cur_x = g_x + paragraph.left_indent +
                        paragraph.first_indent;
                indent_next = false;
                i += LAYOUT_RECORD_SIZE;
                continue;
            }
            if ((uint8_t)rbuf[i] == 0x1d) {
                utf8font_select_font(UTF8FONT_BODY);
                step = line_step();
                if (i + 3 > n) {
                    memmove(rbuf, rbuf + i, n - i);
                    remain = n - i;
                    break;
                }
                const size_t note_size = (uint8_t)rbuf[i + 1] |
                    ((size_t)(uint8_t)rbuf[i + 2] << 8);
                const size_t record_size = 3 + note_size;
                if (i + record_size > n) {
                    memmove(rbuf, rbuf + i, n - i);
                    remain = n - i;
                    break;
                }
                const int note_height = note_line_count(rbuf + i + 3,
                                                        note_size) * step +
                    NOTE_PADDING_TOP + NOTE_PADDING_BOTTOM;
                const int note_reserve = note_height + NOTE_BOX_GAP;
                if (page_has_content &&
                    cur_y + step > content_bottom - note_reserve) {
                    page_full = true;
                    continue;
                }
                if (!page_has_content) {
                    g_disp->drawRect(g_x, cur_y, g_max_w,
                                     note_height, 0);
                    draw_note_text(rbuf + i + 3, note_size,
                                   cur_y + NOTE_PADDING_TOP,
                                   buf, scr_w, scr_h);
                    if (!g_in_pre_render)
                        Serial.printf("reader: note page=%d placement=next-page-top bytes=%u\n",
                                      g_cur_page + 1, (unsigned)note_size);
                    cur_y += note_height + NOTE_BOX_GAP;
                    page_has_content = true;
                } else {
                    content_bottom -= note_reserve;
                    char* copy = bottom_note_count < MAX_BOTTOM_NOTES
                        ? static_cast<char*>(ps_malloc(note_size + 1))
                        : nullptr;
                    if (copy) {
                        memcpy(copy, rbuf + i + 3, note_size);
                        copy[note_size] = 0;
                        bottom_notes[bottom_note_count++] = {
                            copy, note_size, note_height};
                    } else {
                        Serial.printf(
                            "reader: note queue full/allocation failed page=%d\n",
                            g_cur_page + 1);
                    }
                    if (!g_in_pre_render)
                        Serial.printf("reader: note page=%d placement=page-bottom bytes=%u\n",
                                      g_cur_page + 1, (unsigned)note_size);
                }
                i += record_size;
                continue;
            }
            uint8_t len = utf8_char_length((uint8_t)rbuf[i]);
            if (len == 0) { i++; continue; }
            if (i + len > n) {
                memmove(rbuf, rbuf + i, n - i);
                remain = n - i;
                break;
            }

            const uint32_t character_offset =
                (uint32_t)ftell(g_txt_file) - (uint32_t)n + (uint32_t)i;
            uint16_t cp = decode_utf8_to_codepoint(&rbuf[i], len);
            i += len;

            select_font_for_offset(character_offset);
            step = line_step();

            if (cp == '\f') {
                page_full = true;
                continue;
            }

            if (cp == '\n') {
                indent_next = true;
                cur_x = g_x + paragraph.left_indent;
                cur_y += paragraph_step();
                if (cur_y + step > content_bottom) page_full = true;
                continue;
            }
            if (cp == '\r') continue;

            const bool heading_font =
                utf8font_current_font() == UTF8FONT_HEADING;
            if (heading_font &&
                (indent_next || (!page_has_content &&
                                 cur_x == g_x + paragraph.left_indent +
                                          paragraph.first_indent))) {
                cur_x = g_x + paragraph.left_indent;
                indent_next = false;
            } else if (indent_next) {
                cur_x = g_x + paragraph.left_indent +
                        paragraph.first_indent;
                indent_next = false;
            }

            uint8_t adv = get_glyph_adv_width(cp);
            if (adv == 0) adv = (uint8_t)(g_line_h / 2);

            if (cur_x + adv > g_x + g_max_w && cur_x > g_x) {
                if (!is_line_start_forbidden(cp)) {
                    cur_x = g_x + paragraph.left_indent;
                    cur_y += step;
                    if (cur_y + step > content_bottom) { page_full = true; continue; }
                    // 继续画这个字
                }
            }

            if (character_offset >= decoration_next_boundary) {
                decoration_flags = decorations_for_offset(
                    character_offset, &decoration_next_boundary);
            }
            const int font_height = current_font_height();
            if (decoration_flags & READER_DECORATION_HIGHLIGHT) {
                const int background_w = min((int)adv, scr_w - cur_x);
                const int background_h = min(font_height, scr_h - cur_y);
                if (background_w > 0 && background_h > 0)
                    g_disp->fillRect(cur_x, cur_y, background_w,
                                     background_h, 5);
                utf8font_draw_glyph_buf_blended(
                    cp, cur_x, cur_y, buf, scr_w, scr_h);
            } else {
                utf8font_draw_glyph_buf(cp, cur_x, cur_y,
                                        buf, scr_w, scr_h);
            }
            if (decoration_flags & READER_DECORATION_UNDERLINE) {
                const int line_y = min(cur_y + step - 3,
                                       cur_y + font_height + 2);
                if (decoration_flags & READER_DECORATION_DOTTED)
                    draw_patterned_rule(cur_x, line_y, adv, 2, 6);
                else if (decoration_flags & READER_DECORATION_DASHED)
                    draw_patterned_rule(cur_x, line_y, adv, 8, 13);
                else
                    g_disp->fillRect(cur_x, line_y, adv, 2, BBEP_BLACK);
            }
            if (decoration_flags & READER_DECORATION_STRIKE) {
                const int line_y = cur_y + font_height * 55 / 100;
                g_disp->fillRect(cur_x, line_y, adv, 2, BBEP_BLACK);
            }
            if (decoration_flags & READER_DECORATION_OVERLINE)
                g_disp->fillRect(cur_x, cur_y + 1, adv, 2, BBEP_BLACK);
            cur_x += adv;
            page_has_content = true;
        }
    }

    // ── 底部居中页码 ──
    // content_bottom now points at the top of the complete reserved note
    // area. Drawing in source order keeps earlier references above later ones.
    int note_y = content_bottom;
    for (int n = 0; n < bottom_note_count; ++n) {
        const PendingBottomNote& note = bottom_notes[n];
        g_disp->drawRect(g_x, note_y, g_max_w, note.height, 0);
        draw_note_text(note.text, note.size, note_y + NOTE_PADDING_TOP,
                       buf, scr_w, scr_h);
        note_y += note.height + NOTE_BOX_GAP;
    }
    free_bottom_notes();

    utf8font_select_font(UTF8FONT_BODY);
    char pn[32];
    format_footer_center(pn, sizeof(pn));
    char footer_source[320];
    if (!g_in_pre_render && g_footer_chapter_once[0]) {
        snprintf(footer_source, sizeof(footer_source), "%s %s", pn,
                 g_footer_chapter_once);
    } else {
        strncpy(footer_source, pn, sizeof(footer_source) - 1);
        footer_source[sizeof(footer_source) - 1] = 0;
    }
    int mv = sysmode_read_battery_mv();
    char vs[16];
    sysmode_format_footer_battery(vs, sizeof(vs), mv);
    const int battery_w = utf8font_measure_text(vs);
    int footer_left = 5 + battery_w + g_line_h / 5;
    int footer_right = scr_w - 500;
    if (app_is_shift()) {
        const int shift_w = utf8font_measure_text("SHIFT");
        const int shift_x = scr_w * 3 / 4 - shift_w / 2;
        // Keep one-third of a glyph between a possibly long chapter title and
        // the separately refreshed SHIFT overlay.
        footer_right = min(footer_right, shift_x - g_line_h / 3);
    }
    if (footer_right <= footer_left) {
        footer_left = 0;
        footer_right = scr_w;
    }
    char footer_center[320];
    fit_footer_ellipsis(footer_source, footer_center, sizeof(footer_center),
                        footer_right - footer_left);
    const int footer_w = utf8font_measure_text(footer_center);
    int pn_x = footer_left + max(0, (footer_right - footer_left - footer_w) / 2);
    if (pn_x < 0) pn_x = 0;
    int foot_y = scr_h - g_line_h - 2;
    if (foot_y < g_y) foot_y = g_y;

    // ── 左下角电压 ──
    const bool footer_warning =
        sysmode_begin_footer_warning(*g_disp, foot_y, mv);
    // Single-line clipping prevents a long chapter title from wrapping into
    // the body or crossing into the SHIFT indicator.
    if (footer_warning) {
        utf8font_drawSingleLine_inverted_buf(
            footer_center, pn_x, foot_y, footer_right, g_line_h,
            g_disp->currentBuffer(), scr_w, scr_h);
    } else {
        utf8font_drawSingleLine_buf(footer_center, pn_x, foot_y, footer_right,
                                    g_line_h, g_disp->currentBuffer(),
                                    scr_w, scr_h);
    }
    sysmode_draw_footer_text(*g_disp, footer_warning, vs, 5, foot_y, 500,
                             g_line_h);

    draw_footer_time(!g_in_pre_render, footer_warning);

    if (!g_in_pre_render) g_footer_chapter_once[0] = 0;

}

static void draw_footer_time(bool advance_rotation, bool footer_warning) {
    if (!g_disp) return;
    const int scr_w = g_disp->width();
    const int scr_h = g_disp->height();
    int foot_y = scr_h - g_line_h - 2;
    if (foot_y < g_y) foot_y = g_y;

    char ts[16];
    const ReaderFooterRightMode mode = app_settings_footer_right_mode();
    const bool show_rtc = mode == READER_FOOTER_RIGHT_CLOCK ||
        (mode == READER_FOOTER_RIGHT_ALTERNATE && g_footer_show_rtc);
    if (show_rtc) {
        sysmode_format_rtc_time(ts, sizeof(ts));
    } else {
        const uint32_t sec = reader_document_reading_time_sec();
        snprintf(ts, sizeof(ts), "%uh%um", (unsigned)(sec / 3600),
                 (unsigned)((sec % 3600) / 60));
    }
    if (advance_rotation && mode == READER_FOOTER_RIGHT_ALTERNATE)
        g_footer_show_rtc = !g_footer_show_rtc;
    const int tw = utf8font_measure_text(ts);
    sysmode_draw_footer_text(*g_disp, footer_warning, ts, scr_w - tw - 5,
                             foot_y, scr_w - 5, g_line_h);
}
