#include "app_reader_menu.h"
#include "app_reader.h"
#include "sd.h"
#include "utf8font.h"
#include "ui_text.h"
#include "FastEPD.h"
#include "sysmode.h"
#include "btn.h"
#include <stdio.h>
#include <string.h>

static FASTEPD* g_disp = nullptr;
static int g_x = 0, g_y = 0, g_max_w = 0, g_line_h = 0;
static int g_select = 0;
static int g_page = 0;
static int g_per_page = 20;
static bool g_use_1bpp = true;
static constexpr int FOOTER_BOTTOM_MARGIN = 20;

// 左侧光标黑方块（0.8 * 行高）
static int bar_x() { return g_x-50; }
static int bar_w() { int w = g_line_h * 8 / 10;  return w; }
static int list_text_x() { return bar_x() + bar_w() + 20; }
static int bar_y(int sel, int page) { return g_y + g_line_h + (sel - page * g_per_page) * g_line_h; }
static void draw_bar(int idx, int page, uint8_t c) {
    const int x = bar_x(), y = bar_y(idx, page), w = bar_w();
    g_disp->fillRect(x, y, w, w, c);
    g_disp->fillRect(x + 3, y + 3, w - 6, w - 6, BBEP_WHITE);
    if (c == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(x, y, w, w, 3);
}

static void format_size(char* out, size_t out_sz, size_t bytes) {
    if (bytes < 1024) {
        snprintf(out, out_sz, "%uB", (unsigned)bytes);
    } else if (bytes < 1024 * 1024) {
        snprintf(out, out_sz, "%u.%uK", (unsigned)(bytes / 1024),
                 (unsigned)((bytes % 1024) * 10 / 1024));
    } else {
        snprintf(out, out_sz, "%u.%uM", (unsigned)(bytes / (1024 * 1024)),
                 (unsigned)((bytes % (1024 * 1024)) * 10 / (1024 * 1024)));
    }
}

static void fit_text_ellipsis(const char* src, char* out, size_t out_sz,
                              int max_px) {
    if (!out || out_sz == 0) return;
    out[0] = 0;
    if (!src || max_px <= 0) return;
    if (utf8font_measure_text(src) <= max_px) {
        strncpy(out, src, out_sz - 1);
        out[out_sz - 1] = 0;
        return;
    }

    static const char dots[] = "...";
    const int dots_w = utf8font_measure_text(dots);
    const char* p = src;
    size_t used = 0;
    int width = 0;
    while (*p) {
        uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) {
            ++p;
            continue;
        }
        const int adv = get_glyph_adv_width(decode_utf8_to_codepoint(p, len));
        if (width + adv + dots_w > max_px || used + len >= out_sz) break;
        memcpy(out + used, p, len);
        used += len;
        width += adv;
        p += len;
    }
    out[used] = 0;
    if (used + sizeof(dots) <= out_sz) memcpy(out + used, dots, sizeof(dots));
}

static inline int scr_w() { return g_disp->width(); }
static inline int scr_h() { return g_disp->height(); }
static inline uint8_t* scr_buf() { return g_disp->currentBuffer(); }

