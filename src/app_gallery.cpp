#include "app_gallery.h"

#include "app_settings.h"
#include "app_image_set.h"
#include "app_reader.h"
#include "btn.h"
#include "FastEPD.h"
#include "img.h"
#include "loading_ui.h"
#include "sysmode.h"
#include "utf8font.h"
#include "ui_layout.h"

#include <Arduino.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace {

struct GalleryEntry {
    char path[544];
    char name[256];
    uint64_t size;
    int64_t modified;
    bool directory;
};

FASTEPD* g_disp = nullptr;
GalleryEntry* g_entries = nullptr;
int g_count = 0, g_capacity = 0;
int g_selected = 0; // 0=return, 1..count=entry
int g_page = 0;
char g_path[544] = "/sdcard/img";

int kHeaderY = 45;
int kBackY = 150;
int kBackH = 100;
int kGridY = 310;
int kFooterH = 102;
int kFrame = 3;
int kSelectionPad = 8;
int kSelectionWidth = 5;
UiLayout g_ui = {2070};

void configure_layout() {
    g_ui = ui_layout(g_disp->width(), g_disp->height());
    kHeaderY = g_ui.px(45);
    kBackY = max(g_ui.px(150), kHeaderY + 100);
    kBackH = 100;
    kGridY = max(g_ui.px(310), kBackY + kBackH + g_ui.px(30));
    kFooterH = max(100, g_ui.px(102));
    kFrame = max(2, g_ui.px(3));
    kSelectionPad = max(5, g_ui.px(8));
    kSelectionWidth = max(3, g_ui.px(5));
}

int screen_w() { return g_disp->width(); }
int screen_h() { return g_disp->height(); }
int mode() { return app_settings_gallery_display_type(); }
bool thumbnail_mode() { return mode() != 0; }
int columns() {
    if (!g_ui.compact()) return mode() == 1 ? 10 : 4;
    return mode() == 1 ? 6 : 3;
}
int rows() { return mode() == 1 ? 4 : 2; }
int per_page() {
    if (thumbnail_mode()) return columns() * rows();
    return max(1, (screen_h() - kGridY - kFooterH) / 100);
}
constexpr int kMinColumnGap = 12;
int thumb_w() {
    const int cols = columns();
    const int available = screen_w() - (cols + 1) * kMinColumnGap;
    return min(g_ui.px(mode() == 1 ? 220 : 500), available / cols);
}
int thumb_h() { return thumb_w() * 4 / 3; }
int title_h() {
    if (!g_ui.compact()) return mode() == 1 ? 70 : 92;
    return mode() == 1 ? 90 : 100;
}
int col_gap() {
    return max(kMinColumnGap, (screen_w() - columns() * thumb_w()) / (columns() + 1));
}
int row_step() {
    const int available = screen_h() - kGridY - kFooterH;
    return max(thumb_h() + title_h() + 10, available / rows());
}
int card_x(int visible) {
    return col_gap() + (visible % columns()) * (thumb_w() + col_gap());
}
int card_y(int visible) {
    return kGridY + (visible / columns()) * row_step();
}
int total_pages() { return max(1, (g_count + per_page() - 1) / per_page()); }

bool supported_image(const char* name) {
    const char* ext = name ? strrchr(name, '.') : nullptr;
    return ext && (strcasecmp(ext, ".jpg") == 0 ||
                   strcasecmp(ext, ".jpeg") == 0 ||
                   strcasecmp(ext, ".png") == 0);
}

bool grow_entries() {
    const int next = g_capacity ? g_capacity * 2 : 32;
    GalleryEntry* grown = static_cast<GalleryEntry*>(
        ps_malloc((size_t)next * sizeof(GalleryEntry)));
    if (!grown) return false;
    if (g_entries && g_count)
        memcpy(grown, g_entries, (size_t)g_count * sizeof(GalleryEntry));
    free(g_entries);
    g_entries = grown;
    g_capacity = next;
    return true;
}

int compare_entries(const void* a, const void* b) {
    const GalleryEntry* lhs = static_cast<const GalleryEntry*>(a);
    const GalleryEntry* rhs = static_cast<const GalleryEntry*>(b);
    if (lhs->directory != rhs->directory) return lhs->directory ? -1 : 1;
    if (lhs->modified != rhs->modified)
        return lhs->modified < rhs->modified ? 1 : -1;
    return strcasecmp(lhs->name, rhs->name);
}

