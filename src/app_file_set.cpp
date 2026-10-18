#include "app_file_set.h"

#include "btn.h"
#include "app_settings.h"
#include "epub_metadata.h"
#include "FastEPD.h"
#include "img.h"
#include "reader_storage.h"
#include "page_screenshot.h"
#include "sysmode.h"
#include "thumbnail_cache.h"
#include "utf8font.h"
#include "ui_layout.h"

#include <Arduino.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

enum Item {
    ITEM_CANCEL = 0,
    ITEM_INFO,
    ITEM_INBOX,
    ITEM_SHELF,
    ITEM_FINISHED,
    ITEM_DELETE_CACHE,
    ITEM_DELETE_SCREENSHOTS,
    ITEM_DELETE_ALL,
    ITEM_COUNT,
};

const char* const kLabels[ITEM_COUNT] = {
    "取消", "信息", "加入待看", "加入书架", "加入完成",
    "删除缓存", "清除截图", "完全删除",
};

FASTEPD* g_disp = nullptr;
int g_x = 0, g_y = 0, g_right = 0, g_line_h = 0;
int g_selected = 0, g_previous = 0;
int g_confirm = 0;
Item g_confirm_action = ITEM_DELETE_ALL;
bool g_info_visible = false;
bool g_confirm_visible = false;
char g_path[544] = {};
char g_name[256] = {};
char g_book_id[17] = {};
EpubMetadata g_metadata = {};
bool g_metadata_loaded = false;
char g_thumbnail_path[544] = {};
bool g_bar_plane_ready = false;
UiLayout g_ui = {2070};
int g_menu_first_row = 10;

void render_confirm_panel();
void render_menu();
void render_menu_items();
void refresh_full();

int screen_w() { return g_disp->width(); }
int screen_h() { return g_disp->height(); }
int bar_w() { return g_line_h * 4 / 5; }
int bar_x() { return g_x - bar_w() - g_ui.px(12); }
// Keep the action list below the framed cover with a visible gap.
int item_y(int item) { return g_y + (item + g_menu_first_row) * g_line_h; }
int info_left() {
    return min(g_right - g_ui.px(700), g_x + g_ui.px(650));
}
int info_top() { return g_y + 2 * g_line_h; }
int info_bottom() { return min(screen_h() - 2 * g_line_h,
                               screen_h() - 2 * g_line_h); }
int thumbnail_frame_left() { return bar_x(); }
int thumbnail_frame_top() { return info_top(); }
int thumbnail_frame_width() {
    return min(5 * g_line_h,
               info_left() - g_ui.px(50) - thumbnail_frame_left() -
                   g_ui.px(10));
}
int thumbnail_frame_height() { return thumbnail_frame_width() * 4 / 3; }
constexpr int kThumbnailFrame = 2;
// After the last normal menu row, leave two empty rows before the popup.
int confirm_top() {
    // Compact confirmations replace only the action list. Keep the grayscale
    // cover above intact so entering and leaving need only 1bpp updates.
    if (g_ui.compact()) return item_y(0);
    const int desired = item_y(ITEM_DELETE_ALL) + 3 * g_line_h;
    const int panel_h = 3 * g_line_h + g_ui.px(50);
    return min(desired, screen_h() - 2 * g_line_h - panel_h);
}

bool is_epub() {
    const char* ext = strrchr(g_path, '.');
    return ext && strcasecmp(ext, ".epub") == 0;
}

void screenshot_book_title(char* out, size_t out_size) {
    if (!out || out_size == 0) return;
    strncpy(out, g_name, out_size - 1);
    out[out_size - 1] = 0;
    char* extension = strrchr(out, '.');
    if (extension) *extension = 0;
    if (!is_epub()) return;

    EpubMetadata metadata = {};
    const EpubMetadata* selected = nullptr;
    if (g_metadata_loaded) selected = &g_metadata;
    else if (epub_metadata_read(g_path, &metadata)) selected = &metadata;
    if (selected && selected->title[0]) {
        strncpy(out, selected->title, out_size - 1);
        out[out_size - 1] = 0;
    }
}