static void render_list() {
    int n = sd_dir_count();
    uint8_t* buf = scr_buf();
    int w = scr_w(), h = scr_h();
    const int text_x = list_text_x();

    // Rebuild the header with a measured trailing count. The path receives
    // exactly the remaining pixels, regardless of the count's digit length.
    char count_text[32], clipped_path[448];
    snprintf(count_text, sizeof(count_text), "%d项", n);
    const int header_right = min(g_max_w, w - 5);
    const int count_width = utf8font_measure_text(count_text);
    fit_text_ellipsis(sd_dir_path(), clipped_path, sizeof(clipped_path),
                      header_right - text_x - count_width -
                          max(1, g_line_h / 3));
    const int count_x = header_right - count_width;
    utf8font_drawSingleLine_buf(clipped_path, text_x, g_y,
                                count_x - max(1, g_line_h / 3),
                                g_line_h, buf, w, h);
    utf8font_drawSingleLine_buf(count_text, count_x, g_y, header_right,
                                g_line_h, buf, w, h);
    t2_btn_capture_poll();

    int cur_y = g_y + g_line_h;

    // "返回" 虚拟条目（始终在第一行）
    utf8font_drawSentance_buf("\xE2\x86\x90 返回", text_x, cur_y,
                              g_max_w, g_line_h, buf, w, h);
    t2_btn_capture_poll();
    cur_y += g_line_h;

    if (n > 0) {
        int start = g_page * g_per_page;
        int end = start + g_per_page;
        if (end > n) end = n;
        for (int i = start; i < end; i++) {
            const DirEntry* e = sd_dir_get(i);
            if (!e) continue;
            char line[300], clipped[280], sz[32];
            format_size(sz, sizeof(sz), e->size);
            int list_right = g_max_w;
            if (list_right > w - 5) list_right = w - 5;
            if (e->is_dir) {
                const int brackets_w = utf8font_measure_text("[]");
                fit_text_ellipsis(e->name, clipped, sizeof(clipped),
                                  list_right - text_x - brackets_w);
                snprintf(line, sizeof(line), "[%s]", clipped);
                utf8font_drawSingleLine_buf(line, text_x, cur_y, list_right,
                                            g_line_h, buf, w, h);
            } else {
                const int size_w = utf8font_measure_text(sz);
                const int size_x = list_right - size_w;
                const int name_right = size_x - max(1, g_line_h / 3);
                fit_text_ellipsis(e->name, clipped, sizeof(clipped),
                                  name_right - text_x);
                utf8font_drawSingleLine_buf(clipped, text_x, cur_y, name_right,
                                            g_line_h, buf, w, h);
                utf8font_drawSentance_buf(sz, size_x, cur_y, list_right,
                                          g_line_h, buf, w, h);
            }
            t2_btn_capture_poll();
            cur_y += g_line_h;
            if (cur_y + g_line_h > h) break;
        }
    }

    const FontIndexHeader* font = utf8font_header();
    const int font_h = font ? font->glyph_height : g_line_h;
    const int foot_y = h - utf8font_footer_height(font_h) - FOOTER_BOTTOM_MARGIN;
    const int total = menu_reader_total_pages();

    int mv = sysmode_read_battery_mv();
    char voltage[16];
    sysmode_format_footer_battery(voltage, sizeof(voltage), mv);
    const bool footer_warning =
        sysmode_begin_footer_warning(*g_disp, foot_y, mv);
    sysmode_draw_footer_text(*g_disp, footer_warning, voltage, 5, foot_y,
                               w - 5, font_h);

    char page[32];
    snprintf(page, sizeof(page), "%d/%d页", total > 0 ? g_page + 1 : 0,
             total);
    char time_text[16];
    sysmode_format_rtc_time(time_text, sizeof(time_text));
    const int time_w = utf8font_measure_footer_text(time_text);
    const int center_left = 5 + utf8font_measure_footer_text(voltage) + g_line_h / 3;
    const int shift_w = utf8font_measure_footer_text("SHIFT");
    const int status_w = max(shift_w, utf8font_measure_footer_text("saving"));
    const int center_right = min(w - time_w - 5,
                                 w * 3 / 4 - status_w / 2) - g_line_h / 3;
    char fitted_page[32];
    ui_fit_text(page, fitted_page, sizeof(fitted_page), center_right - center_left, true);
    const int page_w = utf8font_measure_footer_text(fitted_page);
    const int page_x = max(center_left, min((w - page_w) / 2, center_right - page_w));
    sysmode_draw_footer_text(*g_disp, footer_warning, fitted_page,
                             page_x, foot_y, center_right, font_h);
    if (app_is_shift()) {
        const int shift_x = w * 3 / 4 - shift_w / 2;
        const int ascii_h = utf8font_footer_ascii_height();
        sysmode_draw_footer_text(*g_disp, footer_warning, "SHIFT", shift_x,
            ascii_h ? h - ascii_h - FOOTER_BOTTOM_MARGIN : foot_y,
            w - 5, ascii_h ? ascii_h : font_h);
    }
    sysmode_draw_footer_text(*g_disp, footer_warning, time_text,
                             w - time_w - 5,
                              foot_y, w - 5, font_h);
    t2_btn_capture_poll();
}

static int g_select_prev = 0;

static void refresh_full() {
    if (!g_disp) return;
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    g_disp->fillScreen(BBEP_WHITE);
    render_list();
    draw_bar(g_select, g_page, BBEP_BLACK);
    g_select_prev = g_select;
    g_disp->fullUpdate(CLEAR_FAST, false);
    g_disp->backupPlane();  // 同步 pPrevious，保证后续局部刷新正确
    t2_btn_capture_end();
}

static void refresh_partial() {
    if (!g_disp) return;
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    draw_bar(g_select_prev, g_page, BBEP_WHITE);
    draw_bar(g_select, g_page, BBEP_BLACK);

    int s, e, rot = g_disp->getRotation();
    if (rot == 0) {
        int y0 = bar_y(g_select_prev, g_page);
        int y1 = bar_y(g_select, g_page);
        s = (y0 < y1 ? y0 : y1) - 1;
        e = (y0 < y1 ? y1 : y0) + g_line_h - 1;
    } else {
        int lw = g_disp->width();
        s = lw - bar_x() - bar_w() - 1;
        e = lw - bar_x();
    }
    --s;
    ++e;
    g_disp->partialUpdate(false, max(0, s),
                          min(g_disp->height() - 1, e));
    t2_btn_capture_end();
    g_select_prev = g_select;
}

