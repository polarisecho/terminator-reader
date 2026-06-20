#include "app_reader_menu.h"
#include "app_reader.h"
#include "sd.h"
#include "utf8font.h"
#include "FastEPD.h"
#include <stdio.h>
#include <string.h>

static FASTEPD* g_disp = nullptr;
static int g_x = 0, g_y = 0, g_max_w = 0, g_line_h = 0;
static int g_select = 0;
static int g_page = 0;
static int g_per_page = 20;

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

static inline int scr_w() { return g_disp->width(); }
static inline int scr_h() { return g_disp->height(); }
static inline uint8_t* scr_buf() { return g_disp->currentBuffer(); }

static void render_list() {
    int n = sd_dir_count();
    uint8_t* buf = scr_buf();
    int w = scr_w(), h = scr_h();

    char title[512];
    snprintf(title, sizeof(title), " %s  (%d项)", sd_dir_path(), n);
    utf8font_drawSentance_buf(title, g_x, g_y, g_max_w, g_line_h, buf, w, h);

    int cur_y = g_y + g_line_h;
    if (n > 0) {
        int start = g_page * g_per_page;
        int end = start + g_per_page;
        if (end > n) end = n;
        for (int i = start; i < end; i++) {
            const DirEntry* e = sd_dir_get(i);
            if (!e) continue;
            char line[300], sz[32];
            format_size(sz, sizeof(sz), e->size);
            const char* m = (i == g_select) ? ">" : " ";
            if (e->is_dir) snprintf(line, sizeof(line), "%s [%s]", m, e->name);
            else snprintf(line, sizeof(line), "%s %s  %s", m, e->name, sz);
            utf8font_drawSentance_buf(line, g_x, cur_y, g_max_w, g_line_h, buf, w, h);
            cur_y += g_line_h;
            if (cur_y + g_line_h > h) break;
        }
    }

    int total = menu_reader_total_pages();
    const char* mn[] = {"菜单","文件","阅读设置","系统设置"};
    char st[128];
    snprintf(st, sizeof(st), " %s  %d/%d页  OK进入  返回",
             mn[app_get_mode()], g_page+1, total>0?total:0);
    utf8font_drawSentance_buf(st, g_x, h-g_line_h, g_max_w, g_line_h, buf, w, h);
}

static void refresh_full() {
    if (!g_disp) return;
    g_disp->fillScreen(0x0F);
    render_list();
    g_disp->fullUpdate(false, false);  // 不用默认CLEAR_SLOW，减少连续刷新残影
}

static void refresh_partial() {
    // partialUpdate 仅支持 1BPP 且 row 为 native 坐标
    // 当前用 4BPP + rotation，直接用全刷代替
    refresh_full();
}

void menu_reader_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_disp = &disp; g_x=x; g_y=y; g_max_w=max_w; g_line_h=line_h;
    g_select=0; g_page=0;
}

bool menu_reader_open(const char* path) {
    if (sd_dir_open(path) < 0) return false;
    g_select=0; g_page=0;
    if (g_disp) refresh_full();
    return true;
}

void menu_reader_close() { sd_dir_close(); g_select=0; g_page=0; }

bool menu_reader_enter() {
    if (!sd_dir_enter(g_select)) return false;
    g_select=0; g_page=0; refresh_full(); return true;
}

bool menu_reader_up() {
    if (!sd_dir_up()) return false;
    g_select=0; g_page=0; refresh_full(); return true;
}

void menu_reader_select_prev() {
    int n = sd_dir_count(); if (n<=0) return;
    int op = g_page;
    if (g_select>0) g_select--; else g_select=n-1;
    if (g_select < g_page*g_per_page) g_page = g_select/g_per_page;
    (g_page!=op) ? refresh_full() : refresh_partial();
}

void menu_reader_select_next() {
    int n = sd_dir_count(); if (n<=0) return;
    int op = g_page;
    if (g_select<n-1) g_select++; else g_select=0;
    if (g_select >= (g_page+1)*g_per_page) g_page = g_select/g_per_page;
    (g_page!=op) ? refresh_full() : refresh_partial();
}

void menu_reader_page_up() {
    if (g_page>0) { g_page--; g_select=g_page*g_per_page; }
    refresh_full();
}

void menu_reader_page_down() {
    int t = menu_reader_total_pages();
    if (g_page < t-1) { g_page++; int n=sd_dir_count(); g_select=g_page*g_per_page; if(g_select>=n) g_select=n-1; }
    refresh_full();
}

void menu_reader_goto_page(int page) {
    int t = menu_reader_total_pages(); if (t<=0) return;
    if (page<0) page=0; if (page>=t) page=t-1;
    g_page=page; g_select=g_page*g_per_page;
    int n=sd_dir_count(); if(g_select>=n) g_select=n-1;
    refresh_full();
}

int  menu_reader_selected_index() { return g_select; }
bool menu_reader_selected_is_dir() { const DirEntry* e=sd_dir_get(g_select); return e&&e->is_dir; }
int  menu_reader_per_page()    { return g_per_page; }
int  menu_reader_current_page(){ return g_page; }
int  menu_reader_count()       { return sd_dir_count(); }
int  menu_reader_total_pages() { int n=sd_dir_count(); return n>0 ? (n+g_per_page-1)/g_per_page : 0; }

const char* menu_reader_selected_path() {
    const DirEntry* e = sd_dir_get(g_select);
    if (!e) return "";
    const char* base = sd_dir_path();
    static char full[512];
    if (strcmp(base,"/")==0) snprintf(full,sizeof(full),"/%s",e->name);
    else snprintf(full,sizeof(full),"%s/%s",base,e->name);
    return full;
}