void draw_bar(int item, uint8_t color) {
    const int y = item_y(item);
    g_disp->fillRect(bar_x(), y, bar_w(), bar_w(), color);
    g_disp->fillRect(bar_x() + 3, y + 3, bar_w() - 6, bar_w() - 6,
                     BBEP_WHITE);
    if (color == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(
            bar_x(), y, bar_w(), bar_w(), 3);
}

void refresh_bar() {
    t2_btn_capture_begin();
    if (!g_bar_plane_ready) {
        // Both planes share the 4bpp allocation. Reset current AND previous on
        // the first transition; clearing current alone leaves grayscale bytes
        // in the partial-update comparison plane.
        g_disp->begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);
        render_menu();
        g_disp->backupPlane();
        g_bar_plane_ready = true;
    } else {
        g_disp->setMode(BB_MODE_1BPP);
        draw_bar(g_previous, BBEP_WHITE);
    }
    draw_bar(g_selected, BBEP_BLACK);
    int start, end;
    if (g_disp->getRotation() == 0) {
        start = min(item_y(g_previous), item_y(g_selected)) - 1;
        end = max(item_y(g_previous), item_y(g_selected)) + g_line_h - 1;
    } else {
        start = screen_w() - bar_x() - bar_w() - 1;
        end = screen_w() - bar_x();
    }
    --start;
    ++end;
    g_disp->partialUpdate(false, max(0, start),
                          min(g_disp->height() - 1, end));
    t2_btn_capture_end();
    g_previous = g_selected;
}

void fit_text_ellipsis(const char* source, char* out, size_t out_size,
                       int max_width) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (!source || max_width <= 0) return;
    if (utf8font_measure_text(source) <= max_width) {
        strncpy(out, source, out_size - 1);
        out[out_size - 1] = 0;
        return;
    }
    static const char dots[] = "...";
    const int dots_width = utf8font_measure_text(dots);
    const char* p = source;
    size_t used = 0;
    int width = 0;
    while (*p) {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) { ++p; continue; }
        int advance = get_glyph_adv_width(decode_utf8_to_codepoint(p, len));
        if (width + advance + dots_width > max_width ||
            used + len + sizeof(dots) > out_size) break;
        memcpy(out + used, p, len);
        used += len;
        width += advance;
        p += len;
    }
    out[used] = 0;
    if (used + sizeof(dots) <= out_size)
        memcpy(out + used, dots, sizeof(dots));
}

int measure_text_safe(const char* text) {
    if (!text) return 0;
    int width = 0;
    const char* p = text;
    while (*p) {
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) { ++p; continue; }
        const uint16_t cp = decode_utf8_to_codepoint(p, len);
        int advance = get_glyph_adv_width(cp);
        if (advance <= 0 && cp < 0x80) advance = max(1, g_line_h / 2);
        if (advance > 0) width += advance;
        p += len;
    }
    return width;
}

void draw_footer(const char* center) {
    const int y = screen_h() - g_line_h - 2;
    const int mv = sysmode_read_battery_mv();
    char battery[16], time_text[16];
    sysmode_format_footer_battery(battery, sizeof(battery), mv);
    sysmode_format_rtc_time(time_text, sizeof(time_text));
    const bool warning = sysmode_begin_footer_warning(*g_disp, y, mv);
    sysmode_draw_footer_text(*g_disp, warning, battery, 5, y,
                             screen_w() - 5, g_line_h);
    const int tw = measure_text_safe(time_text);
    const int time_x = screen_w() - tw - 5;
    if (center && center[0]) {
        const int battery_width = measure_text_safe(battery);
        const int gap = max(1, g_line_h / 2);
        // Use the same measured edge + gap rule on both sides. Unknown ASCII
        // glyphs (notably '%' in some fonts) receive a half-line fallback in
        // measure_text_safe(), so no oversized fixed battery slot is needed.
        const int battery_right = 5 + battery_width;
        const int available_left = battery_right + gap;
        const int available_right = time_x - gap;
        const int available_width = available_right - available_left;
        if (available_width > 0) {
            char clipped[256];
            fit_text_ellipsis(center, clipped, sizeof(clipped), available_width);
            const int width = utf8font_measure_text(clipped);
            int center_x = (screen_w() - width) / 2;
            if (center_x < available_left) center_x = available_left;
            if (center_x + width > available_right)
                center_x = available_right - width;
            sysmode_draw_footer_text(*g_disp, warning, clipped, center_x, y,
                                     available_right, g_line_h);
        }
    }
    sysmode_draw_footer_text(*g_disp, warning, time_text,
                             time_x, y,
                             screen_w() - 5, g_line_h);
}

