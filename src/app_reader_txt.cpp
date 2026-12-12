#include "reader_storage.h"
#include "app_reader_txt.h"
#include "app_settings.h"
#include "app_reader.h"
#include "utf8font.h"
#include "ui_text.h"
#include "vectorfont.h"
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
//  索引文件结构（v7：页偏移 u32 + 注释/图注内偏移 u16 + 前页正文终点 u32）
// ═══════════════════════════════════

#define IDX_FILE_VER    9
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
static uint32_t* g_page_forward_ends = nullptr; // Body already drawn before a continued note.
static uint16_t* g_page_note_offsets = nullptr;  // 续页在注释正文内的字节偏移
static uint32_t  g_total_pages  = 0;
static char      g_txt_path[512] = {0};
static char      g_idx_path[512] = {0};
static char      g_storage_id[17] = {0};
static FILE*     g_txt_file = nullptr;
static ReaderTxtExternalPageFn g_external_page = nullptr;
static ReaderTxtExternalRenderFn g_external_render = nullptr;
static ReaderTxtInlineImageRenderFn g_inline_image_render = nullptr;
static ReaderTxtInlineImageSizeFn g_inline_image_size = nullptr;
static const ReaderTextStyleSpan* g_style_spans = nullptr;
static int g_style_span_count = 0;
static const ReaderTextStyleSpan* g_active_style = nullptr;
static const ReaderTextDecorationSpan* g_decoration_spans = nullptr;
static int g_decoration_span_count = 0;

static uint32_t g_last_turn_ms = 0;
// The phase for the next rendered page. A cached turn consumes it the same way.
static bool g_footer_alternate_phase = false;
static char g_footer_chapter_once[256] = {};
static bool g_screenshot_render = false;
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

// ISR request and confirmed renderer cancellation are separate: a shared
// expander interrupt can arrive after the last cancellation hook.
static volatile bool g_pre_abort = false;
static bool g_pre_render_cancelled = false;
static bool g_in_pre_render = false;  // 区分预渲染和正常渲染
static uint32_t g_pre_power_service_ms = 0;
#define PCA9535_INT 1

static void IRAM_ATTR btn_isr() { g_pre_abort = true; }

static bool pre_render_should_abort() {
    if (!g_in_pre_render) return false;

    // The ED115OC1 high-voltage rails shut down autonomously after PWRUP is
    // released. Advance the remaining VDD/WAKEUP shutdown while CPU-only page
    // rendering is in progress, without introducing a second task or I2C race.
    const uint32_t now = millis();
    if (g_disp &&
        (g_pre_power_service_ms == 0 ||
         (uint32_t)(now - g_pre_power_service_ms) >= 5)) {
        g_disp->servicePower();
        g_pre_power_service_ms = now;
    }

    if (!g_pre_abort) return false;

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
    g_pre_render_cancelled = true;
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
    snprintf(out, sz, "%s/%s/pages.idx", reader_storage_cache_root(), g_storage_id);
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
        (uint32_t)utf8font_font_height(UTF8FONT_SMALL),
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
            g_style_spans[i].font_id, g_style_spans[i].flags,
            g_style_spans[i].vector_px};
        for (uint32_t value : style_values) {
            for (int shift = 0; shift < 32; shift += 8) {
                hash ^= (uint8_t)(value >> shift);
                hash *= 16777619U;
            }
        }
    }
    if (reader_txt_has_vector_styles()) {
        for (VectorFont font : {VECTORFONT_CHINESE_1, VECTORFONT_CHINESE_2, VECTORFONT_ENGLISH}) {
            char path[64];
            snprintf(path, sizeof(path), "/sdcard/font/%s", vectorfont_filename(font));
            struct stat source = {};
            if (stat(path, &source) != 0) continue;
            hash = (hash ^ (uint32_t)source.st_size) * 16777619U;
            hash = (hash ^ (uint32_t)source.st_mtime) * 16777619U;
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
    g_page_note_offsets = (uint16_t*)ps_malloc(
        g_total_pages * sizeof(uint16_t));
    g_page_forward_ends = (uint32_t*)ps_malloc(g_total_pages * sizeof(uint32_t));
    if (!g_page_offsets || !g_page_note_offsets || !g_page_forward_ends) {
        free(g_page_offsets);
        free(g_page_note_offsets);
        free(g_page_forward_ends);
        g_page_forward_ends = nullptr;
        g_page_offsets = nullptr;
        g_page_note_offsets = nullptr;
        fclose(f);
        return false;
    }

    if (fread(g_page_offsets, sizeof(uint32_t), g_total_pages, f) != g_total_pages ||
        fread(g_page_note_offsets, sizeof(uint16_t), g_total_pages, f) !=
            g_total_pages ||
        fread(g_page_forward_ends, sizeof(uint32_t), g_total_pages, f) != g_total_pages) {
        free(g_page_offsets);
        free(g_page_note_offsets);
        free(g_page_forward_ends);
        g_page_forward_ends = nullptr;
        g_page_offsets = nullptr;
        g_page_note_offsets = nullptr;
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
    fwrite(g_page_note_offsets, sizeof(uint16_t), g_total_pages, f);
    fwrite(g_page_forward_ends, sizeof(uint32_t), g_total_pages, f);
    fclose(f);
    Serial.printf("reader: 保存索引 %u 页\n", g_total_pages);
    return true;
}

// ═══════════════════════════════════
//  标点避头尾
// ═══════════════════════════════════

// Closing punctuation must remain with the preceding character.
static bool is_line_start_forbidden(uint32_t cp) {
    return cp == 0x3001 || cp == 0x3002 || cp == 0x3005 ||
           cp == 0x3009 || cp == 0x300b || cp == 0x300d ||
           cp == 0x300f || cp == 0x3011 || cp == 0x3015 ||
           cp == 0x3017 || cp == 0x3019 || cp == 0x301b ||
           cp == 0x301e || cp == 0x301f || cp == 0xff01 ||
           cp == 0xff09 || cp == 0xff0c || cp == 0xff0e ||
           cp == 0xff1a || cp == 0xff1b || cp == 0xff1f ||
           cp == 0xff3d || cp == 0xff5d || cp == 0x2019 ||
           cp == 0x201d || cp == 0x00bb;
}

// Opening punctuation must remain with at least the following character.
static bool is_line_end_forbidden(uint32_t cp) {
    return cp == '(' || cp == '[' || cp == '{' || cp == 0x00ab ||
           cp == 0x2018 || cp == 0x201c || cp == 0x3008 ||
           cp == 0x300a || cp == 0x300c || cp == 0x300e ||
           cp == 0x3010 || cp == 0x3014 || cp == 0x3016 ||
           cp == 0x3018 || cp == 0x301a || cp == 0x301d ||
           cp == 0xff08 || cp == 0xff3b || cp == 0xff5b;
}

// Keep words intact for scripts whose normal typography uses spaces between
// words. CJK and Hangul deliberately remain on the existing character-based
// line-breaking path; Thai/Lao require dictionary segmentation and therefore
// also retain the safe character fallback.
static bool is_spaced_word_core(uint32_t cp) {
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z') || cp == '_' ||
           (cp >= 0x00c0 && cp <= 0x02af) ||  // Latin extensions
           (cp >= 0x0370 && cp <= 0x052f) ||  // Greek, Coptic, Cyrillic
           (cp >= 0x0531 && cp <= 0x058f) ||  // Armenian
           (cp >= 0x05d0 && cp <= 0x05ea) ||  // Hebrew letters
           (cp >= 0x0620 && cp <= 0x064a) ||
           (cp >= 0x0660 && cp <= 0x0669) ||
           (cp >= 0x0671 && cp <= 0x06d3) ||
           (cp >= 0x06f0 && cp <= 0x06fc) ||
           (cp >= 0x0750 && cp <= 0x077f) ||  // Arabic supplements
           (cp >= 0x0900 && cp <= 0x0d7f) ||  // common Indic scripts
           (cp >= 0x10a0 && cp <= 0x10ff) ||  // Georgian
           (cp >= 0x1200 && cp <= 0x137f) ||  // Ethiopic
           (cp >= 0x1e00 && cp <= 0x1eff);
}

static bool is_word_joiner(uint32_t cp) {
    return cp == '\'' || cp == 0x2019 || cp == 0x02bc || cp == 0x00a0 ||
           (cp >= 0x0300 && cp <= 0x036f) ||
           (cp >= 0x0591 && cp <= 0x05c7) ||
           (cp >= 0x064b && cp <= 0x065f);
}

static bool is_word_break_suffix(uint32_t cp) {
    return cp == '-' || cp == '/' || cp == ',' || cp == '.' ||
           cp == ';' || cp == ':' || cp == '!' || cp == '?' ||
           cp == ')' || cp == ']' || cp == '}' || cp == 0x2010 ||
           cp == 0x2013 || cp == 0x2014 || cp == 0x201d ||
           cp == 0x2019 || cp == 0x00bb || is_line_start_forbidden(cp);
}

static bool is_explicit_word_break(uint32_t cp) {
    return cp == '-' || cp == '/' || cp == 0x2010 || cp == 0x2013 ||
           cp == 0x2014;
}

static bool is_word_opening_prefix(uint32_t cp) {
    return cp == '"' || cp == '\'' || cp == '(' || cp == '[' || cp == '{' ||
           cp == 0x00ab || cp == 0x2018 || cp == 0x201c ||
           cp == 0x3008 || cp == 0x300a || cp == 0x300c ||
           cp == 0x300e || cp == 0x3010 || cp == 0x3014 ||
           cp == 0x3016 || cp == 0x3018 || cp == 0x301a ||
           cp == 0x301d || cp == 0xff08 || cp == 0xff3b ||
           cp == 0xff5b;
}

static int glyph_advance(uint32_t cp) {
    uint8_t advance = get_glyph_adv_width(cp);
    if (g_active_style && g_active_style->vector_px && advance) {
        const int size = g_active_style->vector_px;
        if (cp >= 0x20 && !utf8font_is_ignorable(cp)) {
            int measured = vectorfont_glyph_advance(cp, size);
            if (measured < 0 && vectorfont_last_error() == VECTORFONT_OUT_OF_MEMORY) {
                utf8font_trim_glyph_cache();
                measured = vectorfont_glyph_advance(cp, size);
                if (measured < 0 && vectorfont_last_error() == VECTORFONT_OUT_OF_MEMORY &&
                    reader_document_release_current_frame())
                    measured = vectorfont_glyph_advance(cp, size);
            }
            if (measured >= 0) return measured;
        }
        return max(1, (int)advance * size / READER_BODY_FONT_PX);
    }
    return advance ? advance : max(1, g_line_h / 2);
}

struct WordMeasure {
    int width;
    bool complete;
};

static WordMeasure measure_spaced_word(const char* text, size_t size,
                                       bool end_is_complete) {
    WordMeasure result = {0, end_is_complete};
    size_t i = 0;
    bool have_core = false;
    while (i < size) {
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) {
            result.complete = false;
            return result;
        }
        const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
        if (is_spaced_word_core(cp) || (have_core && is_word_joiner(cp))) {
            result.width += glyph_advance(cp);
            have_core = have_core || is_spaced_word_core(cp);
            i += len;
            continue;
        }
        if (have_core && is_word_break_suffix(cp)) {
            result.width += glyph_advance(cp);
            i += len;
            if (is_explicit_word_break(cp)) {
                result.complete = true;
                return result;
            }
            continue;
        }
        result.complete = true;
        return result;
    }
    return result;
}

static bool measure_word_unit(const char* text, size_t size,
                              bool end_is_complete, bool in_word,
                              WordMeasure* result) {
    if (!text || size == 0 || !result) return false;
    const uint8_t first_len = utf8_char_length((uint8_t)text[0]);
    if (first_len == 0 || first_len > size) return false;
    const uint32_t first = decode_utf8_to_codepoint(text, first_len);
    if (!in_word && is_spaced_word_core(first)) {
        *result = measure_spaced_word(text, size, end_is_complete);
        return true;
    }
    if (in_word || !is_word_opening_prefix(first)) return false;

    int prefix_width = 0;
    size_t i = 0;
    while (i < size) {
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) {
            *result = {0, false};
            return true;
        }
        const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
        if (!is_word_opening_prefix(cp)) break;
        prefix_width += glyph_advance(cp);
        i += len;
    }
    if (i == size) {
        *result = {0, end_is_complete};
        return !end_is_complete;
    }
    const uint8_t next_len = utf8_char_length((uint8_t)text[i]);
    if (next_len == 0 || i + next_len > size) {
        *result = {0, false};
        return true;
    }
    if (!is_spaced_word_core(decode_utf8_to_codepoint(text + i, next_len)))
        return false;
    *result = measure_spaced_word(text + i, size - i, end_is_complete);
    result->width += prefix_width;
    return true;
}

