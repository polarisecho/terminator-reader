#include "app_reader_txt_set.h"
#include "app_reader_txt.h"
#include "utf8font.h"
#include "FastEPD.h"
#include "sysmode.h"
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
static int g_select = TXT_SET_RETURN;       // 默认「返回」（中间）
static int g_select_prev = TXT_SET_RETURN;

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
static int bar_x() { return g_x - bar_w() - 10; }   // 文字左边留 4px 间距
static int bar_y(int idx) { return item_y(idx); }

static void draw_bar(int idx, uint8_t c) {
    g_disp->fillRect(bar_x(), bar_y(idx), bar_w(), bar_w()*8/6, c);
    g_disp->fillRect(bar_x()+4, bar_y(idx)+4, bar_w()-8, bar_w()*8/6-8, BBEP_WHITE); 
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
             reader_txt_current_page() + 1, reader_txt_total_pages());
    int pn_w = (int)(strlen(pn) * g_line_h * 0.6f);
    int pn_x = (w - pn_w) / 2;
    if (pn_x < 0) pn_x = 0;
    utf8font_drawSentance_buf(pn, pn_x, foot_y, 10000, g_line_h, buf, w, h);

    // 左下角电压
    int mv = sysmode_read_battery_mv();
    char vs[16];
    snprintf(vs, sizeof(vs), "%.2fV", mv / 1000.0f);
    utf8font_drawSentance_buf(vs, 5, foot_y, 500, g_line_h, buf, w, h);

    // 右下角阅读时间
    uint32_t sec = reader_txt_reading_time_sec();
    char ts[16];
    if (sec < 3600)
        snprintf(ts, sizeof(ts), "%um", (unsigned)(sec / 60));
    else
        snprintf(ts, sizeof(ts), "%uh%um", (unsigned)(sec / 3600),
                 (unsigned)((sec % 3600) / 60));
    int tw = (int)(strlen(ts) * g_line_h * 0.6f);
    utf8font_drawSentance_buf(ts, w - tw - 5, foot_y, 500, g_line_h, buf, w, h);

    g_disp->fillRect(0,scr_h()/2-3,bar_x()-10, 6, BBEP_BLACK);
}

static void render_list() {
    uint8_t* buf = scr_buf();
    int w = scr_w(), h = scr_h();

    // 标题（左对齐）
    utf8font_drawSentance_buf("阅读设置", g_x, g_y, g_max_w, g_line_h, buf, w, h);

    // 条目（左对齐，与目录一致）
    for (int i = 0; i < TXT_SET_COUNT; i++) {
        utf8font_drawSentance_buf(kItems[i], g_x, item_y(i), g_max_w, g_line_h, buf, w, h);
    }

    // 底部状态栏（书本布局：电压 / 页码 / 时间）
    render_footer(buf, w, h);
}

static void refresh_full() {
    if (!g_disp) return;
    g_disp->clearWhite(false);
    g_disp->setMode(BB_MODE_1BPP);
    render_list();
    draw_bar(g_select, BBEP_BLACK);
    g_select_prev = g_select;
    sysmode_draw_statusbar(*g_disp);
    g_disp->fullUpdate(false, false);
    g_disp->backupPlane();
}

static void refresh_partial() {
    if (!g_disp) return;
    g_disp->setMode(BB_MODE_1BPP);
    // 擦除旧黑方块，画新黑方块（方块在文字左侧，不覆盖文字）
    draw_bar(g_select_prev, BBEP_WHITE);
    draw_bar(g_select, BBEP_BLACK);

    // 局部刷新范围与目录一致：只刷方块所在行，处理旋转
    int s, e, rot = g_disp->getRotation();
    if (rot == 0) {
        int y0 = bar_y(g_select_prev);
        int y1 = bar_y(g_select);
        s = (y0 < y1 ? y0 : y1);
        e = (y0 < y1 ? y1 : y0) + g_line_h - 1;
    } else {
        int lw = g_disp->width();
        s = lw - bar_x() - bar_w() - 1;
        e = lw - bar_x();
    }
    g_disp->partialUpdate(false, s, e);
    g_select_prev = g_select;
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
    g_select = TXT_SET_RETURN;
    g_select_prev = TXT_SET_RETURN;
}

void reader_txt_set_open() {
    g_select = TXT_SET_RETURN;
    g_select_prev = TXT_SET_RETURN;
    // 进入设置界面时保存一次阅读页码索引
    reader_txt_save_page();
    refresh_full();
}

void reader_txt_set_close() {
    g_select = TXT_SET_RETURN;
    g_select_prev = TXT_SET_RETURN;
}

void reader_txt_set_refresh() {
    if (g_disp) refresh_full();
}

void reader_txt_set_select_prev() {
    g_select_prev = g_select;
    g_select = (g_select - 1 + TXT_SET_COUNT) % TXT_SET_COUNT;
    refresh_partial();
}

void reader_txt_set_select_next() {
    g_select_prev = g_select;
    g_select = (g_select + 1) % TXT_SET_COUNT;
    refresh_partial();
}

TxtSetAction reader_txt_set_enter() {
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
            // TODO: 书签
            Serial.println("txt_set: 书签（未实现）");
            return TXT_SET_NONE;
        case TXT_SET_JUMP:
            // TODO: 跳转
            Serial.println("txt_set: 跳转（未实现）");
            return TXT_SET_NONE;
        case TXT_SET_REBUILD:
            // TODO: 重建索引
            Serial.println("txt_set: 重建索引（未实现）");
            return TXT_SET_NONE;
        default:
            return TXT_SET_NONE;
    }
}

int reader_txt_set_selected() { return g_select; }