int draw_wrapped_text(const char* text, int x, int y, int right,
                      int max_lines) {
    if (!text || !text[0] || right <= x || max_lines <= 0) return 0;
    int line = 0;
    int cur_x = x;
    const char* p = text;
    while (*p && line < max_lines) {
        if (*p == '\n') {
            ++line;
            cur_x = x;
            ++p;
            continue;
        }
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (len == 0) { ++p; continue; }
        const uint16_t cp = decode_utf8_to_codepoint(p, len);
        int advance = get_glyph_adv_width(cp);
        if (cp == 0x20) advance = g_line_h / 2;
        if (advance > 0 && cur_x + advance > right && cur_x > x) {
            ++line;
            cur_x = x;
            if (line >= max_lines) break;
        }
        const int drawn = utf8font_draw_glyph_buf(
            cp, cur_x, y + line * g_line_h, g_disp->currentBuffer(),
            screen_w(), screen_h());
        if (drawn > 0) cur_x += drawn;
        else if (advance > 0) cur_x += advance;
        p += len;
    }
    return min(max_lines, line + 1);
}

void draw_labeled_value(const char* label, const char* value, int x,
                        int right, int bottom, int* y) {
    if (!value || !value[0] || *y + g_line_h > bottom) return;
    char line[1024];
    snprintf(line, sizeof(line), "%s：%s", label, value);
    const int available = (bottom - *y) / g_line_h;
    const int used = draw_wrapped_text(line, x, *y, right, available);
    *y += used * g_line_h;
}

void render_menu_items() {
    for (int i = 0; i < ITEM_COUNT; ++i) {
        const char* label = (i == ITEM_INFO && !is_epub())
            ? "信息（仅EPUB）" : kLabels[i];
        utf8font_drawSentance_buf(label, g_x, item_y(i), g_right,
                                  g_line_h, g_disp->currentBuffer(),
                                  screen_w(), screen_h());
    }
}

void render_menu() {
    utf8font_drawSingleLine_buf("文件设置", g_x, g_y, g_right, g_line_h,
                                g_disp->currentBuffer(), screen_w(), screen_h());
    render_menu_items();
    draw_footer(g_name);
}