static bool measure_kinsoku_unit(const char* text, size_t size,
                                 bool end_is_complete,
                                 WordMeasure* result) {
    if (!text || size == 0 || !result) return false;
    const uint8_t first_len = utf8_char_length((uint8_t)text[0]);
    if (first_len == 0 || first_len > size) return false;
    const uint32_t first = decode_utf8_to_codepoint(text, first_len);
    if (utf8font_is_line_break(first) || utf8font_is_ignorable(first) ||
        first == ' ' || first == '\t') return false;

    int width = glyph_advance(first);
    size_t i = first_len;
    // Chinese ellipses and em dashes are commonly encoded as two repeated
    // characters; keep each visual pair together without forbidding breaks
    // around a single Western em dash.
    if (first == 0x2026 || first == 0x2014) {
        if (i == size) {
            *result = {0, end_is_complete};
            return !end_is_complete;
        }
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) {
            *result = {0, false};
            return true;
        }
        const uint32_t next = decode_utf8_to_codepoint(text + i, len);
        if (next == first) {
            *result = {width + glyph_advance(next), true};
            return true;
        }
    }
    if (is_line_end_forbidden(first)) {
        while (i < size) {
            const uint8_t len = utf8_char_length((uint8_t)text[i]);
            if (len == 0 || i + len > size) {
                *result = {0, false};
                return true;
            }
            const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
            if (!is_line_end_forbidden(cp)) break;
            width += glyph_advance(cp);
            i += len;
        }
        if (i == size) {
            *result = {0, end_is_complete};
            return !end_is_complete;
        }
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) {
            *result = {0, false};
            return true;
        }
        const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
        if (utf8font_is_line_break(cp) || cp == ' ' || cp == '\t')
            return false;
        width += glyph_advance(cp);
        i += len;
    } else {
        if (i == size) {
            *result = {0, end_is_complete};
            return !end_is_complete;
        }
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) {
            *result = {0, false};
            return true;
        }
        const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
        if (!is_line_start_forbidden(cp)) return false;
    }
    while (i < size) {
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) {
            *result = {0, false};
            return true;
        }
        const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
        if (!is_line_start_forbidden(cp)) break;
        width += glyph_advance(cp);
        i += len;
    }
    *result = {width, i < size || end_is_complete};
    return true;
}

static bool measure_layout_unit(const char* text, size_t size,
                                bool end_is_complete, bool in_word,
                                WordMeasure* result) {
    if (measure_word_unit(text, size, end_is_complete, in_word, result))
        return true;
    return measure_kinsoku_unit(text, size, end_is_complete, result);
}

// ═══════════════════════════════════
//  排版建索引
// ═══════════════════════════════════

static const ReaderTextStyleSpan* font_for_offset(uint32_t offset) {
    int low = 0;
    int high = g_style_span_count - 1;
    while (low <= high) {
        const int mid = low + (high - low) / 2;
        const ReaderTextStyleSpan& span = g_style_spans[mid];
        if (offset < span.start_offset) high = mid - 1;
        else if (offset >= span.end_offset) low = mid + 1;
        else return &span;
    }
    return nullptr;
}

static void select_font_for_offset(uint32_t offset) {
    g_active_style = font_for_offset(offset);
    if (!g_active_style || !utf8font_select_font(g_active_style->font_id))
        utf8font_select_font(UTF8FONT_BODY);
}

static void select_note_font() {
    g_active_style = nullptr;
    if (!utf8font_select_font(UTF8FONT_SMALL))
        utf8font_select_font(UTF8FONT_BODY);
}

