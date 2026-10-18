#include "loading_ui.h"

#include "FastEPD.h"
#include "btn.h"
#include "utf8font.h"
#include "ui_text.h"
#include "ui_layout.h"

#include <Arduino.h>
#include <math.h>
#include <string.h>

namespace {

FASTEPD* g_disp = nullptr;
unsigned g_depth = 0;
uint32_t g_led_changed_ms = 0;
uint32_t g_power_service_ms = 0;
bool g_led_on = false;
bool g_led_enabled = true;
bool g_led_suppressed = false;
bool g_page_shown = false;
uint32_t g_overlay_elapsed_ms = 0;
char g_default_name[256] = {};

const char* title_for(LoadingUiKind kind) {
    switch (kind) {
        case LOADING_UI_COVER_INDEX: return "正在生成封面索引";
        case LOADING_UI_IMAGE_CACHE: return "正在生成图片缓存";
        case LOADING_UI_BOOK_INDEX:  return "正在生成索引";
        case LOADING_UI_INDEX_UPGRADE: return "索引升级中";
        case LOADING_UI_GALLERY_INDEX: return "正在生成图库缩略图";
        case LOADING_UI_READING_SYNC: return "正在同步阅读记录";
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
    const UiLayout ui = ui_layout(width, height);
    const int cx = width / 2;
    const int cy = height / 2;

    // First draw an ink mask. Its pixels are then contrasted with the last
    // physically displayed page, which survives framebuffer mode switches.
    disp.begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);

    const int ring_radius = ui.px(600);
    const int dot_radius = max(1, ui.px(50));
    const int stroke = max(2, ui.px(4));
    int top_circle_y = height;
    for (int i = 0; i < 3; ++i) {
        // Same tilted equilateral arrangement as the boot mark, without +.
        const float angle = radians(10.0f + i * 120.0f);
        const int x = cx + (int)(cosf(angle) * ring_radius);
        const int y = cy + (int)(sinf(angle) * ring_radius);
        top_circle_y = min(top_circle_y, y);
        disp.fillCircle(x, y, dot_radius, BBEP_BLACK);
        disp.fillCircle(x, y, dot_radius - stroke, BBEP_WHITE);
    }

    const FontIndexHeader* font = utf8font_header();
    const int font_h = font ? max(1, (int)font->glyph_height) : 80;
    utf8font_select_font(UTF8FONT_HEADING);
    const FontIndexHeader* heading = utf8font_header();
    const int heading_h = heading ? max(1, (int)heading->glyph_height) : font_h;
    const int title_y = top_circle_y + dot_radius + max(heading_h / 2, ui.px(80));
    const char* title = title_for(kind);
    const int title_w = utf8font_measure_text(title);
    utf8font_drawSingleLine_buf(
        title, max(ui.px(120), cx - title_w / 2), title_y,
        width - ui.px(120), heading_h, disp.currentBuffer(), width, height);
    utf8font_select_font(UTF8FONT_BODY);

    const char* name = requested_name && requested_name[0]
        ? basename_of(requested_name) : basename_of(g_default_name);
    if (kind != LOADING_UI_COVER_INDEX && name[0]) {
        const int half_width = ring_radius - dot_radius - ui.px(35);
        const int name_y = title_y + heading_h + max(16, ui.px(30));
        const int name_bottom = min(cy + ring_radius * 2 / 3,
                                    name_y + font_h * 3);
        ui_draw_wrapped_text(name, cx - half_width, name_y,
                             cx + half_width, name_bottom, font_h,
                             disp.currentBuffer(), width, height);
    }

    // Dark underlying pixels receive white ink; light ones receive black.
    // Ring interiors and all whitespace remain transparent.
    disp.apply1bppContrastMask();
    const int rotation = disp.getRotation();
    disp.partialUpdate(false, 0,
        (rotation == 90 || rotation == 270 ? width : height) - 1);

    // Do not clear the panel again.  Discard the 1bpp artwork in RAM and give
    // the eventual page/image renderer a clean 4bpp canvas.
    disp.setMode(BB_MODE_4BPP);
    disp.fillScreen(0x0f);
}

} // namespace

void loading_ui_init(FASTEPD& disp) {
    g_disp = &disp;
    if (!disp.enableVisibleTracking())
        Serial.println("loading: brightness-map allocation failed");
}

void loading_ui_set_default_name(const char* name) {
    strncpy(g_default_name, name ? name : "", sizeof(g_default_name) - 1);
    g_default_name[sizeof(g_default_name) - 1] = 0;
}

void loading_ui_begin() {
    if (g_depth++ != 0) return;
    g_page_shown = false;
    g_overlay_elapsed_ms = 0;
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
    const uint32_t started = millis();
    draw_long_page(kind, name);
    g_overlay_elapsed_ms += (uint32_t)(millis() - started);
}

void loading_ui_poll() {
    const bool power_pending = g_disp && g_disp->powerTransitionPending();
    if (g_depth == 0 && !power_pending) return;
    const uint32_t now = millis();
    // Deferred SD writes and decoding run outside loop(), which normally
    // completes the asynchronous panel shutdown. Keep that service moving.
    if (power_pending && (uint32_t)(now - g_power_service_ms) >= 5U) {
        g_disp->servicePower();
        g_power_service_ms = now;
    }
    if (g_depth == 0) return;
    if (!g_led_enabled) return;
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
uint32_t loading_ui_overlay_ms() { return g_overlay_elapsed_ms; }

bool loading_ui_take_shown() {
    const bool shown = g_page_shown;
    g_page_shown = false;
    return shown;
}
