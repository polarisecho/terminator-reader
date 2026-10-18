#include "app_reader_txt_set.h"
#include "app_reader_txt.h"
#include "reader_document.h"
#include "utf8font.h"
#include "FastEPD.h"
#include "sysmode.h"
#include "btn.h"
#include "ui_layout.h"
#include <Arduino.h>
#include <string.h>

// ═══════════════════════════════════
//  菜单条目文本（左对齐，与目录一致）
// ═══════════════════════════════════
static const char* kItems[TXT_SET_COUNT] = {
    "退出",        // TXT_SET_EXIT
    "关机",        // TXT_SET_SHUTDOWN
    "返回",        // TXT_SET_RETURN
    "书签",        // TXT_SET_BOOKMARK
    "跳转",        // TXT_SET_JUMP
    "重建索引",    // TXT_SET_REBUILD
};

// ═══════════════════════════════════
//  全局状态
// ═══════════════════════════════════
static FASTEPD* g_disp = nullptr;
static int g_x = 0, g_y = 0, g_max_w = 0, g_line_h = 0;
static UiLayout g_ui = {2070};
static int g_select = TXT_SET_RETURN;       // 默认「返回」（中间）
static int g_select_prev = TXT_SET_RETURN;

enum TxtSetView {
    TXT_SET_VIEW_MAIN,
    TXT_SET_VIEW_BOOKMARKS,
    TXT_SET_VIEW_BOOKMARK_ACTION,
    TXT_SET_VIEW_TOC,
};

static TxtSetView g_view = TXT_SET_VIEW_MAIN;
static int g_bookmark_select = 0;      // 0=return, 1..5=bookmark slots
static int g_bookmark_prev = 0;
static int g_action_slot = -1;
static int g_toc_select = 0;
static int g_toc_prev = 0;
static int g_toc_first = 0;

static void refresh_full();
static void partial_logical_x(int x, int width);

// ═══════════════════════════════════
//  辅助
// ═══════════════════════════════════
static inline int scr_w() { return g_disp->width(); }
static inline int scr_h() { return g_disp->height(); }
static inline uint8_t* scr_buf() { return g_disp->currentBuffer(); }

// 条目 y 坐标（整体垂直居中）
static int item_y(int idx) {
    int total_h = TXT_SET_COUNT * g_line_h;
    int top = g_y + (scr_h() - g_y - total_h) / 2;
    if (top < g_y + g_line_h) top = g_y + g_line_h;  // 顶部留一行给标题
    return top + idx * g_line_h;
}

// 左侧黑色方块：宽 = 0.8 * 行高，位于文字左侧
static int bar_w() { return (int)(g_line_h * 6 / 10); }
static int bar_h() { return bar_w() * 8 / 6; }
static int bar_x() { return g_x - bar_w() - g_ui.px(10); }
static int bar_y(int idx) { return item_y(idx); }