static uint8_t decorations_for_offset(uint32_t offset,
                                      uint32_t* next_boundary) {
    uint8_t flags = 0;
    uint32_t next = UINT32_MAX;
    int font_depth[2] = {-1, -1};
    const uint8_t bits[] = {READER_DECORATION_BOLD, READER_DECORATION_ITALIC};
    for (int i = 0; i < g_decoration_span_count; ++i) {
        const ReaderTextDecorationSpan& span = g_decoration_spans[i];
        if (offset >= span.start_offset && offset < span.end_offset) {
            flags |= span.flags & ~(READER_DECORATION_BOLD | READER_DECORATION_ITALIC);
            for (int k = 0; k < 2; ++k) {
                const uint8_t bit = bits[k];
                if ((span.font_mask & bit) && span.depth > font_depth[k]) {
                    font_depth[k] = span.depth;
                    flags = (flags & ~bit) | (span.flags & bit);
                }
            }
        }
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
    if (g_active_style && g_active_style->vector_px) return g_active_style->vector_px;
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
static constexpr int NOTE_FRAME_WIDTH = 3;

static constexpr int CAPTION_BOX_GAP = 20;
static constexpr int CAPTION_MIN_RESERVE = 14 + 18;
static constexpr uint8_t IMAGE_RECORD = 0x1b;
static constexpr size_t IMAGE_RECORD_HEADER_SIZE = 10;
static constexpr uint8_t IMAGE_FLAG_INLINE = 1;
static constexpr uint8_t CAPTION_RECORD = 0x1a;
static constexpr size_t CAPTION_RECORD_HEADER_SIZE = 5;

static constexpr uint8_t LAYOUT_RECORD = 0x1c;
static constexpr size_t LAYOUT_RECORD_SIZE = 7;

struct ParagraphLayout {
    int first_indent;
    int left_indent;
};

struct InlineImageRecord {
    uint16_t source_width;
    uint16_t source_height;
    uint16_t path_size;
    size_t record_size;
    const char* path;
    uint8_t flags;
};

static bool parse_image_record(const char* data, size_t available,
                               InlineImageRecord* image) {
    if (!data || available < IMAGE_RECORD_HEADER_SIZE ||
        (uint8_t)data[0] != IMAGE_RECORD || data[1] != 'I' ||
        data[2] != 'M') return false;
    const uint16_t path_size = (uint8_t)data[7] |
        ((uint16_t)(uint8_t)data[8] << 8);
    const size_t record_size = IMAGE_RECORD_HEADER_SIZE + path_size;
    if (available < record_size) return false;
    if (image) {
        image->source_width = (uint8_t)data[3] |
            ((uint16_t)(uint8_t)data[4] << 8);
        image->source_height = (uint8_t)data[5] |
            ((uint16_t)(uint8_t)data[6] << 8);
        image->path_size = path_size;
        image->record_size = record_size;
        image->path = data + IMAGE_RECORD_HEADER_SIZE;
        image->flags = (uint8_t)data[9];
    }
    return true;
}

static void image_record_size(const InlineImageRecord& image, int* width,
                              int* height) {
    int source_w = image.source_width;
    int source_h = image.source_height;
    if ((source_w <= 0 || source_h <= 0) && g_inline_image_size) {
        char resource[512] = {};
        const size_t copy_size = min((size_t)sizeof(resource) - 1,
                                     (size_t)image.path_size);
        memcpy(resource, image.path, copy_size);
        g_inline_image_size(resource, &source_w, &source_h);
    }
    if (source_w <= 0 || source_h <= 0) {
        source_w = current_font_height();
        source_h = current_font_height();
    }
    if (image.flags & IMAGE_FLAG_INLINE) {
        const int target_h = min(current_font_height(), source_h * 4);
        *height = max(1, target_h);
        *width = max(1, min(g_max_w,
            (int)((int64_t)source_w * target_h / source_h)));
        return;
    }
    const int maximum_h = max(line_step(),
        g_disp->height() - READER_MARGIN_BOTTOM - g_y);
    int64_t scale_num = min((int64_t)g_max_w * 1000 / source_w,
                            (int64_t)maximum_h * 1000 / source_h);
    scale_num = min((int64_t)4000, max((int64_t)1, scale_num));
    *width = max(1, (int)(source_w * scale_num / 1000));
    *height = max(1, (int)(source_h * scale_num / 1000));
}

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

static void draw_note_frame(int y, int height) {
    for (int inset = 0; inset < NOTE_FRAME_WIDTH; ++inset) {
        g_disp->drawRect(g_x + inset, y + inset,
                         g_max_w - inset * 2, height - inset * 2, 0);
    }
}

struct NoteFragment {
    size_t bytes;
    int lines;
};

// Return the largest UTF-8 prefix that occupies at most max_lines.  Splitting
// only happens at a rendered line boundary, so a continuation always starts
// at the left edge and never repeats or loses a glyph.
static NoteFragment note_fragment_for_lines(const char* text, size_t size,
                                            int max_lines) {
    select_note_font();
    if (!text || size == 0 || max_lines <= 0) return {0, 0};
    int lines = 1;
    const int left = note_text_left();
    const int right = left + note_text_width();
    int x = left;
    size_t i = 0;
    bool in_word = false;
    while (i < size) {
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) { ++i; continue; }
        const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
        WordMeasure word = {0, true};
        if (measure_layout_unit(text + i, size - i, true, in_word, &word)) {
            if (word.width <= right - left && x > left &&
                x + word.width > right) {
                if (lines >= max_lines) break;
                ++lines;
                x = left;
            }
        }
        if (utf8font_is_line_break(cp)) {
            if (lines >= max_lines) {
                // Consume a leading separator to guarantee forward progress;
                // otherwise leave it for the next fragment's blank line.
                if (i == 0) i += len;
                break;
            }
            i += len;
            ++lines;
            x = left;
            in_word = false;
            continue;
        }
        if (utf8font_is_ignorable(cp)) { i += len; continue; }
        const int adv = glyph_advance(cp);
        if (cp == ' ' && x + adv > right) {
            x = right;
            i += len;
            in_word = false;
            continue;
        }
        if (x + adv > right && x > left &&
            !is_line_start_forbidden(cp)) {
            if (lines >= max_lines) break;
            ++lines;
            x = left;
        }
        x += adv;
        i += len;
        if (is_spaced_word_core(cp)) in_word = true;
        else if (!(in_word && is_word_joiner(cp))) in_word = false;
    }
    return {i, lines};
}

static int note_max_lines_for_height(int available_height) {
    const int text_height = available_height - NOTE_PADDING_TOP -
                            NOTE_PADDING_BOTTOM;
    return text_height >= line_step() ? text_height / line_step() : 0;
}

static bool append_page_entry(uint32_t** offsets, uint16_t** note_offsets,
                              uint32_t** forward_ends, int* count, int* capacity,
                              uint32_t forward_end, uint32_t offset,
                              uint16_t note_offset) {
    if (*count >= *capacity) {
        const int grown_capacity = *capacity * 2;
        uint32_t* grown_offsets = (uint32_t*)ps_malloc(
            grown_capacity * sizeof(uint32_t));
        uint16_t* grown_note_offsets = (uint16_t*)ps_malloc(
            grown_capacity * sizeof(uint16_t));
        uint32_t* grown_forward_ends = (uint32_t*)ps_malloc(
            grown_capacity * sizeof(uint32_t));
        if (!grown_offsets || !grown_note_offsets || !grown_forward_ends) {
            free(grown_forward_ends);
            free(grown_offsets);
            free(grown_note_offsets);
            return false;
        }
        memcpy(grown_offsets, *offsets, *count * sizeof(uint32_t));
        memcpy(grown_note_offsets, *note_offsets,
               *count * sizeof(uint16_t));
        memcpy(grown_forward_ends, *forward_ends, *count * sizeof(uint32_t));
        free(*forward_ends);
        *forward_ends = grown_forward_ends;
        free(*offsets);
        free(*note_offsets);
        *offsets = grown_offsets;
        *note_offsets = grown_note_offsets;
        *capacity = grown_capacity;
    }
    (*forward_ends)[*count] = forward_end;
    (*offsets)[*count] = offset;
    (*note_offsets)[*count] = note_offset;
    ++*count;
    return true;
}

static void draw_note_text(const char* text, size_t size, int y,
                           uint8_t* screen, int screen_w, int screen_h) {
    select_note_font();
    const int left = note_text_left();
    const int right = left + note_text_width();
    int x = left;
    size_t i = 0;
    bool in_word = false;
    while (i < size) {
        const uint8_t len = utf8_char_length((uint8_t)text[i]);
        if (len == 0 || i + len > size) { ++i; continue; }
        const uint32_t cp = decode_utf8_to_codepoint(text + i, len);
        WordMeasure word = {0, true};
        if (measure_layout_unit(text + i, size - i, true, in_word, &word)) {
            if (word.width <= right - left && x > left &&
                x + word.width > right) {
                x = left;
                y += line_step();
            }
        }
        i += len;
        if (utf8font_is_line_break(cp)) {
            x = left;
            y += line_step();
            in_word = false;
            continue;
        }
        if (utf8font_is_ignorable(cp)) continue;
        const int adv = glyph_advance(cp);
        if (cp == ' ' && x + adv > right) {
            x = right;
            in_word = false;
            continue;
        }
        if (x + adv > right && x > left &&
            !is_line_start_forbidden(cp)) {
            x = left;
            y += line_step();
        }
        utf8font_draw_glyph_buf(cp, x, y, screen, screen_w, screen_h);
        x += adv;
        if (is_spaced_word_core(cp)) in_word = true;
        else if (!(in_word && is_word_joiner(cp))) in_word = false;
    }
}

// Measure only the rest of the reference's visual line. Note records do not
// occupy body width: their text is still consumed in source order on later pages.
// Preserve the caller's buffered stream position and active font.
static uint32_t note_line_end(FILE* file, uint32_t start, int x, int y,
                              const ParagraphLayout& paragraph, int bottom,
                              int* body_step) {
    const long saved = ftell(file);
    const auto saved_font = utf8font_current_font();
    const auto* saved_style = g_active_style;
    uint32_t offset = start;
    bool in_word = false;
    static char ahead[4096];
    fseek(file, start, SEEK_SET);
    size_t n = fread(ahead, 1, sizeof(ahead), file), i = 0;
    while (i < n) {
        const uint8_t byte = (uint8_t)ahead[i];
        if (byte == 0x1d) {
            if (n - i < 3) {
                fseek(file, offset, SEEK_SET);
                n = fread(ahead, 1, sizeof(ahead), file); i = 0;
                if (n < 3) break;
            }
            const size_t size = 3 + (uint8_t)ahead[i + 1] +
                ((size_t)(uint8_t)ahead[i + 2] << 8);
            offset += size;
            if (size <= n - i) i += size;
            else {
                fseek(file, offset, SEEK_SET);
                n = fread(ahead, 1, sizeof(ahead), file); i = 0;
            }
            in_word = false;
        } else {
            if (byte == LAYOUT_RECORD || byte == IMAGE_RECORD ||
                byte == CAPTION_RECORD || byte == '\f') break;
            const uint8_t len = utf8_char_length(byte);
            if (!len) { ++i; ++offset; continue; }
            if (n - i < len) {
                fseek(file, offset, SEEK_SET);
                n = fread(ahead, 1, sizeof(ahead), file); i = 0;
                if (n < len) break;
            }
            const uint32_t cp = decode_utf8_to_codepoint(ahead + i, len);
            if (utf8font_is_line_break(cp)) break;
            select_font_for_offset(offset);
            if (!utf8font_is_ignorable(cp)) {
                if (y + line_step() > bottom) break;
                WordMeasure word = {0, true};
                bool word_start = measure_layout_unit(ahead + i, n - i,
                                                      feof(file), in_word, &word);
                if (word_start && !word.complete && i) {
                    fseek(file, offset, SEEK_SET);
                    n = fread(ahead, 1, sizeof(ahead), file); i = 0;
                    word_start = measure_layout_unit(ahead, n, feof(file), in_word, &word);
                }
                const int left = g_x + paragraph.left_indent;
                if (word_start && word.width <= g_x + g_max_w - left &&
                    x > left && x + word.width > g_x + g_max_w) break;
                const int advance = glyph_advance(cp);
                if (cp == ' ' && x + advance > g_x + g_max_w) {
                    x = g_x + g_max_w;
                } else {
                    if (x + advance > g_x + g_max_w && x > g_x &&
                        !is_line_start_forbidden(cp)) break;
                    x += advance;
                    *body_step = max(*body_step, line_step());
                }
                if (is_spaced_word_core(cp)) in_word = true;
                else if (!(in_word && is_word_joiner(cp))) in_word = false;
            }
            i += len; offset += len;
        }
        if (i == n && n == sizeof(ahead)) {
            n = fread(ahead, 1, sizeof(ahead), file); i = 0;
        }
    }
    fseek(file, saved, SEEK_SET);
    utf8font_select_font(saved_font);
    g_active_style = saved_style;
    return offset;
}

static bool build_page_index() {
    FILE* f = fopen(g_txt_path, "rb");
    if (!f) return false;

    g_active_style = nullptr;
    utf8font_select_font(UTF8FONT_BODY);
    int cap = 256, cnt = 0;
    uint32_t* offs = (uint32_t*)ps_malloc(cap * sizeof(uint32_t));
    uint16_t* note_offs = (uint16_t*)ps_malloc(cap * sizeof(uint16_t));
    uint32_t* forward_ends = (uint32_t*)ps_malloc(cap * sizeof(uint32_t));
    uint32_t forward_end = 0;
    if (!offs || !note_offs || !forward_ends) {
        free(offs);
        free(note_offs);
        free(forward_ends);
        fclose(f);
        return false;
    }

    forward_ends[cnt] = 0;
    offs[cnt] = PAGE_FLAG_INDENT;  // 第 0 页，首行缩进
    note_offs[cnt++] = 0;
    uint32_t fpos = 0;
    int cur_x = g_x + READER_INDENT;
    int cur_y = g_y;
    int step = line_step();
    int occupied_y = -1, occupied_step = 0;
    int bottom = g_disp->height() - READER_MARGIN_BOTTOM;
    int content_bottom = bottom;
    bool page_has_content = false;
    ParagraphLayout paragraph = {READER_INDENT, 0};
    uint32_t note_records = 0;
    uint32_t note_continuation_pages = 0;
    bool indent_next = false;
    bool in_word = false;
    static char buf[4096];  // static 避免栈溢出
    size_t remain = 0;

    while (true) {
        loading_ui_poll();
        const size_t read_capacity = sizeof(buf) - remain;
        const size_t carried = remain;
        size_t n = fread(buf + remain, 1, read_capacity, f);
        if (n == 0 && carried == 0) break;
        const bool source_eof = n < read_capacity && feof(f);
        n += carried;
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
            if ((uint8_t)buf[i] == IMAGE_RECORD) {
                if (n - i < IMAGE_RECORD_HEADER_SIZE) {
                    memmove(buf, buf + i, n - i);
                    remain = n - i;
                    break;
                }
                const size_t path_size = (uint8_t)buf[i + 7] |
                    ((size_t)(uint8_t)buf[i + 8] << 8);
                const size_t record_size = IMAGE_RECORD_HEADER_SIZE +
                    path_size;
                if (n - i < record_size) {
                    memmove(buf, buf + i, n - i);
                    remain = n - i;
                    break;
                }
                InlineImageRecord image = {};
                if (!parse_image_record(buf + i, n - i, &image)) {
                    ++i;
                    ++fpos;
                    continue;
                }
                select_font_for_offset(fpos);
                step = line_step();
                int image_w = 0, image_h = 0;
                image_record_size(image, &image_w, &image_h);
                const int line_left = g_x + paragraph.left_indent;
                if (image.flags & IMAGE_FLAG_INLINE) {
                    if (indent_next) {
                        cur_x = line_left + paragraph.first_indent;
                        indent_next = false;
                    }
                    if (cur_x + image_w > g_x + g_max_w &&
                        cur_x > line_left) {
                        cur_x = line_left;
                        cur_y += step;
                        if (cur_y + step > content_bottom) {
                            if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end, fpos, 0)) {
                                free(offs);
                                free(note_offs);
                                free(forward_ends);
                                fclose(f);
                                return false;
                            }
                            cur_y = g_y;
                            occupied_y = -1;
                            content_bottom = bottom;
                            page_has_content = false;
                            continue;
                        }
                    }
                    cur_x += image_w;
                    page_has_content = true;
                    in_word = false;
                    i += record_size;
                    fpos += record_size;
                    continue;
                }
                const int reserve = image_h;
                if (page_has_content && cur_y + reserve > content_bottom) {
                    if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                           fpos, 0)) {
                        free(offs);
                        free(note_offs);
                        free(forward_ends);
                        fclose(f);
                        return false;
                    }
                    cur_y = g_y;
                    occupied_y = -1;
                    content_bottom = bottom;
                    page_has_content = false;
                }
                cur_x = g_x + paragraph.left_indent;
                cur_y += image_h;
                page_has_content = true;
                indent_next = false;
                in_word = false;
                i += record_size;
                fpos += record_size;
                continue;
            }
            if ((uint8_t)buf[i] == CAPTION_RECORD) {
                if (n - i < CAPTION_RECORD_HEADER_SIZE) {
                    memmove(buf, buf + i, n - i);
                    remain = n - i;
                    break;
                }
                const size_t caption_size = (uint8_t)buf[i + 3] |
                    ((size_t)(uint8_t)buf[i + 4] << 8);
                const size_t record_size = CAPTION_RECORD_HEADER_SIZE +
                    caption_size;
                if (n - i < record_size) {
                    memmove(buf, buf + i, n - i);
                    remain = n - i;
                    break;
                }
                const uint32_t record_offset = fpos;
                size_t caption_pos = 0;
                select_note_font();
                step = line_step();
                while (caption_pos < caption_size) {
                    const int max_lines = note_max_lines_for_height(
                        content_bottom - cur_y - CAPTION_BOX_GAP);
                    NoteFragment fragment = note_fragment_for_lines(
                        buf + i + CAPTION_RECORD_HEADER_SIZE + caption_pos,
                        caption_size - caption_pos, max_lines);
                    if (fragment.bytes == 0) {
                        if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                               record_offset,
                                               (uint16_t)caption_pos)) {
                            free(offs);
                            free(note_offs);
                            free(forward_ends);
                            fclose(f);
                            return false;
                        }
                        cur_x = g_x + paragraph.left_indent;
                        cur_y = g_y;
                        occupied_y = -1;
                        content_bottom = bottom;
                        page_has_content = false;
                        indent_next = false;
                        continue;
                    }
                    cur_y += fragment.lines * step + NOTE_PADDING_TOP +
                        NOTE_PADDING_BOTTOM + CAPTION_BOX_GAP;
                    page_has_content = true;
                    caption_pos += fragment.bytes;
                    if (caption_pos < caption_size) {
                        if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                               record_offset,
                                               (uint16_t)caption_pos)) {
                            free(offs);
                            free(note_offs);
                            free(forward_ends);
                            fclose(f);
                            return false;
                        }
                        cur_x = g_x + paragraph.left_indent;
                        cur_y = g_y;
                        occupied_y = -1;
                        content_bottom = bottom;
                        page_has_content = false;
                        indent_next = false;
                    }
                }
                i += record_size;
                fpos += record_size;
                in_word = false;
                continue;
            }
            if ((uint8_t)buf[i] == 0x1d) {
                select_note_font();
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
                int body_step = max(READER_BODY_FONT_PX * 3 / 2,
                                    occupied_y == cur_y ? occupied_step : 0);
                const uint32_t line_end = record_offset >= forward_end
                    ? note_line_end(f, record_offset + record_size, cur_x, cur_y,
                                    paragraph, content_bottom, &body_step)
                    : forward_end;
                if (line_end > record_offset + record_size) page_has_content = true;
                size_t note_pos = 0;
                while (note_pos < note_size) {
                    const int available_height = page_has_content
                        ? content_bottom - (cur_y + (note_pos == 0 ? body_step : step)) - NOTE_BOX_GAP
                        : content_bottom - cur_y - NOTE_BOX_GAP;
                    const int max_lines = note_max_lines_for_height(
                        available_height);
                    NoteFragment fragment = note_fragment_for_lines(
                        buf + i + 3 + note_pos, note_size - note_pos,
                        max_lines);

                    // Keep every complete line that still fits below the
                    // reference, even when a long note must continue on the
                    // next page. Defer only when no full note line fits.
                    if (page_has_content && max_lines == 0) {
                        if (note_pos == 0) forward_end = max(forward_end, line_end);
                        if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                               record_offset,
                                               (uint16_t)note_pos)) {
                            free(offs);
                            free(note_offs);
                            free(forward_ends);
                            fclose(f);
                            return false;
                        }
                        ++note_continuation_pages;
                        cur_x = g_x + paragraph.left_indent;
                        cur_y = g_y;
                        occupied_y = -1;
                        content_bottom = bottom;
                        page_has_content = false;
                        indent_next = false;
                        continue;
                    }
                    if (fragment.bytes == 0) {
                        free(offs);
                        free(note_offs);
                        free(forward_ends);
                        fclose(f);
                        return false;
                    }

                    const int note_height = fragment.lines * step +
                        NOTE_PADDING_TOP + NOTE_PADDING_BOTTOM;
                    const int note_reserve = note_height + NOTE_BOX_GAP;
                    if (page_has_content)
                        content_bottom -= note_reserve;
                    else {
                        cur_y += note_reserve;
                        page_has_content = true;
                    }
                    note_pos += fragment.bytes;
                    if (note_pos < note_size) {
                        forward_end = max(forward_end, line_end);
                        if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                               record_offset,
                                               (uint16_t)note_pos)) {
                            free(offs);
                            free(note_offs);
                            free(forward_ends);
                            fclose(f);
                            return false;
                        }
                        ++note_continuation_pages;
                        cur_x = g_x + paragraph.left_indent;
                        cur_y = g_y;
                        occupied_y = -1;
                        content_bottom = bottom;
                        page_has_content = false;
                        indent_next = false;
                    }
                }
                i += record_size;
                fpos += record_size;
                in_word = false;
                continue;
            }
            uint8_t len = utf8_char_length((uint8_t)buf[i]);
            if (len == 0) { i++; fpos++; continue; }
            if (i + len > n) {
                memmove(buf, buf + i, n - i);
                remain = n - i;
                break;
            }

            if (fpos < forward_end) {
                i += len;
                fpos += len;
                in_word = false;
                continue;
            }
            uint32_t cp = decode_utf8_to_codepoint(&buf[i], len);
            select_font_for_offset(fpos);
            step = line_step();
            WordMeasure word = {0, true};
            const bool word_start = measure_layout_unit(
                buf + i, n - i, source_eof, in_word, &word);
            if (word_start) {
                if (!word.complete && n - i < sizeof(buf)) {
                    memmove(buf, buf + i, n - i);
                    remain = n - i;
                    break;
                }
            }
            i += len;
            // fpos 暂不推进，保持指向当前字开头

            if (cp == '\f') {
                fpos += len;
                const uint32_t next = fpos | PAGE_FLAG_INDENT;
                if ((offs[cnt - 1] & ~PAGE_FLAG_INDENT) != fpos &&
                    !append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                       next, 0)) {
                    free(offs);
                    free(note_offs);
                    free(forward_ends);
                    fclose(f);
                    return false;
                }
                cur_x = g_x + paragraph.left_indent +
                        paragraph.first_indent;
                cur_y = g_y;
                occupied_y = -1;
                content_bottom = bottom;
                page_has_content = false;
                indent_next = false;
                in_word = false;
                continue;
            }

            if (utf8font_is_line_break(cp)) {
                indent_next = true;
                cur_x = g_x + paragraph.left_indent;
                cur_y += max(paragraph_step(),
                             (occupied_y == cur_y ? occupied_step : 0) * 5 / 3);
                occupied_y = -1;
                fpos += len;  // \n 之后才推进，页断点指向下一字
                in_word = false;
                if (cur_y + step > content_bottom) {
                    new_page_indent:
                    if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                           fpos | PAGE_FLAG_INDENT, 0)) {
                        free(offs);
                        free(note_offs);
                        free(forward_ends);
                        fclose(f);
                        return false;
                    }
                    cur_y = g_y;
                    occupied_y = -1;
                    content_bottom = bottom;
                    page_has_content = false;
                    indent_next = true;
                }
                continue;
            }
            if (utf8font_is_ignorable(cp)) { fpos += len; continue; }

            const bool heading_font = g_active_style &&
                ((g_active_style->flags & READER_SIZE_HEADING) ||
                    g_active_style->font_id == UTF8FONT_HEADING);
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

            const int line_left = g_x + paragraph.left_indent;
            if (word_start && word.width <= g_x + g_max_w - line_left &&
                cur_x > line_left && cur_x + word.width > g_x + g_max_w) {
                cur_x = line_left;
                cur_y += occupied_y == cur_y ? occupied_step : step;
                occupied_y = -1;
                if (cur_y + step > content_bottom) {
                    if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                           fpos, 0)) {
                        free(offs);
                        free(note_offs);
                        free(forward_ends);
                        fclose(f);
                        return false;
                    }
                    cur_y = g_y;
                    occupied_y = -1;
                    content_bottom = bottom;
                    page_has_content = false;
                    indent_next = false;
                }
            }

            const int adv = glyph_advance(cp);

            // A collapsible space at the right edge belongs to the completed
            // line; never carry a visible blank to the start of the next one.
            if (cp == ' ' && cur_x + adv > g_x + g_max_w) {
                cur_x = g_x + g_max_w;
                fpos += len;
                in_word = false;
                continue;
            }

            if (cur_x + adv > g_x + g_max_w && cur_x > g_x) {
                if (!is_line_start_forbidden(cp)) {
                    cur_x = g_x + paragraph.left_indent;
                    cur_y += occupied_y == cur_y ? occupied_step : step;
                    occupied_y = -1;
                    if (cur_y + step > content_bottom) {
                        // fpos 指向当前字开头，正是下页第一字（换行断页，不缩进）
                        if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                               forward_end,
                                               fpos, 0)) {
                            free(offs);
                            free(note_offs);
                            free(forward_ends);
                            fclose(f);
                            return false;
                        }
                        cur_y = g_y;
                        occupied_y = -1;
                        content_bottom = bottom;
                        page_has_content = false;
                        indent_next = false;
                    }
                }
            }
            if (page_has_content && cur_y + step > content_bottom) {
                if (!append_page_entry(&offs, &note_offs, &forward_ends, &cnt, &cap,
                                       forward_end, fpos, 0)) {
                    free(offs);
                    free(note_offs);
                    free(forward_ends);
                    fclose(f);
                    return false;
                }
                cur_x = g_x + paragraph.left_indent;
                cur_y = g_y;
                occupied_y = -1;
                content_bottom = bottom;
                in_word = false;
            }
            occupied_step = occupied_y == cur_y ? max(occupied_step, step) : step;
            occupied_y = cur_y;
            page_has_content = true;
            cur_x += adv;
            fpos += len;  // 字处理完，推进文件位置
            if (is_spaced_word_core(cp)) in_word = true;
            else if (!(in_word && is_word_joiner(cp))) in_word = false;
        }
    }
    fclose(f);
    g_active_style = nullptr;
    utf8font_select_font(UTF8FONT_BODY);

    g_page_offsets = offs;
    g_page_note_offsets = note_offs;
    g_page_forward_ends = forward_ends;
    g_total_pages = cnt;
    if (note_records > 0) {
        Serial.printf("reader: notes indexed=%u continuation-pages=%u\n",
                      (unsigned)note_records,
                      (unsigned)note_continuation_pages);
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
    g_active_style = nullptr;
    utf8font_select_font(UTF8FONT_BODY);
}

