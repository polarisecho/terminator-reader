#include "app_launcher.h"

#include "FastEPD.h"
#include "btn.h"
#include "sysmode.h"
#include "utf8font.h"
#include "ui_assets.h"
#include "ui_layout.h"

static FASTEPD* g_launcher_disp = nullptr;
static int g_launcher_selected = 0;
static bool g_launcher_first_show = true;

static constexpr int kIconSizeMax = 400;
static constexpr int kItemHeightMax = 440;
static constexpr int kItemGap = 35;
static constexpr int kItemWidth = 1220;
static constexpr int kSelectionLineWidth = 6;

static constexpr const char* kLauncherIconsOc1[APP_LAUNCHER_COUNT] = {
    "bookshelf.bmp", "gallery.bmp", "folder.bmp",
};
static constexpr const char* kLauncherIconsTc2[APP_LAUNCHER_COUNT] = {
    "bookshelf_s.bmp", "gallery_s.bmp", "folder_s.bmp",
};

static const char* const kLauncherLabels[APP_LAUNCHER_COUNT] = {
    "阅读器",
    "图库",
    "文件夹",
    "传书与同步",
    "设置",
};

static int launcher_item_height(FASTEPD& disp) {
    const UiLayout ui = ui_layout(disp.width(), disp.height());
    // Keep a footer row plus breathing room on the shorter logical side.
    const int gap = ui.px(kItemGap);
    const int available = max(1, disp.height() - ui.px(220) -
                                  (APP_LAUNCHER_COUNT - 1) * gap);
    return min(ui.px(kItemHeightMax),
               max(120, available / APP_LAUNCHER_COUNT));
}

static int launcher_icon_size(FASTEPD& disp) {
    const UiLayout ui = ui_layout(disp.width(), disp.height());
    return min(ui.px(kIconSizeMax),
               max(80, launcher_item_height(disp) - ui.px(40)));
}

static int launcher_item_x(FASTEPD& disp) {
    const UiLayout ui = ui_layout(disp.width(), disp.height());
    return (disp.width() - ui.px(kItemWidth)) / 2;
}

static int launcher_first_y(FASTEPD& disp) {
    const UiLayout ui = ui_layout(disp.width(), disp.height());
    const int total_h = APP_LAUNCHER_COUNT * launcher_item_height(disp) +
                        (APP_LAUNCHER_COUNT - 1) * ui.px(kItemGap);
    return (disp.height() - total_h) / 2;
}

static int launcher_item_y(FASTEPD& disp, int item) {
    return launcher_first_y(disp) +
           item * (launcher_item_height(disp) +
                   ui_layout(disp.width(), disp.height()).px(kItemGap));
}

static void draw_selection_frame(FASTEPD& disp, int item, uint8_t color) {
    const int x = launcher_item_x(disp);
    const int y = launcher_item_y(disp, item);
    const int item_h = launcher_item_height(disp);
    const UiLayout ui = ui_layout(disp.width(), disp.height());
    const int item_w = ui.px(kItemWidth);
    const int selection_width = max(3, ui.px(kSelectionLineWidth));
    for (int inset = 0; inset < selection_width; ++inset) {
        disp.drawRect(x + inset, y + inset,
                      item_w - inset * 2, item_h - inset * 2,
                      color);
    }
    if (color == BBEP_WHITE)
        disp.seed1bppPreviousBlackFrameMask(
            x, y, item_w, item_h, selection_width);
}