bool scan_current() {
    g_count = 0;
    DIR* dir = opendir(g_path);
    if (!dir) return false;
    for (dirent* item = readdir(dir); item; item = readdir(dir)) {
        if (item->d_name[0] == '.') continue;
        char full[544];
        const int n = snprintf(full, sizeof(full), "%s/%s", g_path,
                               item->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st = {};
        if (stat(full, &st) != 0) continue;
        const bool directory = S_ISDIR(st.st_mode);
        if (!directory && (!S_ISREG(st.st_mode) ||
                           !supported_image(item->d_name))) continue;
        if (g_count == g_capacity && !grow_entries()) break;
        GalleryEntry& entry = g_entries[g_count++];
        memset(&entry, 0, sizeof(entry));
        strncpy(entry.path, full, sizeof(entry.path) - 1);
        strncpy(entry.name, item->d_name, sizeof(entry.name) - 1);
        entry.size = directory ? 0 : (uint64_t)st.st_size;
        entry.modified = (int64_t)st.st_mtime;
        entry.directory = directory;
        loading_ui_poll();
    }
    closedir(dir);
    if (g_count > 1)
        qsort(g_entries, g_count, sizeof(GalleryEntry), compare_entries);
    if (g_selected > g_count) g_selected = g_count;
    g_page = g_selected == 0 ? 0 : (g_selected - 1) / per_page();
    return true;
}

void fit_ellipsis(const char* source, char* out, size_t out_size,
                  int max_width) {
    if (!out || !out_size) return;
    out[0] = 0;
    if (!source || max_width <= 0) return;
    if (utf8font_measure_text(source) <= max_width) {
        strncpy(out, source, out_size - 1);
        out[out_size - 1] = 0;
        return;
    }
    const int dots_w = utf8font_measure_text("...");
    size_t used = 0;
    int width = 0;
    while (*source && used + 4 < out_size) {
        const uint8_t len = utf8_char_length((uint8_t)*source);
        if (!len) { ++source; continue; }
        int advance = get_glyph_adv_width(decode_utf8_to_codepoint(source, len));
        if (width + advance + dots_w > max_width) break;
        memcpy(out + used, source, len);
        used += len;
        width += advance;
        source += len;
    }
    memcpy(out + used, "...", 4);
}

void draw_footer() {
    const int y = screen_h() - kFooterH;
    const int mv = sysmode_read_battery_mv();
    char battery[16], time_text[16], page[32];
    sysmode_format_footer_battery(battery, sizeof(battery), mv);
    sysmode_format_rtc_time(time_text, sizeof(time_text));
    snprintf(page, sizeof(page), "%d/%d页", g_page + 1, total_pages());
    const bool warning = sysmode_begin_footer_warning(*g_disp, y, mv);
    sysmode_draw_footer_text(*g_disp, warning, battery, 5, y,
                             screen_w() - 5, 100);
    const int page_w = utf8font_measure_footer_text(page);
    sysmode_draw_footer_text(*g_disp, warning, page,
                             (screen_w() - page_w) / 2, y,
                             screen_w() - 5, 100);
    const int time_w = utf8font_measure_footer_text(time_text);
    sysmode_draw_footer_text(*g_disp, warning, time_text,
                             screen_w() - time_w - 5, y,
                             screen_w() - 5, 100);
}

void draw_header() {
    const char* relative = g_path + strlen("/sdcard");
    char path[544], clipped[544], count[32];
    snprintf(path, sizeof(path), "图库 %s", relative);
    snprintf(count, sizeof(count), "%d项", g_count);
    const int count_x = screen_w() - 40 - utf8font_measure_text(count);
    fit_ellipsis(path, clipped, sizeof(clipped), count_x - 30 - 120);
    utf8font_drawSingleLine_buf(clipped, 120, kHeaderY, count_x - 30,
                                100, g_disp->currentBuffer(), screen_w(),
                                screen_h());
    utf8font_drawSingleLine_buf(count, count_x, kHeaderY, screen_w() - 40,
                                100, g_disp->currentBuffer(), screen_w(),
                                screen_h());
    utf8font_drawSingleLine_buf("返回", 120, kBackY, screen_w() - 40,
                                100, g_disp->currentBuffer(), screen_w(),
                                screen_h());
}

void draw_x(int x, int y, int w, int h) {
    for (int d = -3; d <= 3; ++d) {
        g_disp->drawLine(x + 16, y + 16 + d, x + w - 17,
                         y + h - 17 + d, BBEP_BLACK);
        g_disp->drawLine(x + w - 17, y + 16 + d, x + 16,
                         y + h - 17 + d, BBEP_BLACK);
    }
}

void draw_folder(const GalleryEntry& entry, int x, int y) {
    g_disp->drawRect(x, y, thumb_w(), thumb_h(), BBEP_BLACK);
    g_disp->drawRect(x + 2, y + 2, thumb_w() - 4, thumb_h() - 4,
                     BBEP_BLACK);
    char label[256];
    fit_ellipsis(entry.name, label, sizeof(label), thumb_w() - 30);
    const int width = utf8font_measure_text(label);
    utf8font_drawSingleLine_buf(label, x + max(12, (thumb_w() - width) / 2),
                                y + (thumb_h() - 100) / 2,
                                x + thumb_w() - 12, 100,
                                g_disp->currentBuffer(), screen_w(), screen_h());
}

void draw_image(const GalleryEntry& entry, int x, int y) {
    img_set_cache_variant(mode() == 1 ? "gallery-small" : "gallery-large");
    image_set_apply(entry.path, 0,
                    app_settings_gallery_default_linear_gray(), true,
                    app_settings_gallery_floyd_steinberg());
    img_set_force_fullscreen(true);
    img_set_target_rect(x + kFrame, y + kFrame,
                        thumb_w() - 2 * kFrame, thumb_h() - 2 * kFrame);
    const char* ext = strrchr(entry.path, '.');
    const bool rendered = ext && strcasecmp(ext, ".png") == 0
        ? img_show_png_cached(*g_disp, entry.path)
        : img_show_jpg_cached(*g_disp, entry.path);
    img_clear_target_rect();
    img_set_force_linear_gray(false);
    img_set_floyd_steinberg(false);
    if (!rendered) draw_x(x, y, thumb_w(), thumb_h());
    for (int i = 0; i < kFrame; ++i)
        g_disp->drawRect(x + i, y + i, thumb_w() - i * 2,
                         thumb_h() - i * 2, BBEP_BLACK);
    if (app_settings_gallery_show_filename()) {
        char label[256];
        fit_ellipsis(entry.name, label, sizeof(label), thumb_w());
        const int width = utf8font_measure_text(label);
        utf8font_drawSingleLine_buf(
            label, x + max(0, (thumb_w() - width) / 2), y + thumb_h() + 5,
            x + thumb_w(), title_h(), g_disp->currentBuffer(),
            screen_w(), screen_h());
    }
}

bool page_needs_thumbnails() {
    if (!thumbnail_mode()) return false;
    img_set_cache_variant(mode() == 1 ? "gallery-small" : "gallery-large");
    const int start = g_page * per_page();
    const int end = min(g_count, start + per_page());
    bool needs_cache = false;
    for (int i = start; i < end; ++i) {
        if (g_entries[i].directory) continue;
        const int visible = i - start;
        const int x = card_x(visible), y = card_y(visible);
        image_set_apply(g_entries[i].path, 0,
                        app_settings_gallery_default_linear_gray(), true,
                        app_settings_gallery_floyd_steinberg());
        // Thumbnail generation always fills its own aspect-fit box. The
        // opened image's original/full-screen preference is unrelated.
        img_set_force_fullscreen(true);
        img_set_target_rect(x + kFrame, y + kFrame,
                            thumb_w() - 2 * kFrame,
                            thumb_h() - 2 * kFrame);
        if (!img_cache_ready(g_entries[i].path)) needs_cache = true;
        img_clear_target_rect();
        if (needs_cache) break;
    }
    img_set_force_linear_gray(false);
    img_set_floyd_steinberg(false);
    img_set_cache_variant(nullptr);
    return needs_cache;
}

void draw_text_page() {
    const int start = g_page * per_page();
    const int end = min(g_count, start + per_page());
    int y = kGridY;
    for (int i = start; i < end; ++i, y += 100) {
        char label[300], clipped[280], size_text[32] = {};
        const GalleryEntry& entry = g_entries[i];
        if (!entry.directory) {
            if (entry.size < 1024)
                snprintf(size_text, sizeof(size_text), "%uB",
                         (unsigned)entry.size);
            else if (entry.size < 1024 * 1024)
                snprintf(size_text, sizeof(size_text), "%u.%uK",
                         (unsigned)(entry.size / 1024),
                         (unsigned)((entry.size % 1024) * 10 / 1024));
            else
                snprintf(size_text, sizeof(size_text), "%u.%uM",
                         (unsigned)(entry.size / (1024 * 1024)),
                         (unsigned)((entry.size % (1024 * 1024)) * 10 /
                                    (1024 * 1024)));
        }
        const int size_w = utf8font_measure_text(size_text);
        fit_ellipsis(entry.name, clipped, sizeof(clipped),
                     screen_w() - 300 - size_w);
        if (entry.directory) snprintf(label, sizeof(label), "[%s]", clipped);
        else snprintf(label, sizeof(label), "%s", clipped);
        utf8font_drawSingleLine_buf(label, 180, y,
                                    screen_w() - 100 - size_w, 100,
                                    g_disp->currentBuffer(), screen_w(),
                                    screen_h());
        if (!entry.directory)
            utf8font_drawSingleLine_buf(size_text, screen_w() - size_w - 60,
                                        y, screen_w() - 40, 100,
                                        g_disp->currentBuffer(), screen_w(),
                                        screen_h());
    }
}

void draw_page() {
    g_disp->setMode(thumbnail_mode() ? BB_MODE_4BPP : BB_MODE_1BPP);
    g_disp->fillScreen(thumbnail_mode() ? 0x0f : BBEP_WHITE);
    draw_header();
    if (thumbnail_mode()) {
        const int start = g_page * per_page();
        const int end = min(g_count, start + per_page());
        for (int i = start; i < end; ++i) {
            const int visible = i - start;
            const int x = card_x(visible), y = card_y(visible);
            if (g_entries[i].directory) draw_folder(g_entries[i], x, y);
            else draw_image(g_entries[i], x, y);
            t2_btn_capture_poll();
            loading_ui_poll();
        }
        img_set_cache_variant(nullptr);
    } else {
        draw_text_page();
    }
    draw_footer();
}

void selection_bounds(int selected, int page, int* x, int* y, int* w,
                      int* h) {
    if (!thumbnail_mode()) {
        // Text mode uses the same compact marker style as the file/folder
        // lists: an 80-pixel square immediately before the row label.
        const int marker = 80;
        *w = marker;
        *h = marker;
        if (selected == 0) {
            *x = 120 - marker;
            *y = kBackY + (kBackH - marker) / 2;
        } else {
            const int visible = selected - 1 - page * per_page();
            *x = 180 - marker;
            *y = kGridY + visible * 100 + (100 - marker) / 2;
        }
        return;
    }

    if (selected == 0) {
        *x = 100; *y = kBackY - 5; *w = screen_w() - 200; *h = kBackH;
        return;
    }
    const int visible = selected - 1 - page * per_page();
    *x = card_x(visible) - kSelectionPad;
    *y = card_y(visible) - kSelectionPad;
    *w = thumb_w() + 2 * kSelectionPad;
    *h = thumb_h() + title_h() + 2 * kSelectionPad;
}

void draw_selection(int selected, int page, uint8_t color) {
    int x, y, w, h;
    selection_bounds(selected, page, &x, &y, &w, &h);
    for (int i = 0; i < kSelectionWidth; ++i)
        g_disp->drawRect(x + i, y + i, w - i * 2, h - i * 2, color);
    if (color == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(
            x, y, w, h, kSelectionWidth);
}

void partial_x(int left, int right) {
    // Selection callers pass exact logical clip endpoints. The rotated
    // conversion includes the neighboring scan line at each endpoint.
    left = max(0, left); right = min(screen_w() - 1, right);
    int start = 0, end = screen_h() - 1;
    if (g_disp->getRotation() == 90 || g_disp->getRotation() == 270) {
        start = screen_w() - right - 1;
        end = screen_w() - left;
    }
    g_disp->partialUpdate(false, max(0, start), min(screen_w() - 1, end));
}

void refresh_full() {
    t2_btn_capture_begin();
    loading_ui_begin();
    if (page_needs_thumbnails())
        loading_ui_promote(LOADING_UI_GALLERY_INDEX);
    img_cache_batch_begin();
    draw_page();
    loading_ui_take_shown();
    // Gallery navigation favors a single black/white clearing cycle. This
    // covers page turns, folder entry/exit, and returning from a full image.
    g_disp->fullUpdate(CLEAR_FAST, false);
    img_cache_batch_end();
    loading_ui_end();
    g_disp->begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);
    draw_selection(g_selected, g_page, BBEP_BLACK);
    int x, y, w, h;
    selection_bounds(g_selected, g_page, &x, &y, &w, &h);
    partial_x(x, x + w);
    if (app_is_shift()) sysmode_refresh_shift_indicator(*g_disp);
    t2_btn_capture_end();
}

void refresh_selection(int old_selected, int old_page) {
    int ox, oy, ow, oh, nx, ny, nw, nh;
    selection_bounds(old_selected, old_page, &ox, &oy, &ow, &oh);
    selection_bounds(g_selected, g_page, &nx, &ny, &nw, &nh);
    draw_selection(old_selected, old_page, BBEP_WHITE);
    draw_selection(g_selected, g_page, BBEP_BLACK);
    // The mask reaches one pixel outside the old frame; keep the hardware clip
    // another pixel beyond that changed region.
    partial_x(min(ox, nx) - 1, max(ox + ow, nx + nw) + 1);
}

} // namespace