void menu_reader_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_disp = &disp; g_x=x; g_y=y; g_max_w=max_w; g_line_h=line_h;
    // Reserve one row each for the title, virtual back item and footer.
    g_per_page = (disp.height() - g_y - 3 * g_line_h) / g_line_h;
    if (g_per_page < 1) g_per_page = 1;
    g_select=0; g_page=0;
}

bool menu_reader_open(const char* path) {
    int n = sd_dir_open(path);
    if (n < 0) return false;
    g_select=0; g_page=0;
    g_select_prev = 0;
    if (g_disp) refresh_full();
    return true;
}

void menu_reader_close() { sd_dir_close(); g_select=0; g_page=0; }

void menu_reader_refresh() {
    if (g_disp) refresh_full();
}

bool menu_reader_enter() {
    if (g_select == 0) return menu_reader_up();          // "返回"
    if (!sd_dir_enter(g_select - 1)) return false;
    g_select=0; g_page=0; refresh_full(); return true;
}

bool menu_reader_up() {
    if (!sd_dir_up()) return false;
    g_select=0; g_page=0; refresh_full(); return true;
}

void menu_reader_select_prev() {
    int n = sd_dir_count();
    if (n <= 0) {
        if (g_select != 0) { g_select_prev = g_select; g_select = 0; refresh_full(); }
        return;
    }
    int op = g_page;
    g_select_prev = g_select;
    if (g_select > 0) g_select--;
    else g_select = n;  // 绕回末项
    // 页面跟踪
    g_page = (g_select == 0) ? 0 : ((g_select - 1) / g_per_page);
    (g_page != op) ? refresh_full() : refresh_partial();
}

void menu_reader_select_next() {
    int n = sd_dir_count();
    if (n <= 0) {
        if (g_select != 0) { g_select_prev = g_select; g_select = 0; refresh_full(); }
        return;
    }
    int op = g_page;
    g_select_prev = g_select;
    if (g_select < n) g_select++;
    else g_select = 0;  // 绕回"返回"
    g_page = (g_select == 0) ? 0 : ((g_select - 1) / g_per_page);
    (g_page != op) ? refresh_full() : refresh_partial();
}

void menu_reader_move_selection(int delta) {
    const int n = sd_dir_count();
    const int slots = n + 1; // includes the virtual "back" row
    if (slots <= 1 || delta == 0) return;

    const int old_page = g_page;
    g_select_prev = g_select;
    g_select = (g_select + delta) % slots;
    if (g_select < 0) g_select += slots;
    g_page = (g_select == 0) ? 0 : ((g_select - 1) / g_per_page);

    if (g_page != old_page) refresh_full();
    else refresh_partial();
}

// 切换 1bpp / 4bpp 渲染模式，强制全刷
void menu_reader_toggle_mode() {
    g_use_1bpp = !g_use_1bpp;
    refresh_full();
}
bool menu_reader_is_1bpp() { return g_use_1bpp; }

void menu_reader_page_up() {
    menu_reader_goto_page(g_page - 1);
}

void menu_reader_page_down() {
    menu_reader_goto_page(g_page + 1);
}

void menu_reader_goto_page(int page) {
    const int t = menu_reader_total_pages();
    if (t <= 1) return;
    page %= t;
    if (page < 0) page += t;
    g_page = page;

    const int n = sd_dir_count();
    g_select = g_page * g_per_page + 1;
    if (g_select > n) g_select = n;
    refresh_full();
}

int  menu_reader_selected_index() { return g_select; }
bool menu_reader_selected_is_dir() {
    if (g_select == 0) return false;       // "返回" 不是目录
    const DirEntry* e = sd_dir_get(g_select - 1);
    return e && e->is_dir;
}
int  menu_reader_per_page()    { return g_per_page; }
int  menu_reader_current_page(){ return g_page; }
int  menu_reader_count()       { return sd_dir_count(); }
int  menu_reader_total_pages() { int n=sd_dir_count(); return n>0 ? (n+g_per_page-1)/g_per_page : 0; }

const char* menu_reader_selected_path() {
    if (g_select == 0) return "";
    const DirEntry* e = sd_dir_get(g_select - 1);
    if (!e) return "";
    const char* base = sd_dir_path();
    static char full[512];
    if (strcmp(base,"/")==0) snprintf(full,sizeof(full),"/%s",e->name);
    else snprintf(full,sizeof(full),"%s/%s",base,e->name);
    return full;
}