static void draw_bar(int idx, uint8_t c) {
    const int x = bar_x(), y = bar_y(idx), w = bar_w(), h = bar_h();
    g_disp->fillRect(x, y, w, h, c);
    g_disp->fillRect(x + 4, y + 4, w - 8, h - 8, BBEP_WHITE);
    if (c == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(x, y, w, h, 4);
}

static int bookmark_x() {
    return g_ui.compact() ? g_x + g_line_h : g_x + g_ui.px(520);
}
static int bookmark_top() { return item_y(TXT_SET_BOOKMARK) - 2 * g_line_h; }
static int bookmark_y(int idx) { return bookmark_top() + idx * g_line_h; }
static int bookmark_bar_w() { return g_line_h * 6 / 10; }
static int bookmark_bar_x() {
    return bookmark_x() - bookmark_bar_w() - g_ui.px(10);
}
static int bookmark_line_x() {
    return g_x + utf8font_measure_text(kItems[TXT_SET_BOOKMARK]) +
           g_ui.px(20);
}
static int action_x() {
    if (g_ui.compact())
        return g_max_w - utf8font_measure_text("覆盖") - 28;
    return bookmark_x() + g_ui.px(720);
}
// Keep the five-digit page column compact: digits are narrower than CJK
// glyphs, so shifting it left by roughly 1/4 line height still leaves room.
static int action_left() { return action_x() - g_ui.px(80); }
static int bookmark_value_right() { return action_left() - g_ui.px(35); }
static int bookmark_field_w() {
    char pages[16];
    snprintf(pages, sizeof(pages), "%d", max(99999, reader_document_total_pages()));
    return utf8font_measure_text(pages);
}
static int bookmark_value_left() {
    return bookmark_value_right() - bookmark_field_w();
}
static bool bookmark_is_current(int slot) {
    return slot >= 0 && slot < READER_BOOKMARK_COUNT &&
           reader_document_bookmark_page(slot) ==
               reader_document_current_page();
}
static int action_right() {
    int text_w = utf8font_measure_text("读取");
    int overwrite_w = utf8font_measure_text("覆盖");
    if (overwrite_w > text_w) text_w = overwrite_w;
    // Match the unscaled text inset used by render_bookmark_action().
    int right = action_x() + 20 + text_w + 8;
    return right < scr_w() ? right : scr_w();
}

static int toc_rows() {
    const int rows = (scr_h() - g_y - (g_ui.compact() ? 3 : 2) * g_line_h) / g_line_h;
    return rows > 0 ? rows : 1;
}

static int toc_text_x(int index) {
    int depth = reader_document_toc_depth(index);
    if (depth > 5) depth = 5;
    return g_x + depth * (g_line_h / 2);
}

static int toc_row_y(int index) {
    return g_y + (g_ui.compact() ? 2 : 1) * g_line_h +
           (index - g_toc_first) * g_line_h;
}

static int toc_bar_x(int index) {
    return toc_text_x(index) - bar_w() - g_ui.px(10);
}

static void fit_toc_text(const char* input, char* output, size_t output_size,
                         int max_width) {
    if (!input || !output || output_size == 0) return;
    size_t used = 0;
    int width = 0;
    const int dots = utf8font_measure_text("...");
    const int ellipsis_gap = max(8, g_line_h / 10);
    while (*input && used + 1 < output_size) {
        const uint8_t len = utf8_char_length((uint8_t)*input);
        if (!len || strlen(input) < len || used + len >= output_size) break;
        const uint16_t cp = decode_utf8_to_codepoint(input, len);
        const int advance = get_glyph_adv_width(cp);
        if (width + advance + dots + ellipsis_gap > max_width) {
            // Glyph bitmaps can extend a little beyond their advance width.
            // Drop the last retained codepoint as an optical safety margin so
            // the ellipsis never touches or paints over it.
            if (used > 0) {
                size_t previous = used - 1;
                while (previous > 0 &&
                       (((uint8_t)output[previous] & 0xC0) == 0x80))
                    --previous;
                used = previous;
            }
            if (used + 3 < output_size) {
                memcpy(output + used, "...", 3); used += 3;
            }
            break;
        }
        memcpy(output + used, input, len);
        used += len;
        input += len;
        width += advance;
    }
    output[used] = 0;
}

static void draw_toc_bar(int index, uint8_t color) {
    if (index < g_toc_first || index >= g_toc_first + toc_rows()) return;
    const int x = toc_bar_x(index);
    const int y = toc_row_y(index);
    g_disp->fillRect(x, y, bar_w(), bar_h(), color);
    g_disp->fillRect(x + 4, y + 4, bar_w() - 8, bar_h() - 8, BBEP_WHITE);
    if (color == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(
            x, y, bar_w(), bar_h(), 4);
}

static int toc_page_right() { return scr_w() - g_ui.px(50); }
static const char* toc_return_hint() { return "O返回阅读"; }
static int toc_return_left() {
    return toc_page_right() - utf8font_measure_text(toc_return_hint());
}

static int toc_header_current_x() {
    return g_x + utf8font_measure_text("目录") + g_ui.px(35);
}
static int toc_header_number_w() {
    char count[16];
    snprintf(count, sizeof(count), "%d", max(9999, reader_document_toc_count()));
    return utf8font_measure_text(count);
}
static int toc_header_slash_x() {
    return toc_header_current_x() + toc_header_number_w() + g_ui.px(15);
}
static int toc_header_total_x() {
    return toc_header_slash_x() + utf8font_measure_text("/") + g_ui.px(15);
}
static int toc_header_range_x() {
    return toc_header_total_x() + toc_header_number_w() + g_ui.px(45);
}

static void draw_toc_current_index() {
    char current[12];
    snprintf(current, sizeof(current), "%d", g_toc_select + 1);
    const int width = utf8font_measure_text(current);
    const int right = toc_header_current_x() + toc_header_number_w();
    utf8font_drawSentance_buf(current, right - width, g_y, right,
                              g_line_h, scr_buf(), scr_w(), scr_h());
}

static void draw_toc_header() {
    const int count = reader_document_toc_count();
    const int end = min(count, g_toc_first + toc_rows());
    utf8font_drawSentance_buf("目录", g_x, g_y, toc_header_current_x() - 10,
                              g_line_h, scr_buf(), scr_w(), scr_h());
    draw_toc_current_index();
    utf8font_drawSentance_buf("/", toc_header_slash_x(), g_y,
                              toc_header_total_x() - 10, g_line_h,
                              scr_buf(), scr_w(), scr_h());

    char total[12];
    snprintf(total, sizeof(total), "%d", count);
    utf8font_drawSentance_buf(total, toc_header_total_x(), g_y,
                              toc_header_total_x() + toc_header_number_w(),
                              g_line_h, scr_buf(), scr_w(), scr_h());

    char range[40];
    snprintf(range, sizeof(range), "范围%d-%d", g_toc_first + 1, end);
    utf8font_drawSingleLine_buf(range,
                              g_ui.compact() ? g_x : toc_header_range_x(),
                              g_y + (g_ui.compact() ? g_line_h : 0),
                              toc_return_left() - 20,
                              g_line_h, scr_buf(), scr_w(), scr_h());
}

static void draw_toc_footer() {
    const int y = scr_h() - g_line_h - 2;
    char battery[16];
    snprintf(battery, sizeof(battery), "%.2fV",
             sysmode_read_battery_mv() / 1000.0f);
    utf8font_drawSentance_buf(battery, 5, y, 500, g_line_h,
                              scr_buf(), scr_w(), scr_h());

    char book[256];
    fit_toc_text(reader_document_name(), book, sizeof(book), scr_w() - 600);
    const int book_w = utf8font_measure_text(book);
    int book_x = (scr_w() - book_w) / 2;
    if (book_x < 250) book_x = 250;
    utf8font_drawSentance_buf(book, book_x, y, scr_w() - 250,
                              g_line_h, scr_buf(), scr_w(), scr_h());
}

static void render_toc() {
    uint8_t* buf = scr_buf();
    const int count = reader_document_toc_count();
    draw_toc_header();
    const char* return_hint = toc_return_hint();
    const int return_w = utf8font_measure_text(return_hint);
    utf8font_drawSingleLine_buf(return_hint, toc_page_right() - return_w,
                              g_y + (g_ui.compact() ? g_line_h : 0),
                              toc_page_right(), g_line_h,
                              buf, scr_w(), scr_h());
    const int end = min(count, g_toc_first + toc_rows());
    for (int i = g_toc_first; i < end; ++i) {
        const int x = toc_text_x(i);
        char page[20];
        snprintf(page, sizeof(page), "%d", reader_document_toc_page(i) + 1);
        const int pw = utf8font_measure_text(page);
        const int page_x = toc_page_right() - pw;
        // Keep one complete glyph-height column clear before the page number.
        // Short top-level titles fill the remaining span with leader dots;
        // long titles are truncated at this exact same boundary.
        const int title_limit = page_x - max(1, g_line_h / 3);
        char title_source[384];
        const char* raw_title = reader_document_toc_title(i);
        strncpy(title_source, raw_title ? raw_title : "",
                sizeof(title_source) - 1);
        title_source[sizeof(title_source) - 1] = 0;
        if (reader_document_toc_depth(i) == 0) {
            // One continuous text run avoids overlaying a separately measured
            // leader on the final glyph (especially a missing-glyph square).
            // Append more dots than any row can display and let the normal
            // text fitter clip the whole title+leader run at one boundary.
            size_t used = strlen(title_source);
            while (used + 1 < sizeof(title_source))
                title_source[used++] = '.';
            title_source[used] = 0;
        }
        char title[384];
        fit_toc_text(title_source, title, sizeof(title), title_limit - x);
        utf8font_drawSingleLine_buf(title, x, toc_row_y(i), title_limit,
                                    g_line_h, buf, scr_w(), scr_h());
        utf8font_drawSentance_buf(page, page_x, toc_row_y(i),
                                  toc_page_right(), g_line_h,
                                  buf, scr_w(), scr_h());
    }
    draw_toc_bar(g_toc_select, BBEP_BLACK);
    draw_toc_footer();
}

static void open_toc() {
    const int count = reader_document_toc_count();
    if (count <= 0) return;
    g_view = TXT_SET_VIEW_TOC;
    g_toc_select = reader_document_current_toc();
    if (g_toc_select < 0 || g_toc_select >= count) g_toc_select = 0;
    g_toc_prev = g_toc_select;
    g_toc_first = (g_toc_select / toc_rows()) * toc_rows();
    refresh_full();
}

static void refresh_toc_selection(int old_first) {
    if (old_first != g_toc_first) { refresh_full(); return; }
    t2_btn_capture_begin();
    g_disp->fillRect(toc_header_current_x(), g_y, toc_header_number_w(),
                     g_line_h, BBEP_WHITE);
    draw_toc_current_index();
    draw_toc_bar(g_toc_prev, BBEP_WHITE);
    draw_toc_bar(g_toc_select, BBEP_BLACK);
    const int left = min(toc_header_current_x(),
                         min(toc_bar_x(g_toc_prev), toc_bar_x(g_toc_select)));
    const int right = max(toc_bar_x(g_toc_prev), toc_bar_x(g_toc_select)) + bar_w();
    const int update_right = max(
        right, toc_header_current_x() + toc_header_number_w());
    // One more guard pixel outside the one-pixel cleanup mask.
    partial_logical_x(left - 1, update_right - left + 2);
    t2_btn_capture_end();
}

static void finish_partial(int s, int e) {
    const int rot = g_disp->getRotation();
    const int limit = (rot == 90 || rot == 270)
        ? g_disp->width() - 1 : g_disp->height() - 1;
    if (s < 0) s = 0;
    if (e > limit) e = limit;
    if (e < s) return;
    g_disp->partialUpdate(false, s, e);
}

static void partial_logical_x(int x, int width) {
    if (width <= 0) return;
    const int logical_w = g_disp->width();
    if (x < 0) { width += x; x = 0; }
    if (x + width > logical_w) width = logical_w - x;
    if (width <= 0) return;

    int s, e;
    const int rot = g_disp->getRotation();
    if (rot == 90 || rot == 270) {
        // The supplied interval includes the cleanup mask. Both inclusive
        // native endpoints stay one more pixel outside it.
        s = logical_w - x - width - 1;
        e = logical_w - x;
    } else {
        // The current panel is rotated 90 degrees. Fall back to the complete
        // logical-height band if that configuration is ever changed.
        s = 0;
        e = g_disp->height() - 1;
    }
    finish_partial(s, e);
}

static void draw_bookmark_bar(int idx, uint8_t color) {
    const int x = bookmark_bar_x(), y = bookmark_y(idx);
    const int w = bookmark_bar_w(), h = w * 8 / 6;
    g_disp->fillRect(x, y, w, h, color);
    g_disp->fillRect(x + 4, y + 4, w - 8, h - 8, BBEP_WHITE);
    if (color == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(x, y, w, h, 4);
}

static void render_bookmark_panel() {
    uint8_t* buf = scr_buf();
    const int w = scr_w(), h = scr_h();
    const int line_x = bookmark_line_x();
    const int line_end_x = bookmark_bar_x() - 20;
    const int line_w = line_end_x - line_x;
    const int line_y = item_y(TXT_SET_BOOKMARK) + g_line_h / 2;
    if (line_w > 0) {
        g_disp->fillRect(line_x, line_y, line_w, 4, BBEP_BLACK);

        // Turn upward at the right endpoint and reach the top of the detail
        // list's “返回” row, forming the requested bent connector.
        const int detail_top = bookmark_y(0);
        if (detail_top < line_y) {
            g_disp->fillRect(line_end_x - 4, detail_top,
                             4, line_y - detail_top + 4, BBEP_BLACK);
        }
    }

    utf8font_drawSentance_buf("返回", bookmark_x(), bookmark_y(0),
                              action_left() - 20, g_line_h, buf, w, h);
    for (int i = 0; i < READER_BOOKMARK_COUNT; ++i) {
        char label[32];
        char page_text[16];
        int page = reader_document_bookmark_page(i);
        snprintf(label, sizeof(label), "书签%d：", i + 1);
        utf8font_drawSentance_buf(label, bookmark_x(), bookmark_y(i + 1),
                                  bookmark_value_right(), g_line_h, buf, w, h);
        if (bookmark_is_current(i)) {
            const int marker_x = bookmark_x() + utf8font_measure_text(label) + 10;
            utf8font_drawSingleLine_buf(g_ui.compact() ? "当前" : "（当前）", marker_x,
                                        bookmark_y(i + 1),
                                        bookmark_value_left() - 10,
                                        g_line_h, buf, w, h);
        }

        if (page >= 0) snprintf(page_text, sizeof(page_text), "%d", page + 1);
        else strncpy(page_text, "--", sizeof(page_text));
        page_text[sizeof(page_text) - 1] = 0;

        // Reserve the width of five digits and align the actual value to its
        // right edge. No trailing “页” is drawn in the compact bookmark list.
        const int field_w = bookmark_field_w();
        const int value_w = utf8font_measure_text(page_text);
        const int value_x = bookmark_value_right() - value_w;
        g_disp->fillRect(bookmark_value_right() - field_w, bookmark_y(i + 1),
                         field_w, g_line_h, BBEP_WHITE);
        utf8font_drawSentance_buf(page_text, value_x, bookmark_y(i + 1),
                                  bookmark_value_right(), g_line_h,
                                  buf, w, h);
    }
    draw_bookmark_bar(g_bookmark_select, BBEP_BLACK);
}

static void clear_bookmark_panel(bool include_action) {
    int left = bookmark_line_x();
    int right = include_action ? action_right() : action_left();
    int top = bookmark_top() - 10;
    int bottom = bookmark_y(READER_BOOKMARK_COUNT) +
                 (include_action ? 2 * g_line_h : g_line_h);
    draw_bookmark_bar(g_bookmark_select, BBEP_WHITE);
    g_disp->fillRect(left, top, right - left, bottom - top, BBEP_WHITE);
}

static void render_bookmark_action() {
    uint8_t* buf = scr_buf();
    const int w = scr_w(), h = scr_h();
    const int center_y = bookmark_y(g_bookmark_select);
    const int ax = action_x();
    const int top = center_y - g_line_h;

    g_disp->fillRect(ax, top, 4, 3 * g_line_h, BBEP_BLACK);
    utf8font_drawSingleLine_buf("读取", ax + 20, top, action_right(),
                              g_line_h, buf, w, h);
    // Connect the selected bookmark row directly into the action bar.
    const int arrow_y = center_y + g_line_h / 2;
    g_disp->fillRect(action_left(), arrow_y - 2,
                     ax - action_left() + 4, 4, BBEP_BLACK);
    utf8font_drawSingleLine_buf("覆盖", ax + 20, center_y + g_line_h,
                              action_right(), g_line_h, buf, w, h);
}

static void clear_bookmark_action_area() {
    const int center_y = bookmark_y(g_bookmark_select);
    const int top = center_y - g_line_h - 4;
    const int bottom = center_y + 2 * g_line_h + 4;
    g_disp->fillRect(action_left(), top,
                     action_right() - action_left(), bottom - top,
                     BBEP_WHITE);
}

static void open_bookmark_panel() {
    g_view = TXT_SET_VIEW_BOOKMARKS;
    g_bookmark_select = 0;
    g_bookmark_prev = 0;
    g_action_slot = -1;
    if (g_ui.compact()) { refresh_full(); return; }
    t2_btn_capture_begin();
    render_bookmark_panel();
    partial_logical_x(bookmark_line_x(), action_left() - bookmark_line_x());
    t2_btn_capture_end();
}

static void close_bookmark_panel() {
    if (g_ui.compact()) {
        g_view = TXT_SET_VIEW_MAIN;
        g_action_slot = -1;
        refresh_full();
        return;
    }
    t2_btn_capture_begin();
    clear_bookmark_panel(true);
    // The panel overlaps the right half of the lower main-menu labels. Restore
    // those labels before exposing the cleared region on the display.
    uint8_t* buf = scr_buf();
    for (int i = 0; i < TXT_SET_COUNT; ++i) {
        const char* label = i == TXT_SET_JUMP && reader_document_toc_count() > 0
            ? "目录" : kItems[i];
        utf8font_drawSentance_buf(label, g_x, item_y(i), g_max_w,
                                  g_line_h, buf, scr_w(), scr_h());
    }
    partial_logical_x(bookmark_line_x(),
                      action_right() - bookmark_line_x());
    t2_btn_capture_end();
    g_view = TXT_SET_VIEW_MAIN;
    g_action_slot = -1;
}

static void refresh_bookmark_selection() {
    t2_btn_capture_begin();
    draw_bookmark_bar(g_bookmark_prev, BBEP_WHITE);
    draw_bookmark_bar(g_bookmark_select, BBEP_BLACK);
    partial_logical_x(bookmark_bar_x() - 1, bookmark_bar_w() + 2);
    t2_btn_capture_end();
    g_bookmark_prev = g_bookmark_select;
}

static void open_bookmark_action() {
    g_view = TXT_SET_VIEW_BOOKMARK_ACTION;
    g_action_slot = g_bookmark_select - 1;
    t2_btn_capture_begin();
    render_bookmark_action();
    partial_logical_x(action_left(), action_right() - action_left());
    t2_btn_capture_end();
}

static void close_bookmark_action(bool bookmark_changed) {
    t2_btn_capture_begin();
    clear_bookmark_action_area();
    if (bookmark_changed) render_bookmark_panel();
    const int left = bookmark_changed ? bookmark_value_left() : action_left();
    partial_logical_x(left, action_right() - left);
    t2_btn_capture_end();
    g_view = TXT_SET_VIEW_BOOKMARKS;
    g_action_slot = -1;
}

// ═══════════════════════════════════
//  渲染
// ═══════════════════════════════════
static void render_footer(uint8_t* buf, int w, int h) {
    int foot_y = h - g_line_h - 2;
    if (foot_y < g_y) foot_y = g_y;

    // 底部居中页码
    char pn[32];
    snprintf(pn, sizeof(pn), "%d / %d",
             reader_document_current_page() + 1, reader_document_total_pages());
    int pn_w = utf8font_measure_text(pn);
    int pn_x = (w - pn_w) / 2;
    if (pn_x < 0) pn_x = 0;
    // 左下角电压
    int mv = sysmode_read_battery_mv();
    char vs[16];
    sysmode_format_footer_battery(vs, sizeof(vs), mv);
    const bool footer_warning =
        sysmode_begin_footer_warning(*g_disp, foot_y, mv);
    sysmode_draw_footer_text(*g_disp, footer_warning, pn, pn_x, foot_y,
                             10000, g_line_h);
    sysmode_draw_footer_text(*g_disp, footer_warning, vs, 5, foot_y, 500,
                             g_line_h);

    char ts[16];
    sysmode_format_rtc_time(ts, sizeof(ts));
    int tw = utf8font_measure_text(ts);
    sysmode_draw_footer_text(*g_disp, footer_warning, ts, w - tw - 5,
                             foot_y, w - 5, g_line_h);

    // Align to the actual default “返回” selector center. Leave one complete
    // line-thickness gap at the panel edge; touching x=0 appears to produce a
    // long edge artifact on this panel during later partial updates.
    const int decor_y = bar_y(TXT_SET_RETURN) + bar_h() / 2 - 3;
    const int decor_thickness = 6;
    const int decor_left = decor_thickness;
    const int decor_right = bar_x() - 12;
    g_disp->fillRect(decor_left, decor_y, decor_right - decor_left,
                     decor_thickness,
                     footer_warning ? BBEP_WHITE : BBEP_BLACK);
}

static void render_list() {
    uint8_t* buf = scr_buf();
    int w = scr_w(), h = scr_h();

    if (g_view == TXT_SET_VIEW_TOC) {
        render_toc();
        return;
    }

    // 标题（左对齐）
    utf8font_drawSentance_buf("阅读设置", g_x, g_y, g_max_w, g_line_h, buf, w, h);

    // 条目（左对齐，与目录一致）
    if (!g_ui.compact() || g_view == TXT_SET_VIEW_MAIN) {
        for (int i = 0; i < TXT_SET_COUNT; i++) {
            const char* label = i == TXT_SET_JUMP && reader_document_toc_count() > 0
                ? "目录" : kItems[i];
            utf8font_drawSentance_buf(label, g_x, item_y(i), g_max_w,
                                      g_line_h, buf, w, h);
        }
    }

    // Keep this hint on the same top row as “阅读设置”. ASCII O is present
    // in every configured font and resembles the round SHIFT key cap.
    utf8font_drawSentance_buf("O返回阅读", w / 2 + 60, g_y, w - 5,
                              g_line_h, buf, w, h);

    // 底部状态栏（书本布局：电压 / 页码 / 时间）
    render_footer(buf, w, h);

    // A forced full refresh must preserve whichever bookmark layer is open.
    if (g_view != TXT_SET_VIEW_MAIN) render_bookmark_panel();
    if (g_view == TXT_SET_VIEW_BOOKMARK_ACTION) render_bookmark_action();
}

static void refresh_full() {
    if (!g_disp) return;
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    g_disp->fillScreen(BBEP_WHITE);
    render_list();
    if (g_view != TXT_SET_VIEW_TOC &&
        (!g_ui.compact() || g_view == TXT_SET_VIEW_MAIN))
        draw_bar(g_select, BBEP_BLACK);
    g_select_prev = g_select;
    g_disp->fullUpdate(CLEAR_FAST, false);
    g_disp->backupPlane();
    t2_btn_capture_end();
}

static void refresh_partial() {
    if (!g_disp) return;
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    // Match the proven main-directory selector path exactly: redraw only the
    // old/new boxes and refresh the narrow native-row range occupied by their
    // shared logical x coordinate.
    draw_bar(g_select_prev, BBEP_WHITE);
    draw_bar(g_select, BBEP_BLACK);

    int s, e, rot = g_disp->getRotation();
    if (rot == 0) {
        int y0 = bar_y(g_select_prev);
        int y1 = bar_y(g_select);
        s = (y0 < y1 ? y0 : y1) - 1;
        e = (y0 < y1 ? y1 : y0) + g_line_h - 1;
    } else {
        const int lw = g_disp->width();
        // Rotation 90 maps logical x to native row (lw - 1 - x). Keep one
        // guard pixel on both logical sides of the selector rectangle.
        s = lw - bar_x() - bar_w() - 1;
        e = lw - bar_x();
    }
    --s;
    ++e;
    finish_partial(s, e);
    t2_btn_capture_end();
    g_select_prev = g_select;
}

static void reset_view_state() {
    g_view = TXT_SET_VIEW_MAIN;
    g_bookmark_select = 0;
    g_bookmark_prev = 0;
    g_action_slot = -1;
    g_toc_select = 0;
    g_toc_prev = 0;
    g_toc_first = 0;
}

// ═══════════════════════════════════
//  公共接口
// ═══════════════════════════════════
void reader_txt_set_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_disp = &disp;
    g_x = x;
    g_y = y;
    g_max_w = max_w;
    g_line_h = line_h;
    g_ui = ui_layout(disp.width(), disp.height());
    g_select = TXT_SET_RETURN;
    g_select_prev = TXT_SET_RETURN;
    reset_view_state();
}

void reader_txt_set_open() {
    // MID lends the next-page work arena to the menu. The displayed page is
    // retained separately by reader_document and survives all menu drawing.
    reader_txt_invalidate_pre_render();
    g_select = TXT_SET_RETURN;
    g_select_prev = TXT_SET_RETURN;
    reset_view_state();
    // 进入设置界面时保存一次阅读页码索引
    reader_document_save_progress();
    refresh_full();
}

void reader_txt_set_close() {
    g_select = TXT_SET_RETURN;
    g_select_prev = TXT_SET_RETURN;
    reset_view_state();
}

void reader_txt_set_refresh() {
    if (g_disp) refresh_full();
}

TxtSetAction reader_txt_set_move_selection(int delta) {
    if (delta == 0) return TXT_SET_NONE;

    if (g_view == TXT_SET_VIEW_TOC) {
        const int count = reader_document_toc_count();
        if (count <= 0) return TXT_SET_NONE;
        g_toc_prev = g_toc_select;
        const int old_first = g_toc_first;
        int next = g_toc_select + delta;
        if (next < 0) next = 0;
        if (next >= count) next = count - 1;
        g_toc_select = next;
        if (g_toc_select < g_toc_first)
            g_toc_first = (g_toc_select / toc_rows()) * toc_rows();
        else if (g_toc_select >= g_toc_first + toc_rows())
            g_toc_first = (g_toc_select / toc_rows()) * toc_rows();
        if (g_toc_select != g_toc_prev)
            refresh_toc_selection(old_first);
        return TXT_SET_NONE;
    }

    if (g_view == TXT_SET_VIEW_BOOKMARK_ACTION) {
        if (delta < 0) {
            if (bookmark_is_current(g_action_slot)) {
                Serial.printf("txt_set: bookmark %d already current; read ignored\n",
                              g_action_slot + 1);
            } else if (g_action_slot >= 0 &&
                       reader_document_bookmark_jump(g_action_slot)) {
                reset_view_state();
                return TXT_SET_BOOKMARK_READ;
            }
        } else if (g_action_slot >= 0 &&
                   reader_document_bookmark_set_current(g_action_slot)) {
            // A burst of DOWN presses still performs only one overwrite.
            close_bookmark_action(true);
        }
        return TXT_SET_NONE;
    }

    if (g_view == TXT_SET_VIEW_BOOKMARKS) {
        const int count = READER_BOOKMARK_COUNT + 1;
        g_bookmark_prev = g_bookmark_select;
        g_bookmark_select = ((g_bookmark_select + delta) % count + count) % count;
        if (g_bookmark_select != g_bookmark_prev) refresh_bookmark_selection();
        return TXT_SET_NONE;
    }

    g_select_prev = g_select;
    g_select = ((g_select + delta) % TXT_SET_COUNT + TXT_SET_COUNT) %
               TXT_SET_COUNT;
    if (g_select != g_select_prev) refresh_partial();
    return TXT_SET_NONE;
}

TxtSetAction reader_txt_set_select_prev() {
    return reader_txt_set_move_selection(-1);
}

TxtSetAction reader_txt_set_select_next() {
    return reader_txt_set_move_selection(1);
}

TxtSetAction reader_txt_set_enter() {
    if (g_view == TXT_SET_VIEW_TOC) {
        if (reader_document_toc_jump(g_toc_select)) {
            reset_view_state();
            return TXT_SET_TOC_READ;
        }
        return TXT_SET_NONE;
    }
    if (g_view == TXT_SET_VIEW_BOOKMARK_ACTION) {
        close_bookmark_action(false);
        return TXT_SET_NONE;
    }
    if (g_view == TXT_SET_VIEW_BOOKMARKS) {
        if (g_bookmark_select == 0) close_bookmark_panel();
        else if (bookmark_is_current(g_bookmark_select - 1)) {
            Serial.printf("txt_set: bookmark %d is current; enter ignored\n",
                          g_bookmark_select);
        } else open_bookmark_action();
        return TXT_SET_NONE;
    }

    TxtSetAction act = (TxtSetAction)g_select;
    switch (act) {
        case TXT_SET_RETURN:
            // 返回阅读器：由调用方处理
            return TXT_SET_RETURN;
        case TXT_SET_EXIT:
            // 退出到主菜单：由调用方处理
            return TXT_SET_EXIT;
        case TXT_SET_SHUTDOWN:
            // TODO: 关机
            Serial.println("txt_set: 关机（未实现）");
            return TXT_SET_NONE;
        case TXT_SET_BOOKMARK:
            open_bookmark_panel();
            return TXT_SET_NONE;
        case TXT_SET_JUMP:
            if (reader_document_toc_count() > 0) open_toc();
            else Serial.println("txt_set: 当前文档没有 EPUB 目录");
            return TXT_SET_NONE;
        case TXT_SET_REBUILD:
            return TXT_SET_REBUILD;
        default:
            return TXT_SET_NONE;
    }
}

int reader_txt_set_selected() { return g_select; }
