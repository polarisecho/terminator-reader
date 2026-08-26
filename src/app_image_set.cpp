#include "app_image_set.h"

#include "FastEPD.h"
#include "btn.h"
#include "img.h"
#include "loading_ui.h"
#include "utf8font.h"
#include "ui_layout.h"

#include <Arduino.h>
#include <Preferences.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

namespace {

enum View : uint8_t {
    VIEW_MAIN, VIEW_ANGLE, VIEW_GRAY, VIEW_SIZE, VIEW_DELETE
};

FASTEPD* g_disp = nullptr;
Preferences g_prefs;
bool g_prefs_ready = false;
int g_x = 0, g_y = 0, g_right = 0, g_line_h = 100;
int g_selected = 0, g_previous = 0, g_parent_selected = 0;
View g_view = VIEW_MAIN;
char g_path[544] = {};
int g_angle = 0;
bool g_linear = false;
bool g_fullscreen = true;
bool g_allow_delete = false;
bool g_changed = false;
bool g_cache_cleared = false;

int kPreviewW = 500;
int kPreviewH = 500 * 4 / 3;
int kPreviewFrame = 3;
int kMenuFirstRow = 11;
int kPanelBarOffset = 1170;
int kMainTextRight = 1050;
int kConnectorStart = 850;
int kConnectorWidth = 300;
int kPanelTextOffset = 1250;
UiLayout g_ui = {2070};

void configure_layout() {
    g_ui = ui_layout(g_disp->width(), g_disp->height());
    kPreviewW = g_ui.px(500);
    kPreviewH = kPreviewW * 4 / 3;
    kPreviewFrame = max(2, g_ui.px(3));
    kMenuFirstRow = g_ui.compact() ? 8 : 11;
    kPanelBarOffset = g_ui.px(1170);
    kMainTextRight = g_ui.px(1050);
    kConnectorStart = g_ui.px(850);
    kConnectorWidth = g_ui.px(300);
    kPanelTextOffset = g_ui.px(1250);
}

int preview_x() { return g_x; }
int preview_y() { return g_y + g_line_h + g_ui.px(20); }

uint32_t path_hash(const char* path) {
    uint32_t hash = 2166136261U;
    for (const uint8_t* p = reinterpret_cast<const uint8_t*>(path); *p; ++p)
        hash = (hash ^ *p) * 16777619U;
    return hash;
}

void pref_key(const char* path, char out[12]) {
    snprintf(out, 12, "i%08lx", (unsigned long)path_hash(path));
}

bool load_override(const char* path, int* angle, bool* linear,
                   bool* fullscreen) {
    if (!g_prefs_ready || !path || !path[0]) return false;
    char key[12]; pref_key(path, key);
    const uint8_t packed = g_prefs.getUChar(key, 0);
    if ((packed & 0x80) == 0) return false;
    if (angle) *angle = (packed & 0x03) * 90;
    if (linear) *linear = (packed & 0x04) != 0;
    // 0x40 marks records written after the size option was introduced.
    // Older overrides inherit the caller's default (full screen).
    if (fullscreen && (packed & 0x40)) *fullscreen = (packed & 0x08) != 0;
    return true;
}

void save_override() {
    if (!g_prefs_ready) return;
    char key[12]; pref_key(g_path, key);
    const uint8_t packed = 0x80 | 0x40 | ((g_angle / 90) & 0x03) |
                           (g_linear ? 0x04 : 0) |
                           (g_fullscreen ? 0x08 : 0);
    g_prefs.putUChar(key, packed);
}

bool panel() { return g_view != VIEW_MAIN; }
int count() {
    if (g_view == VIEW_MAIN) return 6;
    if (g_view == VIEW_ANGLE) return 4;
    return 2;
}
int bar_w() { return g_line_h * 3 / 5; }
int bar_x() {
    return panel() ? g_x + kPanelBarOffset
                   : g_x - bar_w() - g_ui.px(12);
}
int row_y(int item) {
    if (panel())
        return g_y + (kMenuFirstRow + g_parent_selected + item) * g_line_h;
    return g_y + (kMenuFirstRow + item) * g_line_h;
}

const char* label(int item, char* out, size_t out_size) {
    if (g_view == VIEW_MAIN) {
        if (item == 0) return "返回";
        if (item == 1) { snprintf(out, out_size, "角度  [%d°]", g_angle); return out; }
        if (item == 2) return g_linear ? "色阶  [线性]" : "色阶  [非线性色阶1]";
        if (item == 3) return g_fullscreen ? "大小  [全屏]" : "大小  [原大小]";
        if (item == 4) return g_cache_cleared ? "清除缓存  [已清除]" : "清除缓存";
        return g_allow_delete ? "删除" : "删除  [内嵌图片不可用]";
    }
    if (g_view == VIEW_ANGLE) {
        snprintf(out, out_size, "[%c] %d°", item == g_angle / 90 ? 'x' : ' ', item * 90);
        return out;
    }
    if (g_view == VIEW_GRAY) {
        static const char* const names[] = {"线性", "非线性色阶1"};
        const int selected = g_linear ? 0 : 1;
        snprintf(out, out_size, "[%c] %s", item == selected ? 'x' : ' ', names[item]);
        return out;
    }
    if (g_view == VIEW_SIZE) {
        static const char* const names[] = {"原大小", "全屏"};
        const int selected = g_fullscreen ? 1 : 0;
        snprintf(out, out_size, "[%c] %s", item == selected ? 'x' : ' ', names[item]);
        return out;
    }
    return item == 0 ? "取消" : "确定删除";
}

void draw_bar(int item, uint8_t color) {
    const int x = bar_x(), y = row_y(item);
    g_disp->fillRect(x, y, bar_w(), bar_w(), color);
    g_disp->fillRect(x + 3, y + 3, bar_w() - 6, bar_w() - 6, BBEP_WHITE);
    if (color == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(
            x, y, bar_w(), bar_w(), 3);
}

void draw_preview_x() {
    const int x = preview_x(), y = preview_y();
    for (int d = -3; d <= 3; ++d) {
        g_disp->drawLine(x + g_ui.px(20), y + g_ui.px(20) + d,
                         x + kPreviewW - g_ui.px(21), y + kPreviewH - g_ui.px(21) + d,
                         BBEP_BLACK);
        g_disp->drawLine(x + kPreviewW - g_ui.px(21), y + g_ui.px(20) + d,
                         x + g_ui.px(20), y + kPreviewH - g_ui.px(21) + d,
                         BBEP_BLACK);
    }
}

void configure_preview() {
    img_set_cache_variant("gallery-large");
    img_set_rotation(g_angle);
    img_set_force_linear_gray(g_linear);
    // The preview always fills its own frame. The original/full-screen choice
    // applies to the opened image, not to this fixed 3:4 settings preview.
    img_set_force_fullscreen(true);
    img_set_target_rect(preview_x() + kPreviewFrame,
                        preview_y() + kPreviewFrame,
                        kPreviewW - 2 * kPreviewFrame,
                        kPreviewH - 2 * kPreviewFrame);
}

bool preview_needs_cache() {
    configure_preview();
    const bool needs = !img_cache_ready(g_path);
    img_clear_target_rect();
    img_set_cache_variant(nullptr);
    img_set_force_linear_gray(false);
    return needs;
}

void draw_preview() {
    configure_preview();
    const char* ext = strrchr(g_path, '.');
    const bool ok = ext && strcasecmp(ext, ".png") == 0
        ? img_show_png_cached(*g_disp, g_path)
        : img_show_jpg_cached(*g_disp, g_path);
    img_clear_target_rect();
    img_set_cache_variant(nullptr);
    img_set_force_linear_gray(false);
    if (!ok) draw_preview_x();
    for (int i = 0; i < kPreviewFrame; ++i)
        g_disp->drawRect(preview_x() + i, preview_y() + i,
                         kPreviewW - i * 2, kPreviewH - i * 2, BBEP_BLACK);
}

void draw_screen() {
    g_disp->setMode(BB_MODE_4BPP);
    g_disp->fillScreen(0x0f);
    utf8font_drawSingleLine_buf("图片设置", g_x, g_y, g_right, g_line_h,
                                g_disp->currentBuffer(), g_disp->width(),
                                g_disp->height());
    char text[160];
    const View saved = g_view;
    if (panel()) g_view = VIEW_MAIN;
    draw_preview();
    for (int i = 0; i < 6; ++i)
        utf8font_drawSingleLine_buf(label(i, text, sizeof(text)), g_x,
                                    row_y(i), g_x + kMainTextRight, g_line_h,
                                    g_disp->currentBuffer(), g_disp->width(),
                                    g_disp->height());
    g_view = saved;
    if (panel()) {
        const int connector_y = row_y(0) + g_ui.px(35);
        g_disp->fillRect(g_x + kConnectorStart, connector_y,
                         kConnectorWidth, max(2, g_ui.px(4)), BBEP_BLACK);
        for (int i = 0; i < count(); ++i)
            utf8font_drawSingleLine_buf(label(i, text, sizeof(text)),
                                        g_x + kPanelTextOffset, row_y(i), g_right,
                                        g_line_h, g_disp->currentBuffer(),
                                        g_disp->width(), g_disp->height());
    }
}

void refresh_full() {
    t2_btn_capture_begin();
    loading_ui_begin();
    if (preview_needs_cache())
        loading_ui_promote(LOADING_UI_IMAGE_CACHE, g_path);
    draw_screen();
    const bool overlay = loading_ui_take_shown();
    // The selection bar below is the final refresh and closes the rails.
    g_disp->fullUpdate(overlay ? CLEAR_SLOW : CLEAR_FAST, true);
    g_disp->backupPlane();
    loading_ui_end();
    g_disp->begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);
    draw_bar(g_selected, BBEP_BLACK);
    const int x = bar_x();
    int start = 0, end = g_disp->height() - 1;
    if (g_disp->getRotation() == 90 || g_disp->getRotation() == 270) {
        start = g_disp->width() - x - bar_w() - 1;
        end = g_disp->width() - x;
    }
    g_disp->partialUpdate(false, max(0, start - 1),
                          min(g_disp->height() - 1, end + 1));
    t2_btn_capture_end();
    g_previous = g_selected;
}

void refresh_selection() {
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    draw_bar(g_previous, BBEP_WHITE);
    draw_bar(g_selected, BBEP_BLACK);
    const int x = bar_x();
    int start = 0, end = g_disp->height() - 1;
    if (g_disp->getRotation() == 90 || g_disp->getRotation() == 270) {
        start = g_disp->width() - x - bar_w() - 1;
        end = g_disp->width() - x;
    }
    g_disp->partialUpdate(false, max(0, start - 1),
                          min(g_disp->height() - 1, end + 1));
    t2_btn_capture_end();
    g_previous = g_selected;
}

void open_panel(View view, int selected) {
    g_parent_selected = g_selected;
    g_view = view;
    g_selected = g_previous = selected;
    refresh_full();
}

void close_panel() {
    g_view = VIEW_MAIN;
    g_selected = g_previous = g_parent_selected;
    refresh_full();
}

} // namespace