static void refresh_selection(int previous, int current) {
    if (!g_launcher_disp || previous == current) return;
    FASTEPD& disp = *g_launcher_disp;
    t2_btn_capture_begin();
    disp.setMode(BB_MODE_1BPP);
    draw_selection_frame(disp, previous, BBEP_WHITE);
    draw_selection_frame(disp, current, BBEP_BLACK);

    const int x = launcher_item_x(disp);
    int start;
    int end;
    const int rotation = disp.getRotation();
    if (rotation == 90 || rotation == 270) {
        start = disp.width() - x -
                ui_layout(disp.width(), disp.height()).px(kItemWidth) - 1;
        end = disp.width() - x;
    } else {
        const int previous_y = launcher_item_y(disp, previous);
        const int current_y = launcher_item_y(disp, current);
        // The cleanup mask extends one pixel above and below the erased frame.
        start = min(previous_y, current_y) - 1;
        end = max(previous_y, current_y) + launcher_item_height(disp);
    }
    // Keep the partial-update clip one pixel beyond every changed mask pixel.
    --start;
    ++end;
    start = max(0, start);
    end = min(disp.height() - 1, end);
    disp.partialUpdate(false, start, end);
    t2_btn_capture_end();
}

static uint32_t bmp_u32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static const char* const* launcher_icon_names(int width, int height) {
    if (width == 2070 && height == 2760) return kLauncherIconsOc1;
    if (width == 1404 && height == 1872) return kLauncherIconsTc2;
    return nullptr;
}

static const uint8_t* launcher_icon_pixels(const char* name, uint32_t size, size_t stride) {
    constexpr size_t kMinOffset = 14 + 40 + 16 * 4;
    const UiAsset asset = ui_asset_find(name);
    const uint8_t* bmp = asset.data;
    if (!bmp || asset.size < kMinOffset || bmp[0] != 'B' || bmp[1] != 'M' ||
        bmp_u32(bmp + 14) != 40 || bmp_u32(bmp + 18) != size ||
        bmp_u32(bmp + 22) != size || bmp[26] != 1 || bmp[27] != 0 ||
        bmp[28] != 4 || bmp[29] != 0 || bmp_u32(bmp + 30) != 0) return nullptr;

    const size_t offset = bmp_u32(bmp + 10);
    if (offset < kMinOffset || offset > asset.size ||
        asset.size - offset < stride * size) return nullptr;
    return bmp + offset;
}

static void draw_launcher_icon(FASTEPD& disp, const uint8_t* pixels, int size,
                               size_t stride, int x, int y) {
    for (int row = 0; row < size; ++row) {
        const uint8_t* src = pixels + (size - 1 - row) * stride;
        for (int col = 0; col < size; ++col) {
            const uint8_t packed = src[col / 2];
            // The generated BMP palette indexes match the panel's gray levels.
            const uint8_t gray = (col & 1) ? (packed & 15) : (packed >> 4);
            if (gray != 15) disp.drawPixelFast(x + col, y + row, gray);
        }
    }
}