void app_gallery_init(FASTEPD& disp) {
    g_disp = &disp;
    configure_layout();
}

bool app_gallery_open() {
    if (!g_disp) return false;
    struct stat st = {};
    if (stat("/sdcard/img", &st) != 0) mkdir("/sdcard/img", 0755);
    strncpy(g_path, "/sdcard/img", sizeof(g_path) - 1);
    g_selected = g_page = 0;
    loading_ui_begin();
    const bool ok = scan_current();
    if (ok) refresh_full();
    loading_ui_end();
    return ok;
}

void app_gallery_close() {
    free(g_entries); g_entries = nullptr;
    g_count = g_capacity = g_selected = g_page = 0;
    img_set_cache_variant(nullptr);
}

void app_gallery_refresh() {
    loading_ui_begin();
    scan_current();
    refresh_full();
    loading_ui_end();
}

void app_gallery_move(int delta) {
    const int slots = g_count + 1;
    if (!delta || slots <= 1) return;
    const int old_selected = g_selected, old_page = g_page;
    g_selected = ((g_selected + delta) % slots + slots) % slots;
    g_page = g_selected == 0 ? 0 : (g_selected - 1) / per_page();
    if (g_page != old_page) refresh_full();
    else refresh_selection(old_selected, old_page);
}

void app_gallery_move_row(int delta) {
    if (!delta || g_count <= 0) return;
    const int old_selected = g_selected, old_page = g_page;
    if (g_selected == 0) {
        g_selected = delta > 0 ? 1 : g_count;
    } else {
        const int stride = thumbnail_mode() ? columns() : per_page();
        const int step = (delta > 0 ? 1 : -1) * stride;
        // Exclude the virtual Return item from row navigation. At the ends of
        // the complete gallery, wrap between the first and last image.
        g_selected = ((g_selected - 1 + step) % g_count + g_count) % g_count + 1;
    }
    g_page = (g_selected - 1) / per_page();
    if (g_page != old_page) refresh_full();
    else refresh_selection(old_selected, old_page);
}

bool app_gallery_back() {
    if (strcmp(g_path, "/sdcard/img") == 0) return true;
    char* slash = strrchr(g_path, '/');
    if (!slash || slash <= g_path + strlen("/sdcard")) return true;
    *slash = 0;
    g_selected = g_page = 0;
    scan_current();
    refresh_full();
    return false;
}

GalleryEnterResult app_gallery_enter() {
    if (g_selected == 0)
        return app_gallery_back() ? GALLERY_RETURN_LAUNCHER : GALLERY_STAY;
    GalleryEntry& entry = g_entries[g_selected - 1];
    if (entry.directory) {
        strncpy(g_path, entry.path, sizeof(g_path) - 1);
        g_path[sizeof(g_path) - 1] = 0;
        g_selected = g_page = 0;
        scan_current();
        refresh_full();
        return GALLERY_STAY;
    }
    return GALLERY_OPEN_IMAGE;
}

const char* app_gallery_selected_path() {
    return g_selected > 0 && g_selected <= g_count &&
           !g_entries[g_selected - 1].directory
        ? g_entries[g_selected - 1].path : "";
}