void image_set_init(FASTEPD& disp, int x, int y, int right, int line_height) {
    g_disp = &disp; g_x = x; g_y = y; g_right = right; g_line_h = line_height;
    configure_layout();
    g_prefs_ready = g_prefs.begin("image-set", false);
}

void image_set_apply(const char* path, int default_angle,
                     bool default_linear_gray, bool default_fullscreen,
                     bool floyd_steinberg) {
    int angle = default_angle;
    bool linear = default_linear_gray;
    bool fullscreen = default_fullscreen;
    load_override(path, &angle, &linear, &fullscreen);
    img_set_rotation(angle);
    img_set_force_linear_gray(linear);
    img_set_force_fullscreen(fullscreen);
    img_set_floyd_steinberg(floyd_steinberg);
}

void image_set_store_angle(const char* path, int angle,
                           bool default_linear_gray,
                           bool default_fullscreen) {
    if (!g_prefs_ready || !path || !path[0]) return;
    bool linear = default_linear_gray;
    bool fullscreen = default_fullscreen;
    int ignored_angle = 0;
    load_override(path, &ignored_angle, &linear, &fullscreen);
    angle %= 360;
    if (angle < 0) angle += 360;
    char key[12]; pref_key(path, key);
    const uint8_t packed = 0x80 | 0x40 | ((angle / 90) & 0x03) |
                           (linear ? 0x04 : 0) |
                           (fullscreen ? 0x08 : 0);
    g_prefs.putUChar(key, packed);
    Serial.printf("image-set: quick angle=%d %s\n", angle, path);
}