void render_thumbnail() {
    const int frame_x = thumbnail_frame_left();
    const int frame_y = thumbnail_frame_top();
    const int frame_w = thumbnail_frame_width();
    const int frame_h = thumbnail_frame_height();
    const int box_x = frame_x + kThumbnailFrame;
    const int top = frame_y + kThumbnailFrame;
    const int box_w = frame_w - 2 * kThumbnailFrame;
    const int box_h = frame_h - 2 * kThumbnailFrame;
    if (box_w <= 0 || box_h <= 0) return;

    bool ok = false;
    if (g_thumbnail_path[0]) {
        const int old_rotation = img_get_rotation();
        img_set_rotation(90);
        img_set_force_linear_gray(app_settings_gallery_default_linear_gray());
        img_set_floyd_steinberg(app_settings_gallery_floyd_steinberg());
        // Covers are normally larger than this box. Disabling the small-image
        // fullscreen fallback also prevents its whole-screen upscale pass.
        img_set_force_fullscreen(false);
        img_set_target_rect(box_x, top, box_w, box_h);
        const char* ext = strrchr(g_thumbnail_path, '.');
        ok = ext && strcasecmp(ext, ".png") == 0
            ? img_show_png_cached(*g_disp, g_thumbnail_path)
            : img_show_jpg_cached(*g_disp, g_thumbnail_path);
        img_clear_target_rect();
        img_set_force_fullscreen(true);
        img_set_force_linear_gray(false);
        img_set_floyd_steinberg(false);
        img_set_rotation(old_rotation);
        if (!ok) thumbnail_failure_store(g_book_id, "render");
    }
    if (!ok) {
        char label[272];
        strncpy(label, g_name, sizeof(label) - 1);
        label[sizeof(label) - 1] = 0;
        char* extension = strrchr(label, '.');
        if (extension)
            strcpy(extension, is_epub() ? ".EPUB" : ".TXT");
        else {
            const size_t used = strlen(label);
            snprintf(label + used, sizeof(label) - used, ".%s",
                     is_epub() ? "EPUB" : "TXT");
        }
        const int max_lines = max(1, min(6, (box_h - 40) / g_line_h));
        const int text_y = top + max(20, (box_h - max_lines * g_line_h) / 2);
        draw_wrapped_text(label, box_x + 20, text_y, box_x + box_w - 20,
                          max_lines);
    }
    for (int inset = 0; inset < kThumbnailFrame; ++inset)
        g_disp->drawRect(frame_x + inset, frame_y + inset,
                         frame_w - inset * 2, frame_h - inset * 2,
                         BBEP_BLACK);
    Serial.printf("file-set: thumbnail render path=%s status=%s frame=%d,%d "
                  "%dx%d image-box=%dx%d\n", g_thumbnail_path,
                  ok ? "ok" : "name", frame_x, frame_y, frame_w, frame_h,
                  box_w, box_h);
}

void render_info_panel() {
    const int left = info_left();
    const int top = info_top();
    const int right = g_right - 20;
    const int bottom = info_bottom();
    for (int inset = 0; inset < 4; ++inset)
        g_disp->drawRect(left + inset, top + inset,
                         right - left - inset * 2,
                         bottom - top - inset * 2, BBEP_BLACK);
    const int text_x = left + 30;
    const int text_right = right - 30;
    int y = top + 25;
    utf8font_drawSingleLine_buf("信息", text_x, y, text_right, g_line_h,
                                g_disp->currentBuffer(), screen_w(), screen_h());
    y += g_line_h;
    if (!g_metadata_loaded) {
        utf8font_drawSentance_buf("元数据读取失败，详见串口日志", text_x, y,
                                  text_right,
                                  g_line_h, g_disp->currentBuffer(),
                                  screen_w(), screen_h());
    } else {
        const int text_bottom = bottom - 30;
        draw_labeled_value("书名", g_metadata.title, text_x, text_right,
                           text_bottom, &y);
        draw_labeled_value("作者", g_metadata.creator, text_x, text_right,
                           text_bottom, &y);
        draw_labeled_value("出版社", g_metadata.publisher, text_x, text_right,
                           text_bottom, &y);
        draw_labeled_value("日期", g_metadata.date, text_x, text_right,
                           text_bottom, &y);
        draw_labeled_value("语言", g_metadata.language, text_x, text_right,
                           text_bottom, &y);
        draw_labeled_value("标识", g_metadata.identifier, text_x, text_right,
                           text_bottom, &y);
        if (g_metadata.description[0] && y + g_line_h < bottom - 30) {
            draw_labeled_value("简介", g_metadata.description,
                               text_x, text_right, text_bottom, &y);
        }
    }
}