bool reader_txt_has_vector_styles() {
    for (int i = 0; i < g_style_span_count; ++i)
        if (g_style_spans[i].vector_px) return true;
    return false;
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
            free(g_page_note_offsets);
            free(g_page_forward_ends);
            g_page_forward_ends = nullptr;
            g_page_offsets = nullptr;
            g_page_note_offsets = nullptr;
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
        free(g_page_note_offsets);
        free(g_page_forward_ends);
        g_page_forward_ends = nullptr;
        g_page_offsets = nullptr;
        g_page_note_offsets = nullptr;
        return false;
    }

    if (g_cur_page >= g_total_pages) g_cur_page = 0;
    Serial.printf("reader: timing open-total=%lums source=rebuild\n",
                  (unsigned long)(millis() - open_start));
    return true;
}

void reader_txt_close() {
    vectorfont_close();
    reader_document_invalidate_current_frame();
    reader_txt_invalidate_pre_render();
    if (g_txt_file) { fclose(g_txt_file); g_txt_file = nullptr; }
    if (g_page_offsets) { free(g_page_offsets); g_page_offsets = nullptr; }
    if (g_page_note_offsets) {
        free(g_page_note_offsets);
        free(g_page_forward_ends);
        g_page_forward_ends = nullptr;
        g_page_note_offsets = nullptr;
    }
    g_total_pages = 0;
    g_cur_page = 0;
    g_txt_path[0] = 0;
    g_idx_path[0] = 0;
    g_footer_alternate_phase = false;
    g_footer_chapter_once[0] = 0;
    g_skip_pre_render_once = false;
    reset_bookmarks();
}