bool image_set_open(const char* path, int default_angle,
                    bool default_linear_gray, bool default_fullscreen,
                    bool allow_delete) {
    if (!g_disp || !path || !path[0]) return false;
    strncpy(g_path, path, sizeof(g_path) - 1);
    g_path[sizeof(g_path) - 1] = 0;
    g_angle = default_angle;
    g_linear = default_linear_gray;
    g_fullscreen = default_fullscreen;
    load_override(path, &g_angle, &g_linear, &g_fullscreen);
    g_allow_delete = allow_delete;
    g_changed = g_cache_cleared = false;
    g_view = VIEW_MAIN;
    g_selected = g_previous = 0;
    refresh_full();
    return true;
}

void image_set_close() { g_path[0] = 0; }

ImageSetResult image_set_move(int delta) {
    if (!delta) return IMAGE_SET_STAY;
    g_previous = g_selected;
    g_selected = ((g_selected + delta) % count() + count()) % count();
    refresh_selection();
    return IMAGE_SET_STAY;
}

ImageSetResult image_set_enter() {
    if (g_view == VIEW_ANGLE) {
        g_angle = g_selected * 90; save_override(); img_clear_caches(g_path);
        g_changed = true; close_panel(); return IMAGE_SET_STAY;
    }
    if (g_view == VIEW_GRAY) {
        g_linear = g_selected == 0; save_override(); img_clear_caches(g_path);
        g_changed = true; close_panel(); return IMAGE_SET_STAY;
    }
    if (g_view == VIEW_SIZE) {
        g_fullscreen = g_selected == 1; save_override(); img_clear_caches(g_path);
        g_changed = true; close_panel(); return IMAGE_SET_STAY;
    }
    if (g_view == VIEW_DELETE) {
        if (g_selected == 0) { close_panel(); return IMAGE_SET_STAY; }
        img_clear_caches(g_path);
        const bool deleted = g_allow_delete && remove(g_path) == 0;
        Serial.printf("image-set: delete status=%d %s\n", deleted ? 1 : 0,
                      g_path);
        return deleted ? IMAGE_SET_DELETED : IMAGE_SET_STAY;
    }
    if (g_selected == 0) return g_changed ? IMAGE_SET_CHANGED : IMAGE_SET_CLOSE;
    if (g_selected == 1) { open_panel(VIEW_ANGLE, g_angle / 90); return IMAGE_SET_STAY; }
    if (g_selected == 2) { open_panel(VIEW_GRAY, g_linear ? 0 : 1); return IMAGE_SET_STAY; }
    if (g_selected == 3) { open_panel(VIEW_SIZE, g_fullscreen ? 1 : 0); return IMAGE_SET_STAY; }
    if (g_selected == 4) {
        img_clear_caches(g_path); g_cache_cleared = g_changed = true;
        refresh_full(); return IMAGE_SET_STAY;
    }
    if (g_allow_delete) open_panel(VIEW_DELETE, 0);
    return IMAGE_SET_STAY;
}

ImageSetResult image_set_back() {
    if (panel()) { close_panel(); return IMAGE_SET_STAY; }
    return g_changed ? IMAGE_SET_CHANGED : IMAGE_SET_CLOSE;
}