void partial_logical_x(int x, int width) {
    if (width <= 0) return;
    const int logical_w = screen_w();
    if (x < 0) { width += x; x = 0; }
    if (x + width > logical_w) width = logical_w - x;
    if (width <= 0) return;
    int start, end;
    const int rotation = g_disp->getRotation();
    if (rotation == 90 || rotation == 270) {
        // x/width includes any cleanup mask; leave one further scan line
        // outside each end of that half-open logical interval.
        start = logical_w - x - width - 1;
        end = logical_w - x;
    } else {
        start = 0;
        end = g_disp->height() - 1;
    }
    if (start < 0) start = 0;
    const int limit = (rotation == 90 || rotation == 270)
        ? logical_w - 1 : g_disp->height() - 1;
    if (end > limit) end = limit;
    if (end >= start) g_disp->partialUpdate(false, start, end);
}

void refresh_info_panel(bool visible) {
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    const int left = info_left();
    const int right = g_right - 20;
    g_disp->fillRect(left, info_top(), right - left, info_bottom() - info_top(),
                     BBEP_WHITE);
    if (visible) render_info_panel();
    else {
        g_disp->seed1bppPreviousBlackFrameMask(
            left, info_top(), right - left, info_bottom() - info_top(), 4);
        render_menu_items();
    }
    partial_logical_x(left - 1, right - left + 2);
    t2_btn_capture_end();
}

void refresh_confirm_panel(bool visible, int previous = -1) {
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    const int left = bar_x();
    const int right = g_ui.compact() ? g_right : info_left() - 50;
    const int top = confirm_top();
    const int bottom = min(screen_h() - 2 * g_line_h,
                           top + 3 * g_line_h + 50);
    if (previous >= 0 || !visible) {
        const int old_choice = previous >= 0 ? previous : g_confirm;
        g_disp->seed1bppPreviousBlackFrameMask(
            left + 25, top + (old_choice + 1) * g_line_h + 25,
            bar_w(), bar_w(), 3);
    }
    if (!visible)
        g_disp->seed1bppPreviousBlackFrameMask(
            left, top, right - left, bottom - top, 5);
    if (g_ui.compact() && (previous < 0 || !visible)) {
        if (visible) draw_bar(g_selected, BBEP_WHITE);
        g_disp->fillRect(left, top - 1, right - left,
                         screen_h() - g_line_h - 2 - (top - 1), BBEP_WHITE);
    } else {
        g_disp->fillRect(left, top, right - left, bottom - top, BBEP_WHITE);
    }
    if (visible) render_confirm_panel();
    else if (g_ui.compact()) {
        render_menu_items();
        if (g_info_visible) render_info_panel();
        draw_bar(g_selected, BBEP_BLACK);
    }
    partial_logical_x(left - 1, right - left + 2);
    t2_btn_capture_end();
}

void render_confirm_panel() {
    const int left = bar_x();
    const int top = confirm_top();
    const int right = g_ui.compact() ? g_right : info_left() - 50;
    const int bottom = min(screen_h() - 2 * g_line_h,
                           top + 3 * g_line_h + 50);
    for (int inset = 0; inset < 5; ++inset)
        g_disp->drawRect(left + inset, top + inset,
                         right - left - inset * 2,
                         bottom - top - inset * 2, BBEP_BLACK);
    const int text_x = left + 110;
    const char* prompt = g_confirm_action == ITEM_DELETE_SCREENSHOTS
        ? "清除本书截图？" : "完全删除？";
    utf8font_drawSingleLine_buf(prompt, text_x, top + 25,
                                right - 30, g_line_h,
                                g_disp->currentBuffer(), screen_w(), screen_h());
    const char* choices[2] = {"取消", "确定"};
    for (int i = 0; i < 2; ++i) {
        const int y = top + (i + 1) * g_line_h + 25;
        utf8font_drawSentance_buf(choices[i], text_x, y, right - 30,
                                  g_line_h, g_disp->currentBuffer(),
                                  screen_w(), screen_h());
        if (i == g_confirm) {
            const int bx = text_x - 85;
            g_disp->fillRect(bx, y, bar_w(), bar_w(), BBEP_BLACK);
            g_disp->fillRect(bx + 3, y + 3, bar_w() - 6, bar_w() - 6,
                             BBEP_WHITE);
        }
    }
}

