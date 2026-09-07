#include "loading_ui.h"

#include "FastEPD.h"
#include "btn.h"
#include "utf8font.h"

#include <Arduino.h>
#include <math.h>
#include <string.h>

namespace {

FASTEPD* g_disp = nullptr;
unsigned g_depth = 0;
uint32_t g_led_changed_ms = 0;
bool g_led_on = false;
bool g_led_enabled = true;
bool g_led_suppressed = false;
bool g_page_shown = false;
char g_default_name[256] = {};

const char* title_for(LoadingUiKind kind) {
    switch (kind) {
        case LOADING_UI_COVER_INDEX: return "正在生成封面索引";
        case LOADING_UI_IMAGE_CACHE: return "正在生成图片缓存";
        case LOADING_UI_BOOK_INDEX:  return "正在生成索引";
        case LOADING_UI_INDEX_UPGRADE: return "索引升级中";
        case LOADING_UI_GALLERY_INDEX: return "正在生成图库缩略图";
    }
    return "正在加载";
}

const char* basename_of(const char* path) {
    if (!path || !path[0]) return "";
    const char* slash = strrchr(path, '/');
    const char* backslash = strrchr(path, '\\');
    const char* base = slash && backslash
        ? (slash > backslash ? slash : backslash)
        : (slash ? slash : backslash);
    return base ? base + 1 : path;
}

void draw_long_page(LoadingUiKind kind, const char* requested_name) {
    if (!g_disp) return;
    utf8font_select_font(UTF8FONT_BODY);
    FASTEPD& disp = *g_disp;
    const int width = disp.width();
    const int height = disp.height();
    const int cx = width / 2;
    const int cy = height / 2 - 310;

    // Keep the previous interface physically visible.  A fresh transparent
    // 1bpp overlay records only the new black loading artwork, so this is a
    // partial overlay rather than a temporary full-screen loading page.
    disp.setMode(BB_MODE_1BPP);
    disp.begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);

    constexpr int ring_radius = 190;
    constexpr int dot_radius = 42;
    for (int i = 0; i < 3; ++i) {
        const float angle = radians(-90.0f + i * 120.0f);
        const int x = cx + (int)(cosf(angle) * ring_radius);
        const int y = cy + (int)(sinf(angle) * ring_radius);
        disp.fillCircle(x, y, dot_radius, BBEP_BLACK);
        disp.fillCircle(x, y, dot_radius - 4, BBEP_WHITE);
    }
    // The boot mark has a cross in the middle.  Loading uses a plain box.
    disp.drawRect(cx - 78, cy - 55, 156, 110, BBEP_BLACK);
    disp.drawRect(cx - 76, cy - 53, 152, 106, BBEP_BLACK);

    const FontIndexHeader* font = utf8font_header();
    const int font_h = font ? max(1, (int)font->glyph_height) : 80;
    const int frame_x = 120;
    const int frame_y = cy + ring_radius + 150;
    const int frame_w = width - frame_x * 2;
    const int frame_h = font_h * 6;
    disp.drawRect(frame_x, frame_y, frame_w, frame_h, BBEP_BLACK);
    disp.drawRect(frame_x + 2, frame_y + 2, frame_w - 4, frame_h - 4,
                  BBEP_BLACK);

    const char* title = title_for(kind);
    const int title_w = utf8font_measure_text(title);
    utf8font_drawSingleLine_buf(
        title, max(frame_x + 30, cx - title_w / 2), frame_y + font_h,
        frame_x + frame_w - 30, font_h, disp.currentBuffer(), width, height);

    const char* name = requested_name && requested_name[0]
        ? basename_of(requested_name) : basename_of(g_default_name);
    if (kind != LOADING_UI_COVER_INDEX && name[0]) {
        utf8font_drawSentance_buf(name, frame_x + 45, frame_y + font_h * 3,
                                  frame_x + frame_w - 45, font_h,
                                  disp.currentBuffer(), width, height);
    }

    // Put the indicator on top of the previous interface with the old 1bpp
    // partial waveform.  The real destination page later replaces all of it
    // in one 4bpp full update.
    disp.partialUpdate(false, 0, width - 1);

    // Do not clear the panel again.  Discard the 1bpp artwork in RAM and give
    // the eventual page/image renderer a clean 4bpp canvas.
    disp.setMode(BB_MODE_4BPP);
    disp.fillScreen(0x0f);
}

} // namespace

void loading_ui_init(FASTEPD& disp) { g_disp = &disp; }

void loading_ui_set_default_name(const char* name) {
    strncpy(g_default_name, name ? name : "", sizeof(g_default_name) - 1);
    g_default_name[sizeof(g_default_name) - 1] = 0;
}

void loading_ui_begin() {
    if (g_depth++ != 0) return;
    g_page_shown = false;
    g_led_enabled = !g_led_suppressed;
    g_led_on = g_led_enabled;
    g_led_changed_ms = millis();
    if (g_led_enabled) LED_ON;
    else LED_OFF;
}

void loading_ui_suppress_led(bool suppressed) {
    g_led_suppressed = suppressed;
}

void loading_ui_promote(LoadingUiKind kind, const char* name) {
    if (g_depth == 0) loading_ui_begin();
    if (g_page_shown || !g_disp) return;
    g_page_shown = true;
    Serial.printf("loading: long-ui %s%s%s\n", title_for(kind),
                  name && name[0] ? " / " : "",
                  name && name[0] ? basename_of(name) : "");
    draw_long_page(kind, name);
}

void loading_ui_poll() {
    if (g_depth == 0 || !g_led_enabled) return;
    const uint32_t now = millis();
    if ((uint32_t)(now - g_led_changed_ms) < 500U) return;
    g_led_changed_ms = now;
    g_led_on = !g_led_on;
    if (g_led_on) LED_ON;
    else LED_OFF;
}

void loading_ui_end() {
    if (g_depth == 0 || --g_depth != 0) return;
    LED_OFF;
    g_led_on = false;
    g_led_enabled = true;
    g_default_name[0] = 0;
}

bool loading_ui_was_shown() { return g_page_shown; }

bool loading_ui_take_shown() {
    const bool shown = g_page_shown;
    g_page_shown = false;
    return shown;
}