static bool draw_launcher() {
    if (!g_launcher_disp) return false;

    FASTEPD& disp = *g_launcher_disp;
    const int screen_w = disp.width();
    const int screen_h = disp.height();
    const int icon_size = launcher_icon_size(disp);
    const size_t icon_stride = (icon_size + 7) / 8 * 4;
    const auto* icon_names = launcher_icon_names(screen_w, screen_h);
    const uint8_t* icons[APP_LAUNCHER_COUNT] = {};
    bool use_grayscale = false;
    if (icon_names) {
        for (int i = 0; i < APP_LAUNCHER_COUNT; ++i) {
            if (!icon_names[i]) continue;
            icons[i] = launcher_icon_pixels(icon_names[i], icon_size, icon_stride);
            use_grayscale |= icons[i] != nullptr;
        }
    }
    disp.setMode(use_grayscale ? BB_MODE_4BPP : BB_MODE_1BPP);
    disp.fillScreen(use_grayscale ? 15 : BBEP_WHITE);

    const int item_x = launcher_item_x(disp);
    const int first_y = launcher_first_y(disp);
    const int item_h = launcher_item_height(disp);
    const int padding = (item_h - icon_size) / 2;
    const UiLayout ui = ui_layout(disp.width(), disp.height());
    const FontIndexHeader* font = utf8font_header();
    const int font_h = font ? font->glyph_height : 100;

    for (int i = 0; i < APP_LAUNCHER_COUNT; ++i) {
        const int y = first_y + i * (item_h + ui.px(kItemGap));
        const bool selected = i == g_launcher_selected;

        if (selected) {
            // Only the selected item owns the outer frame. Stack several
            // outlines so it remains obvious on the e-paper panel.
            draw_selection_frame(disp, i, BBEP_BLACK);
        }

        const int icon_x = item_x + padding;
        const int icon_y = y + padding;
        if (icons[i])
            draw_launcher_icon(disp, icons[i], icon_size, icon_stride, icon_x, icon_y);
        else
            disp.drawRect(icon_x, icon_y, icon_size, icon_size, BBEP_BLACK);

        const int text_x = icon_x + icon_size + ui.px(90);
        const int text_y = y + (item_h - font_h) / 2;
        utf8font_drawSentance_buf(kLauncherLabels[i], text_x, text_y,
                                  item_x + ui_layout(disp.width(), disp.height()).px(kItemWidth - 40), font_h,
                                  disp.currentBuffer(), screen_w, screen_h);
        t2_btn_capture_poll();
    }

    // Footer values are sampled only while this page is rendered.
    const int footer_y = screen_h - utf8font_footer_height(font_h) - 2;
    const int battery_mv = sysmode_read_battery_mv();
    char battery[16];
    char time_text[32];
    sysmode_format_footer_battery(battery, sizeof(battery), battery_mv);
    if (sysmode_rtc_needs_sync())
        snprintf(time_text, sizeof(time_text), "时间无效，请联网同步");
    else
        sysmode_format_rtc_time(time_text, sizeof(time_text));
    const bool footer_warning =
        sysmode_begin_footer_warning(disp, footer_y, battery_mv);
    sysmode_draw_footer_text(disp, footer_warning, battery, 5, footer_y,
                             screen_w - 5, font_h);
    const int time_w = utf8font_measure_footer_text(time_text);
    sysmode_draw_footer_text(disp, footer_warning, time_text,
                             screen_w - time_w - 5, footer_y,
                             screen_w - 5, font_h);
    return use_grayscale;
}

void app_launcher_init(FASTEPD& disp) {
    g_launcher_disp = &disp;
    g_launcher_selected = APP_LAUNCHER_READER;
    g_launcher_first_show = true;
}

void app_launcher_show() {
    if (!g_launcher_disp) return;
    t2_btn_capture_begin();
    if (g_launcher_first_show) {
        // CLEAR_FAST below replaces the boot image; no separate white drive is
        // needed before composing the launcher framebuffer.
        g_launcher_first_show = false;
    }
    const bool used_grayscale = draw_launcher();
    g_launcher_disp->fullUpdate(CLEAR_FAST, false);
    if (used_grayscale) {
        // The frame is already visible. Seed it into both 1bpp planes so
        // navigation only updates the old and new frames over the gray page.
        g_launcher_disp->begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);
        draw_selection_frame(*g_launcher_disp, g_launcher_selected, BBEP_BLACK);
    }
    g_launcher_disp->backupPlane();
    t2_btn_capture_end();
}

void app_launcher_select_prev() {
    const int previous = g_launcher_selected;
    g_launcher_selected =
        (g_launcher_selected + APP_LAUNCHER_COUNT - 1) % APP_LAUNCHER_COUNT;
    refresh_selection(previous, g_launcher_selected);
}

void app_launcher_select_next() {
    const int previous = g_launcher_selected;
    g_launcher_selected = (g_launcher_selected + 1) % APP_LAUNCHER_COUNT;
    refresh_selection(previous, g_launcher_selected);
}

void app_launcher_move_selection(int delta) {
    if (delta == 0) return;
    const int previous = g_launcher_selected;
    g_launcher_selected =
        ((g_launcher_selected + delta) % APP_LAUNCHER_COUNT +
         APP_LAUNCHER_COUNT) % APP_LAUNCHER_COUNT;
    refresh_selection(previous, g_launcher_selected);
}

AppLauncherItem app_launcher_selected() {
    return (AppLauncherItem)g_launcher_selected;
}