void refresh_full() {
    t2_btn_capture_begin();
    img_cache_batch_begin();
    g_disp->setMode(BB_MODE_4BPP);
    g_bar_plane_ready = false;
    g_disp->fillScreen(0x0f);
    if (g_ui.compact() && g_confirm_visible) {
        utf8font_drawSingleLine_buf("文件设置", g_x, g_y, g_right, g_line_h,
                                    g_disp->currentBuffer(), screen_w(), screen_h());
        draw_footer(g_name);
    } else {
        render_menu();
        render_thumbnail();
        if (g_info_visible) render_info_panel();
    }
    if (g_confirm_visible) render_confirm_panel();
    // The selector is a second physical update; let that final partial update
    // request power-down instead of cycling the rails between both stages.
    g_disp->fullUpdate(CLEAR_FAST, true);
    img_cache_batch_end();
    g_disp->backupPlane();
    t2_btn_capture_end();
    // Keep the selector out of the 4bpp page. Only after the full refresh has
    // completed, draw it in 1bpp and issue the narrow local update.
    g_previous = g_selected;
    if (!g_ui.compact() || !g_confirm_visible) refresh_bar();
}

bool path_is_under(const char* path, const char* root) {
    const size_t n = strlen(root);
    return strncmp(path, root, n) == 0 && (path[n] == '/' || path[n] == 0);
}

bool remove_tree(const char* path, const char* allowed_root) {
    if (!path_is_under(path, allowed_root) || strcmp(path, allowed_root) == 0)
        return false;
    struct stat st = {};
    if (stat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0;
    DIR* dir = opendir(path);
    if (!dir) return false;
    bool ok = true;
    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        char child[640];
        const int n = snprintf(child, sizeof(child), "%s/%s", path,
                               entry->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child) ||
            !remove_tree(child, allowed_root)) ok = false;
    }
    closedir(dir);
    return rmdir(path) == 0 && ok;
}

bool delete_cache() {
    if (!g_book_id[0]) return false;
    char path[544];
    snprintf(path, sizeof(path), "/sdcard/temp/reader/%s", g_book_id);
    const bool first = remove_tree(path, "/sdcard/temp/reader");
    // Rendered JPG/PNG caches mirror a source already under /sdcard/temp.
    snprintf(path, sizeof(path), "/sdcard/temp/temp/reader/%s", g_book_id);
    const bool second = remove_tree(path, "/sdcard/temp/temp/reader");
    Serial.printf("file-set: delete cache id=%s main=%d render=%d\n",
                  g_book_id, first ? 1 : 0, second ? 1 : 0);
    return first || second;
}

bool ensure_dir(const char* path) {
    struct stat st = {};
    return stat(path, &st) == 0 ? S_ISDIR(st.st_mode) : mkdir(path, 0755) == 0;
}

bool prepare_thumbnail() {
    g_thumbnail_path[0] = 0;
    if (!is_epub() || !g_book_id[0]) return false;
    if (thumbnail_failure_cached(g_book_id)) return false;
    if (!ensure_dir("/sdcard/temp") ||
        !ensure_dir("/sdcard/temp/reader")) return false;
    char cache_dir[544];
    const int dir_n = snprintf(cache_dir, sizeof(cache_dir),
                               "/sdcard/temp/reader/%s", g_book_id);
    if (dir_n <= 0 || (size_t)dir_n >= sizeof(cache_dir) ||
        !ensure_dir(cache_dir)) return false;
    char stem[544];
    const int preview_w = thumbnail_frame_width() - 2 * kThumbnailFrame;
    const int preview_h = thumbnail_frame_height() - 2 * kThumbnailFrame;
    // Include the target size in the source/cache key. A firmware layout
    // change must not restore an older, smaller rendered rectangle.
    const int stem_n = snprintf(stem, sizeof(stem),
                                "%s/cover-thumb-%dx%d", cache_dir,
                                preview_w, preview_h);
    if (stem_n <= 0 || (size_t)stem_n >= sizeof(stem)) return false;

    const char* extensions[] = {".jpg", ".png"};
    for (const char* extension : extensions) {
        const int n = snprintf(g_thumbnail_path, sizeof(g_thumbnail_path),
                               "%s%s", stem, extension);
        struct stat st = {};
        if (n > 0 && (size_t)n < sizeof(g_thumbnail_path) &&
            stat(g_thumbnail_path, &st) == 0 && S_ISREG(st.st_mode)) {
            Serial.printf("file-set: thumbnail source cache HIT %s\n",
                          g_thumbnail_path);
            return true;
        }
    }
    g_thumbnail_path[0] = 0;
    const bool ok = epub_cover_extract(g_path, stem, g_thumbnail_path,
                                       sizeof(g_thumbnail_path));
    if (!ok) thumbnail_failure_store(g_book_id, "extract");
    Serial.printf("file-set: thumbnail source extract status=%s\n",
                  ok ? "ok" : "fail");
    return ok;
}