bool reader_txt_rebuild_index() {
    if (!g_txt_path[0] || !g_idx_path[0] || !g_page_offsets ||
        g_total_pages == 0) return false;

    const uint32_t offset = reader_txt_current_offset();
    const uint16_t note_offset = reader_txt_current_note_offset();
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
    const bool restored = reader_txt_restore_position(offset, note_offset);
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
static void format_footer_time(char* out, size_t size, bool alternate_phase);

static void format_footer_center(char* out, size_t out_size, bool alternate_phase) {
    const int total = max(1, reader_document_total_pages());
    const int current = min(total - 1, max(0, reader_document_current_page()));
    const ReaderFooterCenterMode mode = app_settings_footer_center_mode();
    const bool chapter = mode == READER_FOOTER_CENTER_CHAPTER_PAGES ||
        (mode == READER_FOOTER_CENTER_ALTERNATE && !alternate_phase);

    // Chapter ranges use the navigation table when available. TXT and EPUBs
    // without a TOC gracefully fall back to the whole document.
    int start = 0, end = total;
    if (chapter) {
        const int toc_count = reader_document_toc_count();
        for (int i = 0; i < toc_count; ++i) {
            const int page = reader_document_toc_page(i);
            if (page <= current && page >= start) start = page;
            if (page > current && page < end) end = page;
        }
    }
    const int length = end - start;
    const int position = current - start;
    const char scope = chapter ? 'C' : 'B';
    if (app_settings_value(ReaderSetting::FooterCenterFormat)) {
        const int percent = reader_page_progress_percent(position, length);
        snprintf(out, out_size, "%d%% %c", percent, scope);
    } else {
        snprintf(out, out_size, "%d / %d %c", position + 1, length, scope);
    }
}

void reader_txt_set_external_page_callbacks(ReaderTxtExternalPageFn is_external,
                                            ReaderTxtExternalRenderFn render) {
    g_external_page = is_external;
    g_external_render = render;
    g_pre_rendered_page = -1;
}

void reader_txt_set_inline_image_callbacks(ReaderTxtInlineImageRenderFn render,
                                           ReaderTxtInlineImageSizeFn size) {
    g_inline_image_render = render;
    g_inline_image_size = size;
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
    g_pre_render_cancelled = false;
    g_pre_power_service_ms = 0;
    t2_btn_capture_begin();
    unsigned long t0 = millis();

    // Give a pending display power-down its first service opportunity before
    // touching the next-page framebuffer.
    if (g_disp) {
        g_disp->servicePower();
        g_pre_power_service_ms = millis();
    }

    int save = g_cur_page;
    g_cur_page = next;
    g_disp->setMode(BB_MODE_4BPP);
    g_disp->fillScreen(0x0F);
    render_page_content(next);
    g_cur_page = save;

    // Cover very short/empty pages whose renderer may not have reached the
    // periodic hook often enough to finish the asynchronous shutdown.
    if (g_disp) g_disp->servicePower();

    g_in_pre_render = false;
    // Coalesce a quick sequence (for example DOWN, DOWN) after the first
    // interrupt aborts pre-rendering, so the next main render can jump
    // directly to the final requested page.
    if (g_pre_render_cancelled && t2_btn_capture_pending()) {
        const uint32_t burst_start = millis();
        while ((uint32_t)(millis() - burst_start) < 280) {
            t2_btn_capture_poll();
            delay(5);
        }
    }
    t2_btn_capture_end();

    // An IRQ alone does not make a completed frame invalid. In particular,
    // footer/power-down work runs after the renderer's last abort check.
    if (g_pre_render_cancelled) {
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
    Serial.printf("reader: page %d cache=%s\n", new_page,
                  pre_render_hit ? "hit" : "miss");
    g_pre_rendered_page = -1; // this work frame is being consumed or overwritten
    const bool external = is_external_page(new_page);
    int clear_mode = CLEAR_FAST;
    if (pre_render_hit) {
        // Keep the pre-rendered footer unchanged. Avoiding an RTC read and a
        // footer redraw here keeps the cache-hit page turn as short as possible.
    } else if (external) {
        g_disp->fillScreen(0x0f);
        render_page_content(new_page);
    } else {
        // Split the existing fast black/white cycle around rendering. Do not
        // run clearWhite() here and then repeat the entire clearing cycle.
        const int rc = g_disp->prepareFastUpdate();
        if (rc == BBEP_SUCCESS) clear_mode = CLEAR_EX_FAST;
        else Serial.printf("reader: prepareFastUpdate failed rc=%d\n", rc);
        g_disp->fillScreen(0x0f);
        render_page_content(new_page);
    }

    loading_ui_take_shown();
    // An uncached body page was already pushed black. Only the white half
    // remains; pre-render hits and external pages retain the complete cycle.
    if (app_refresh_reading_page(*g_disp, clear_mode) == BBEP_SUCCESS)
        reader_document_capture_current_frame();
    g_disp->backupPlane();
    loading_ui_end();
    if (pre_render_hit) g_footer_alternate_phase = !g_footer_alternate_phase;
    t2_btn_capture_end();

    const bool skip_pre_render = g_skip_pre_render_once;
    g_skip_pre_render_once = false;
    if (!skip_pre_render && !app_is_shift() &&
        !t2_btn_capture_pending())
        pre_render_next_page();
    else
        Serial.printf("pre: skipped after page %d once=%d shift=%d pending=%d\n",
                      new_page, skip_pre_render ? 1 : 0,
                      app_is_shift() ? 1 : 0, t2_btn_capture_pending() ? 1 : 0);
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
    int page = hi < 0 ? 0 : hi;
    // Continuation pages intentionally share the note record's file offset.
    // A plain link to that offset should open the first fragment, not the last.
    if ((g_page_offsets[page] & ~PAGE_FLAG_INDENT) == offset) {
        while (page > 0 &&
               (g_page_offsets[page - 1] & ~PAGE_FLAG_INDENT) == offset)
            --page;
    } else if (g_page_forward_ends) {
        // A link into the forwarded reference line belongs to its body page.
        // Exact note offsets above remain available for progress restoration.
        while (page > 0 && offset < g_page_forward_ends[page]) --page;
    }
    return page;
}

int reader_txt_page_for_position(uint32_t offset, uint16_t note_offset) {
    const int first = reader_txt_page_for_offset(offset);
    if (first < 0 || !g_page_note_offsets) return first;
    for (int page = first; page < (int)g_total_pages; ++page) {
        if ((g_page_offsets[page] & ~PAGE_FLAG_INDENT) != offset) break;
        if (g_page_note_offsets[page] == note_offset) return page;
    }
    return first;
}

uint32_t reader_txt_current_offset() {
    return reader_txt_page_offset(g_cur_page);
}

uint16_t reader_txt_current_note_offset() {
    if (!g_page_note_offsets || g_cur_page < 0 ||
        g_cur_page >= (int)g_total_pages) return 0;
    return g_page_note_offsets[g_cur_page];
}

bool reader_txt_restore_position(uint32_t offset, uint16_t note_offset) {
    const int page = reader_txt_page_for_position(offset, note_offset);
    if (page < 0) return false;
    g_cur_page = page;
    g_pre_rendered_page = -1;
    return true;
}

bool reader_txt_restore_offset(uint32_t offset) {
    return reader_txt_restore_position(offset, 0);
}

bool reader_txt_jump_position(uint32_t offset, uint16_t note_offset) {
    const int page = reader_txt_page_for_position(offset, note_offset);
    return page >= 0 && reader_txt_jump_page(page);
}

bool reader_txt_jump_offset(uint32_t offset) {
    return reader_txt_jump_position(offset, 0);
}

void reader_txt_pre_render() {
    // SHIFT and screenshots leave a valid future frame intact. Only restart
    // after navigation/menu rendering has actually consumed that frame.
    if (g_pre_rendered_page == g_cur_page + 1) return;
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
    g_pre_rendered_page = -1;
    loading_ui_begin();
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_4BPP);
    const bool restored = reader_document_restore_current_frame();
    if (!restored) {
        g_disp->fillScreen(0x0f);
        render_page_content(g_cur_page);
    }
    loading_ui_take_shown();
    if (app_refresh_reading_page(*g_disp, CLEAR_FAST) == BBEP_SUCCESS && !restored)
        reader_document_capture_current_frame();
    g_disp->backupPlane();
    loading_ui_end();
    t2_btn_capture_end();
    // 恢复后重新预渲染下一页
    if (!app_is_shift() && !t2_btn_capture_pending()) pre_render_next_page();
}

// ═══════════════════════════════════
//  页渲染
// ═══════════════════════════════════

void reader_txt_render_screenshot() {
    const bool previous = g_screenshot_render;
    g_screenshot_render = true;
    reader_txt_render();
    g_screenshot_render = previous;
}

static void draw_large_reader_glyph(uint32_t cp, int x, int y, int baseline,
                                    int advance, int size, uint8_t background) {
    if (cp <= 0x20 || cp == 0xa0 || cp == 0x3000) return;
    if (vectorfont_draw_glyph(*g_disp, cp, size, x, y + baseline, background)) return;
    if (vectorfont_last_error() == VECTORFONT_OUT_OF_MEMORY) {
        utf8font_trim_glyph_cache();
        if (vectorfont_draw_glyph(*g_disp, cp, size, x, y + baseline, background)) return;
        if (vectorfont_last_error() == VECTORFONT_OUT_OF_MEMORY &&
            reader_document_release_current_frame() &&
            vectorfont_draw_glyph(*g_disp, cp, size, x, y + baseline, background)) return;
    }
    const int inset = max(1, size / 16);
    const int width = advance - 2 * inset, height = size - 2 * inset;
    if (width <= 1 || height <= 1) return;
    const int left = x + inset, top = y + inset;
    g_disp->drawRect(left, top, width, height, BBEP_BLACK);
    g_disp->drawLine(left, top, left + width - 1, top + height - 1, BBEP_BLACK);
    g_disp->drawLine(left + width - 1, top, left, top + height - 1, BBEP_BLACK);
}

void reader_txt_render() {
    if (!g_disp || !g_txt_file || !g_page_offsets) return;
    if (g_cur_page >= (int)g_total_pages) return;

    g_active_style = nullptr;
    utf8font_select_font(UTF8FONT_BODY);
    g_disp->setMode(BB_MODE_4BPP);
    uint8_t* buf = g_disp->currentBuffer();
    int scr_w = g_disp->width();
    int scr_h = g_disp->height();
    int step  = line_step();
    int occupied_y = -1, occupied_step = 0;
    int bottom = scr_h - READER_MARGIN_BOTTOM;
    int content_bottom = bottom;
    bool page_has_content = false;

    uint32_t raw = g_page_offsets[g_cur_page];
    bool page_indent = (raw & PAGE_FLAG_INDENT) != 0;
    uint32_t off = raw & ~PAGE_FLAG_INDENT;
    const uint16_t page_note_offset = g_page_note_offsets
        ? g_page_note_offsets[g_cur_page] : 0;
    const uint32_t forward_end = g_page_forward_ends
        ? g_page_forward_ends[g_cur_page] : 0;
    uint32_t finish_line_end = 0;
    ParagraphLayout paragraph = layout_before_offset(off);
    fseek(g_txt_file, off, SEEK_SET);

    int cur_x = g_x + paragraph.left_indent +
                (page_indent ? paragraph.first_indent : 0);
    int cur_y = g_y;
    bool indent_next = false;
    bool in_word = false;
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
        const size_t read_capacity = sizeof(rbuf) - remain;
        const size_t carried = remain;
        size_t n = fread(rbuf + remain, 1, read_capacity, g_txt_file);
        if (n == 0 && carried == 0) break;
        const bool source_eof = n < read_capacity && feof(g_txt_file);
        n += carried;
        remain = 0;

        size_t i = 0;
        while (i < n && !page_full && cur_y + step <= content_bottom) {
            const uint32_t source_offset = (uint32_t)ftell(g_txt_file) -
                (uint32_t)n + (uint32_t)i;
            if (finish_line_end && source_offset >= finish_line_end) {
                page_full = true;
                break;
            }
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
            if ((uint8_t)rbuf[i] == IMAGE_RECORD) {
                if (n - i < IMAGE_RECORD_HEADER_SIZE) {
                    memmove(rbuf, rbuf + i, n - i);
                    remain = n - i;
                    break;
                }
                const size_t path_size = (uint8_t)rbuf[i + 7] |
                    ((size_t)(uint8_t)rbuf[i + 8] << 8);
                const size_t record_size = IMAGE_RECORD_HEADER_SIZE +
                    path_size;
                if (n - i < record_size) {
                    memmove(rbuf, rbuf + i, n - i);
                    remain = n - i;
                    break;
                }
                InlineImageRecord image = {};
                if (!parse_image_record(rbuf + i, n - i, &image)) {
                    ++i;
                    continue;
                }
                const uint32_t record_offset =
                    (uint32_t)ftell(g_txt_file) - (uint32_t)n + (uint32_t)i;
                select_font_for_offset(record_offset);
                step = line_step();
                int image_w = 0, image_h = 0;
                image_record_size(image, &image_w, &image_h);
                const int line_left = g_x + paragraph.left_indent;
                if (image.flags & IMAGE_FLAG_INLINE) {
                    if (indent_next) {
                        cur_x = line_left + paragraph.first_indent;
                        indent_next = false;
                    }
                    if (cur_x + image_w > g_x + g_max_w &&
                        cur_x > line_left) {
                        cur_x = line_left;
                        cur_y += step;
                        if (cur_y + step > content_bottom) {
                            page_full = true;
                            continue;
                        }
                    }
                    char resource[512] = {};
                    const size_t copy_size = min(
                        (size_t)sizeof(resource) - 1,
                        (size_t)image.path_size);
                    memcpy(resource, image.path, copy_size);
                    const int image_y = cur_y +
                        max(0, (current_font_height() - image_h) / 2);
                    const bool rendered = g_inline_image_render &&
                        g_inline_image_render(resource, cur_x, image_y,
                                              image_w, image_h);
                    if (!rendered)
                        g_disp->drawRect(cur_x, image_y, image_w, image_h,
                                         BBEP_BLACK);
                    cur_x += image_w;
                    page_has_content = true;
                    in_word = false;
                    i += record_size;
                    continue;
                }
                const int reserve = image_h;
                if (page_has_content && cur_y + reserve > content_bottom) {
                    page_full = true;
                    continue;
                }
                char resource[512] = {};
                const size_t copy_size = min((size_t)sizeof(resource) - 1,
                                             (size_t)image.path_size);
                memcpy(resource, image.path, copy_size);
                const int image_x = g_x + (g_max_w - image_w) / 2;
                const bool rendered = g_inline_image_render &&
                    g_inline_image_render(resource, image_x, cur_y,
                                          image_w, image_h);
                if (!rendered) {
                    g_disp->drawRect(image_x, cur_y, image_w, image_h,
                                     BBEP_BLACK);
                    g_disp->drawLine(image_x, cur_y,
                                     image_x + image_w - 1,
                                     cur_y + image_h - 1, BBEP_BLACK);
                    g_disp->drawLine(image_x + image_w - 1, cur_y,
                                     image_x, cur_y + image_h - 1,
                                     BBEP_BLACK);
                }
                cur_x = g_x + paragraph.left_indent;
                cur_y += image_h;
                page_has_content = true;
                indent_next = false;
                in_word = false;
                i += record_size;
                continue;
            }
            if ((uint8_t)rbuf[i] == CAPTION_RECORD) {
                if (n - i < CAPTION_RECORD_HEADER_SIZE) {
                    memmove(rbuf, rbuf + i, n - i);
                    remain = n - i;
                    break;
                }
                const size_t caption_size = (uint8_t)rbuf[i + 3] |
                    ((size_t)(uint8_t)rbuf[i + 4] << 8);
                const size_t record_size = CAPTION_RECORD_HEADER_SIZE +
                    caption_size;
                if (n - i < record_size) {
                    memmove(rbuf, rbuf + i, n - i);
                    remain = n - i;
                    break;
                }
                const uint32_t record_offset = (uint32_t)ftell(g_txt_file) -
                    (uint32_t)n + (uint32_t)i;
                const size_t caption_start = record_offset == off
                    ? min((size_t)page_note_offset, caption_size) : 0;
                select_note_font();
                step = line_step();
                const int max_lines = note_max_lines_for_height(
                    content_bottom - cur_y - CAPTION_BOX_GAP);
                NoteFragment fragment = note_fragment_for_lines(
                    rbuf + i + CAPTION_RECORD_HEADER_SIZE + caption_start,
                    caption_size - caption_start, max_lines);
                if (fragment.bytes == 0) {
                    page_full = true;
                    continue;
                }
                const int caption_height = fragment.lines * step +
                    NOTE_PADDING_TOP + NOTE_PADDING_BOTTOM;
                draw_note_frame(cur_y, caption_height);
                draw_note_text(
                    rbuf + i + CAPTION_RECORD_HEADER_SIZE + caption_start,
                    fragment.bytes, cur_y + NOTE_PADDING_TOP,
                    buf, scr_w, scr_h);
                cur_y += caption_height + CAPTION_BOX_GAP;
                cur_x = g_x + paragraph.left_indent;
                page_has_content = true;
                indent_next = false;
                in_word = false;
                if (caption_start + fragment.bytes < caption_size) {
                    page_full = true;
                    continue;
                }
                i += record_size;
                in_word = false;
                continue;
            }
            if ((uint8_t)rbuf[i] == 0x1d) {
                select_note_font();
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
                const uint32_t record_offset = (uint32_t)ftell(g_txt_file) -
                    (uint32_t)n + (uint32_t)i;
                if (finish_line_end) {
                    i += record_size;
                    in_word = false;
                    continue;
                }
                int body_step = max(READER_BODY_FONT_PX * 3 / 2,
                                    occupied_y == cur_y ? occupied_step : 0);
                if (record_offset >= forward_end) {
                    const uint32_t end = note_line_end(
                        g_txt_file, record_offset + record_size, cur_x, cur_y,
                        paragraph, content_bottom, &body_step);
                    if (end > record_offset + record_size) page_has_content = true;
                }
                auto finish_reference_line = [&]() {
                    const uint32_t end = g_page_forward_ends &&
                        g_cur_page + 1 < (int)g_total_pages
                        ? g_page_forward_ends[g_cur_page + 1] : 0;
                    if (end > record_offset + record_size && end > forward_end) {
                        finish_line_end = end;
                        i += record_size;
                        in_word = false;
                    } else {
                        page_full = true;
                    }
                };
                const size_t note_start = record_offset == off
                    ? min((size_t)page_note_offset, note_size) : 0;
                const int available_height = page_has_content
                    ? content_bottom - (cur_y + body_step) - NOTE_BOX_GAP
                    : content_bottom - cur_y - NOTE_BOX_GAP;
                const int max_lines = note_max_lines_for_height(
                    available_height);
                NoteFragment fragment = note_fragment_for_lines(
                    rbuf + i + 3 + note_start, note_size - note_start,
                    max_lines);
                if (page_has_content && max_lines == 0) {
                    finish_reference_line();
                    continue;
                }
                if (fragment.bytes == 0) {
                    page_full = true;
                    continue;
                }
                const int note_height = fragment.lines * step +
                    NOTE_PADDING_TOP + NOTE_PADDING_BOTTOM;
                const int note_reserve = note_height + NOTE_BOX_GAP;
                if (!page_has_content) {
                    draw_note_frame(cur_y, note_height);
                    draw_note_text(rbuf + i + 3 + note_start,
                                   fragment.bytes,
                                   cur_y + NOTE_PADDING_TOP,
                                   buf, scr_w, scr_h);
                    if (!g_in_pre_render)
                        Serial.printf("reader: note page=%d placement=page-top bytes=%u/%u\n",
                                      g_cur_page + 1,
                                      (unsigned)fragment.bytes,
                                      (unsigned)(note_size - note_start));
                    cur_y += note_height + NOTE_BOX_GAP;
                    page_has_content = true;
                } else {
                    content_bottom -= note_reserve;
                    char* copy = bottom_note_count < MAX_BOTTOM_NOTES
                        ? static_cast<char*>(ps_malloc(fragment.bytes + 1))
                        : nullptr;
                    if (copy) {
                        memcpy(copy, rbuf + i + 3 + note_start,
                               fragment.bytes);
                        copy[fragment.bytes] = 0;
                        bottom_notes[bottom_note_count++] = {
                            copy, fragment.bytes, note_height};
                    } else {
                        Serial.printf(
                            "reader: note queue full/allocation failed page=%d\n",
                            g_cur_page + 1);
                    }
                    if (!g_in_pre_render)
                        Serial.printf("reader: note page=%d placement=page-bottom bytes=%u/%u\n",
                                      g_cur_page + 1,
                                      (unsigned)fragment.bytes,
                                      (unsigned)(note_size - note_start));
                }
                if (note_start + fragment.bytes < note_size) {
                    finish_reference_line();
                    continue;
                }
                i += record_size;
                in_word = false;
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
            if (character_offset < forward_end) {
                i += len;
                in_word = false;
                continue;
            }
            uint32_t cp = decode_utf8_to_codepoint(&rbuf[i], len);
            select_font_for_offset(character_offset);
            step = line_step();
            WordMeasure word = {0, true};
            const bool word_start = measure_layout_unit(
                rbuf + i, n - i, source_eof, in_word, &word);
            if (word_start) {
                if (!word.complete && n - i < sizeof(rbuf)) {
                    memmove(rbuf, rbuf + i, n - i);
                    remain = n - i;
                    break;
                }
            }
            i += len;

            if (cp == '\f') {
                page_full = true;
                in_word = false;
                continue;
            }

            if (utf8font_is_line_break(cp)) {
                indent_next = true;
                cur_x = g_x + paragraph.left_indent;
                cur_y += max(paragraph_step(),
                             (occupied_y == cur_y ? occupied_step : 0) * 5 / 3);
                occupied_y = -1;
                in_word = false;
                if (cur_y + step > content_bottom) page_full = true;
                continue;
            }
            if (utf8font_is_ignorable(cp)) continue;

            const bool heading_font = g_active_style &&
                ((g_active_style->flags & READER_SIZE_HEADING) ||
                    g_active_style->font_id == UTF8FONT_HEADING);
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

            const int line_left = g_x + paragraph.left_indent;
            if (word_start && word.width <= g_x + g_max_w - line_left &&
                cur_x > line_left && cur_x + word.width > g_x + g_max_w) {
                cur_x = line_left;
                cur_y += occupied_y == cur_y ? occupied_step : step;
                occupied_y = -1;
                if (cur_y + step > content_bottom) {
                    page_full = true;
                    continue;
                }
            }

            const int adv = glyph_advance(cp);

            if (cp == ' ' && cur_x + adv > g_x + g_max_w) {
                cur_x = g_x + g_max_w;
                in_word = false;
                continue;
            }

            if (cur_x + adv > g_x + g_max_w && cur_x > g_x) {
                if (!is_line_start_forbidden(cp)) {
                    cur_x = g_x + paragraph.left_indent;
                    cur_y += occupied_y == cur_y ? occupied_step : step;
                    occupied_y = -1;
                    if (cur_y + step > content_bottom) { page_full = true; continue; }
                    // 继续画这个字
                }
            }

            if (page_has_content && cur_y + step > content_bottom) {
                page_full = true;
                continue;
            }
            occupied_step = occupied_y == cur_y ? max(occupied_step, step) : step;
            occupied_y = cur_y;

            if (character_offset >= decoration_next_boundary) {
                decoration_flags = decorations_for_offset(
                    character_offset, &decoration_next_boundary);
            }
            const int font_height = current_font_height();
            const uint8_t glyph_style =
                ((decoration_flags & READER_DECORATION_BOLD) ? UTF8FONT_STYLE_BOLD : 0) |
                ((decoration_flags & READER_DECORATION_ITALIC) ? UTF8FONT_STYLE_ITALIC : 0);
            const uint8_t size_flags = g_active_style ? g_active_style->flags : 0;
            const int baseline = (font_height * 85 + 99) / 100;
            int glyph_y = cur_y;
            if (font_height < READER_BODY_FONT_PX)
                glyph_y += (READER_BODY_FONT_PX * 85 + 99) / 100 - baseline;
            if (size_flags & READER_SIZE_SUPER) glyph_y = max(cur_y, glyph_y - 9);
            if (size_flags & READER_SIZE_SUB) glyph_y += 9;
            const bool highlight = decoration_flags & READER_DECORATION_HIGHLIGHT;
            if (highlight) {
                const int background_w = min((int)adv, scr_w - cur_x);
                const int background_h = min(font_height, scr_h - cur_y);
                if (background_w > 0 && background_h > 0)
                    g_disp->fillRect(cur_x, cur_y, background_w,
                                     background_h, 10);
            }
            if (g_active_style && g_active_style->vector_px) {
                draw_large_reader_glyph(cp, cur_x, glyph_y, baseline, adv,
                                        font_height, highlight ? 10 : 15);
            } else {
                utf8font_draw_glyph_styled_buf(cp, cur_x, glyph_y, buf, scr_w, scr_h,
                                              glyph_style, highlight);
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
            if (is_spaced_word_core(cp)) in_word = true;
            else if (!(in_word && is_word_joiner(cp))) in_word = false;
        }
    }

    // ── 底部居中页码 ──
    // content_bottom now points at the top of the complete reserved note
    // area. Drawing in source order keeps earlier references above later ones.
    int note_y = content_bottom;
    for (int n = 0; n < bottom_note_count; ++n) {
        const PendingBottomNote& note = bottom_notes[n];
        draw_note_frame(note_y, note.height);
        draw_note_text(note.text, note.size, note_y + NOTE_PADDING_TOP,
                       buf, scr_w, scr_h);
        note_y += note.height + NOTE_BOX_GAP;
    }
    free_bottom_notes();

    g_active_style = nullptr;
    utf8font_select_font(UTF8FONT_BODY);
    // If the retained frame is unavailable, reproduce the displayed phase.
    const bool alternate_phase = g_screenshot_render
        ? !g_footer_alternate_phase : g_footer_alternate_phase;
    char pn[32];
    format_footer_center(pn, sizeof(pn), alternate_phase);
    char footer_source[320];
    if (!g_in_pre_render && !g_screenshot_render && g_footer_chapter_once[0]) {
        snprintf(footer_source, sizeof(footer_source), "%s %s", pn,
                 g_footer_chapter_once);
    } else {
        strncpy(footer_source, pn, sizeof(footer_source) - 1);
        footer_source[sizeof(footer_source) - 1] = 0;
    }
    int mv = sysmode_read_battery_mv();
    char vs[16];
    sysmode_format_footer_battery(vs, sizeof(vs), mv);
    const int battery_right = 5 + utf8font_measure_footer_text(vs);
    const int footer_left = battery_right + g_line_h / 5;
    char ts[16];
    format_footer_time(ts, sizeof(ts), alternate_phase);
    const int time_x = scr_w - utf8font_measure_footer_text(ts) - 5;
    // SHIFT and saving can appear after the page is drawn.
    const int status_w = max(utf8font_measure_footer_text("SHIFT"),
                             utf8font_measure_footer_text("saving"));
    const int status_x = scr_w * 3 / 4 - status_w / 2;
    const int footer_right = min(time_x - g_line_h / 5, status_x - g_line_h / 3);
    char footer_center[320];
    ui_fit_text(footer_source, footer_center, sizeof(footer_center),
                footer_right - footer_left, true);
    const int footer_w = utf8font_measure_footer_text(footer_center);
    const int pn_x = max(footer_left, min((scr_w - footer_w) / 2, footer_right - footer_w));
    int foot_y = scr_h - utf8font_footer_height(g_line_h) - 2;
    if (foot_y < g_y) foot_y = g_y;

    // ── 左下角电压 ──
    const bool footer_warning =
        sysmode_begin_footer_warning(*g_disp, foot_y, mv);
    sysmode_draw_footer_text(*g_disp, footer_warning, footer_center, pn_x, foot_y, footer_right, g_line_h);
    sysmode_draw_footer_text(*g_disp, footer_warning, vs, 5, foot_y, battery_right, g_line_h);
    sysmode_draw_footer_text(*g_disp, footer_warning, ts, time_x, foot_y, scr_w - 5, g_line_h);

    if (!g_in_pre_render && !g_screenshot_render) {
        g_footer_alternate_phase = !g_footer_alternate_phase;
        g_footer_chapter_once[0] = 0;
    }

}

static void format_footer_time(char* out, size_t size, bool alternate_phase) {
    const ReaderFooterRightMode mode = app_settings_footer_right_mode();
    const bool show_rtc = mode == READER_FOOTER_RIGHT_CLOCK ||
        (mode == READER_FOOTER_RIGHT_ALTERNATE && alternate_phase);
    if (show_rtc) {
        sysmode_format_rtc_time(out, size);
    } else {
        const uint32_t sec = reader_document_reading_time_sec();
        snprintf(out, size, "%uh%um", (unsigned)(sec / 3600),
                 (unsigned)((sec % 3600) / 60));
    }
}