bool move_to(const char* folder) {
    if (!ensure_dir(reader_storage_is_secondary()
                        ? "/sdcard/Books2" : "/sdcard/Books") ||
        !ensure_dir(folder)) return false;
    const char* base = strrchr(g_path, '/');
    base = base ? base + 1 : g_path;
    char target[640];
    const int n = snprintf(target, sizeof(target), "%s/%s", folder, base);
    if (n <= 0 || (size_t)n >= sizeof(target)) return false;
    if (strcmp(target, g_path) == 0) return true;
    struct stat existing = {};
    if (stat(target, &existing) == 0) {
        Serial.printf("file-set: move collision %s\n", target);
        return false;
    }
    const bool ok = rename(g_path, target) == 0;
    Serial.printf("file-set: move %s -> %s status=%s\n", g_path, target,
                  ok ? "ok" : "fail");
    return ok;
}

bool complete_delete() {
    delete_cache();
    if (g_book_id[0]) {
        char state_dir[544];
        const char* state_root = reader_storage_is_secondary()
            ? "/sdcard/t2/data/s2/books" : "/sdcard/t2/data/books";
        snprintf(state_dir, sizeof(state_dir), "%s/%s", state_root,
                 g_book_id);
        remove_tree(state_dir, state_root);
    }
    const bool ok = remove(g_path) == 0;
    Serial.printf("file-set: complete delete %s status=%s\n", g_path,
                  ok ? "ok" : "fail");
    return ok;
}

} // namespace

void file_set_init(FASTEPD& disp, int x, int y, int max_width,
                   int line_height) {
    g_disp = &disp;
    g_x = x;
    g_y = y;
    g_right = max_width;
    g_line_h = line_height;
    g_ui = ui_layout(disp.width(), disp.height());
    g_menu_first_row = g_ui.compact() ? 9 : 10;
}

bool file_set_open(const char* full_path) {
    if (!g_disp || !full_path || !full_path[0]) return false;
    strncpy(g_path, full_path, sizeof(g_path) - 1);
    g_path[sizeof(g_path) - 1] = 0;
    const char* name = strrchr(g_path, '/');
    name = name ? name + 1 : g_path;
    strncpy(g_name, name, sizeof(g_name) - 1);
    g_name[sizeof(g_name) - 1] = 0;
    uint64_t numeric_id = 0;
    if (!reader_storage_book_id(g_path, &numeric_id, g_book_id))
        g_book_id[0] = 0;
    g_selected = g_previous = ITEM_CANCEL;
    g_confirm = 0;
    g_confirm_action = ITEM_DELETE_ALL;
    g_info_visible = false;
    g_confirm_visible = false;
    g_metadata_loaded = false;
    g_bar_plane_ready = false;
    memset(&g_metadata, 0, sizeof(g_metadata));
    prepare_thumbnail();
    refresh_full();
    return true;
}

void file_set_close() {
    g_path[0] = g_name[0] = g_book_id[0] = 0;
    g_thumbnail_path[0] = 0;
    g_info_visible = false;
    g_confirm_visible = false;
}

FileSetResult file_set_move_selection(int delta) {
    if (delta == 0) return FILE_SET_STAY;
    if (g_confirm_visible) {
        int next = g_confirm + (delta > 0 ? 1 : -1);
        if (next < 0) next = 0;
        if (next > 1) next = 1;
        if (next != g_confirm) {
            const int previous = g_confirm;
            g_confirm = next;
            refresh_confirm_panel(true, previous);
        }
        return FILE_SET_STAY;
    }
    g_previous = g_selected;
    g_selected = ((g_selected + delta) % ITEM_COUNT + ITEM_COUNT) % ITEM_COUNT;
    if (g_selected != g_previous) refresh_bar();
    return FILE_SET_STAY;
}

FileSetResult file_set_enter() {
    if (g_confirm_visible) {
        if (g_confirm == 0) {
            g_confirm_visible = false;
            refresh_confirm_panel(false);
            return FILE_SET_STAY;
        }
        if (g_confirm_action == ITEM_DELETE_SCREENSHOTS) {
            char title[256];
            screenshot_book_title(title, sizeof(title));
            const bool ok = page_screenshot_clear_book(title);
            g_confirm_visible = false;
            refresh_confirm_panel(false);
            Serial.printf("file-set: clear screenshots status=%d title=%s\n",
                          ok ? 1 : 0, title);
            return FILE_SET_STAY;
        }
        return complete_delete() ? FILE_SET_CLOSE_REFRESH : FILE_SET_STAY;
    }
    switch (g_selected) {
        case ITEM_CANCEL: return FILE_SET_CLOSE;
        case ITEM_INFO:
            if (!is_epub()) {
                Serial.println("file-set: metadata is EPUB-only");
                return FILE_SET_STAY;
            }
            if (g_info_visible) {
                g_info_visible = false;
                refresh_info_panel(false);
            } else {
                g_metadata_loaded = epub_metadata_read(g_path, &g_metadata);
                g_info_visible = true;
                refresh_info_panel(true);
            }
            return FILE_SET_STAY;
        case ITEM_INBOX:
            return move_to(reader_storage_is_secondary()
                               ? "/sdcard/Books2/Inbox"
                               : "/sdcard/Books/Inbox")
                ? FILE_SET_CLOSE_REFRESH : FILE_SET_STAY;
        case ITEM_SHELF:
            return move_to(reader_storage_is_secondary()
                               ? "/sdcard/Books2/Shelf"
                               : "/sdcard/Books/Shelf")
                ? FILE_SET_CLOSE_REFRESH : FILE_SET_STAY;
        case ITEM_FINISHED:
            return move_to(reader_storage_is_secondary()
                               ? "/sdcard/Books2/Finished"
                               : "/sdcard/Books/Finished")
                ? FILE_SET_CLOSE_REFRESH : FILE_SET_STAY;
        case ITEM_DELETE_CACHE:
            delete_cache();
            return FILE_SET_CLOSE_REFRESH;
        case ITEM_DELETE_SCREENSHOTS:
            g_confirm = 0;
            g_confirm_action = ITEM_DELETE_SCREENSHOTS;
            g_confirm_visible = true;
            refresh_confirm_panel(true);
            return FILE_SET_STAY;
        case ITEM_DELETE_ALL:
            g_confirm = 0;
            g_confirm_action = ITEM_DELETE_ALL;
            g_confirm_visible = true;
            refresh_confirm_panel(true);
            return FILE_SET_STAY;
        default: return FILE_SET_STAY;
    }
}

FileSetResult file_set_back() {
    if (g_confirm_visible) {
        g_confirm_visible = false;
        refresh_confirm_panel(false);
        return FILE_SET_STAY;
    }
    if (g_info_visible) {
        g_info_visible = false;
        refresh_info_panel(false);
        return FILE_SET_STAY;
    }
    return FILE_SET_CLOSE;
}
