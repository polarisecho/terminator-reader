#include "app_bookshelf.h"

#include "app_reader.h"
#include "app_settings.h"
#include "btn.h"
#include "epub_metadata.h"
#include "FastEPD.h"
#include "img.h"
#include "loading_ui.h"
#include "reader_cloud.h"
#include "reader_storage.h"
#include "sysmode.h"
#include "thumbnail_cache.h"
#include "utf8font.h"
#include "ui_layout.h"

#include <Arduino.h>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace {

enum Focus : uint8_t { FOCUS_BOOK, FOCUS_BACK, FOCUS_TAB };

struct BookEntry {
    char path[544];
    char name[256];
    char id[17];
    uint64_t open_order;
    uint64_t opened_at;
    int64_t modified;
    bool epub;
};

FASTEPD* g_disp = nullptr;
BookEntry* g_books = nullptr;
int g_count = 0;
int g_capacity = 0;
int g_selected = 0;
int g_page = 0;
int g_tab = 1;
int g_tab_cursor = 1;
Focus g_focus = FOCUS_BOOK;
bool g_secondary = false;

constexpr int kColumns = 3;
constexpr int kRows = 2;
constexpr int kPerPage = kColumns * kRows;
int kMarginX = 120;
int kHeaderY = 50;
int kTabH = 105;
int kTabStripLeft = 220;
int kTabStripTop = 20;
int kBackY = 190;
int kBackH = 100;
int kGridY = 380;
int kCoverW = 500;
int kCoverH = 667;
int kTitleH = 100;
int kTimeH = 100;
int kRowStep = 930;
int kSelectionPad = 10;
int kSelectionWidth = 5;
int kCoverFrame = 2;

void configure_layout() {
    const UiLayout ui = ui_layout(g_disp->width(), g_disp->height());
    kMarginX = ui.px(120);
    kHeaderY = ui.px(50);
    kTabH = 105;       // 80px font still needs the original row height.
    kTabStripLeft = ui.px(220);
    kTabStripTop = ui.px(20);
    kBackY = ui.px(190);
    kBackH = 100;
    kGridY = ui.px(380);
    kCoverW = ui.px(500);
    kCoverH = ui.px(667);
    kTitleH = 100;
    kTimeH = 100;
    kRowStep = kCoverH + kTitleH + kTimeH + ui.px(63);
    kSelectionPad = max(6, ui.px(10));
    kSelectionWidth = max(3, ui.px(5));
    kCoverFrame = max(2, ui.px(2));
}

const char* const kTabLabels[3] = {"待看", "书架", "完成"};
const char* const kTabFolders[3] = {
    "/sdcard/Books/Inbox", "/sdcard/Books/Shelf",
    "/sdcard/Books/Finished",
};
const char* const kSecondaryTabFolders[3] = {
    "/sdcard/Books2/Inbox", "/sdcard/Books2/Shelf",
    "/sdcard/Books2/Finished",
};

const char* tab_folder(int tab) {
    return g_secondary ? kSecondaryTabFolders[tab] : kTabFolders[tab];
}

int screen_w() { return g_disp->width(); }
int screen_h() { return g_disp->height(); }
int col_gap() {
    return (screen_w() - 2 * kMarginX - kColumns * kCoverW) /
           (kColumns - 1);
}
int card_x(int visible_index) {
    return kMarginX + (visible_index % kColumns) * (kCoverW + col_gap());
}
int card_y(int visible_index) {
    return kGridY + (visible_index / kColumns) * kRowStep;
}
int slot_count() { return g_count + 1; } // final slot is "添加文件"
int tab_strip_right() { return screen_w() - kTabStripLeft; }
int tab_width(int tab) {
    (void)tab;
    return (tab_strip_right() - kTabStripLeft) / 3;
}
int tab_left(int tab) { return kTabStripLeft + tab * tab_width(tab); }
int tab_center(int tab) { return tab_left(tab) + tab_width(tab) / 2; }
int tab_strip_bottom() { return kTabStripTop + kTabH; }

bool ensure_dir(const char* path) {
    struct stat st = {};
    return stat(path, &st) == 0 ? S_ISDIR(st.st_mode) : mkdir(path, 0755) == 0;
}

bool supported_name(const char* name, bool* epub) {
    const char* ext = name ? strrchr(name, '.') : nullptr;
    if (!ext) return false;
    if (strcasecmp(ext, ".epub") == 0) {
        if (epub) *epub = true;
        return true;
    }
    if (strcasecmp(ext, ".txt") == 0) {
        if (epub) *epub = false;
        return true;
    }
    return false;
}

void display_name(const char* filename, char* out, size_t out_size) {
    if (!out || out_size == 0) return;
    strncpy(out, filename ? filename : "", out_size - 1);
    out[out_size - 1] = 0;
    char* ext = strrchr(out, '.');
    if (ext) *ext = 0;
}

bool grow_books() {
    const int next = g_capacity ? g_capacity * 2 : 16;
    BookEntry* grown = static_cast<BookEntry*>(ps_malloc(
        static_cast<size_t>(next) * sizeof(BookEntry)));
    if (!grown) return false;
    if (g_books && g_count > 0)
        memcpy(grown, g_books, static_cast<size_t>(g_count) * sizeof(BookEntry));
    free(g_books);
    g_books = grown;
    g_capacity = next;
    return true;
}

int compare_books(const void* a, const void* b) {
    const BookEntry* lhs = static_cast<const BookEntry*>(a);
    const BookEntry* rhs = static_cast<const BookEntry*>(b);
    if (lhs->open_order && rhs->open_order &&
        lhs->open_order != rhs->open_order)
        return lhs->open_order < rhs->open_order ? 1 : -1;
    if (lhs->opened_at != rhs->opened_at)
        return lhs->opened_at < rhs->opened_at ? 1 : -1;
    if (lhs->open_order != rhs->open_order)
        return lhs->open_order < rhs->open_order ? 1 : -1;
    if (lhs->modified != rhs->modified)
        return lhs->modified < rhs->modified ? 1 : -1;
    return strcasecmp(lhs->name, rhs->name);
}

bool scan_tab() {
    g_count = 0;
    const bool index_primary = !g_secondary && g_tab == 1 &&
        !reader_cloud_pending() && !reader_cloud_conflict_pending();
    bool index_complete = index_primary;
    if (index_primary) reader_storage_begin_shelf_index();
    ensure_dir(g_secondary ? "/sdcard/Books2" : "/sdcard/Books");
    ensure_dir(tab_folder(g_tab));
    DIR* dir = opendir(tab_folder(g_tab));
    if (!dir) return false;
    for (dirent* entry = readdir(dir); entry; entry = readdir(dir)) {
        if (entry->d_name[0] == '.') continue;
        bool epub = false;
        if (!supported_name(entry->d_name, &epub)) continue;
        if (g_count == g_capacity && !grow_books()) {
            index_complete = false;
            break;
        }
        BookEntry& book = g_books[g_count];
        memset(&book, 0, sizeof(book));
        const int n = snprintf(book.path, sizeof(book.path), "%s/%s",
                               tab_folder(g_tab), entry->d_name);
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(book.path)) continue;
        struct stat st = {};
        if (stat(book.path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        display_name(entry->d_name, book.name, sizeof(book.name));
        uint64_t numeric = 0;
        if (!reader_storage_book_id(book.path, &numeric, book.id)) {
            index_complete = false;
            continue;
        }
        if (index_complete && !reader_storage_add_shelf_book(numeric, entry->d_name))
            index_complete = false;
        book.open_order = reader_storage_open_order_load(book.id);
        book.opened_at = reader_storage_open_time_load(book.id);
        if (!book.opened_at) {
            char state_path[544];
            snprintf(state_path, sizeof(state_path),
                     g_secondary
                         ? "/sdcard/t2/data/s2/books/%s/state.bin"
                         : "/sdcard/t2/data/books/%s/state.bin",
                     book.id);
            struct stat state_st = {};
            if (stat(state_path, &state_st) == 0 && state_st.st_mtime > 0)
                book.opened_at = static_cast<uint64_t>(state_st.st_mtime);
        }
        // FAT timestamps on old cards can carry a bogus year. Do not present
        // those as a decades-old reading event; a real open will replace this
        // fallback with an RTC timestamp in opened.bin.
        const uint64_t now = sysmode_rtc_timestamp();
        const uint64_t ten_years = 10ULL * 365ULL * 86400ULL;
        if (!now || book.opened_at > now ||
            now - book.opened_at > ten_years)
            book.opened_at = 0;
        book.modified = static_cast<int64_t>(st.st_mtime);
        book.epub = epub;
        ++g_count;
        loading_ui_poll();
        delay(0);
    }
    closedir(dir);
    if (index_complete) reader_storage_finish_shelf_index();
    if (g_count > 1)
        qsort(g_books, g_count, sizeof(BookEntry), compare_books);
    if (g_selected > g_count) g_selected = g_count;
    g_page = g_selected / kPerPage;
    return true;
}

void fit_ellipsis(const char* source, char* out, size_t out_size,
                  int max_width) {
    if (!out || out_size == 0) return;
    out[0] = 0;
    if (!source || max_width <= 0) return;
    if (utf8font_measure_text(source) <= max_width) {
        strncpy(out, source, out_size - 1);
        out[out_size - 1] = 0;
        return;
    }
    const char* dots = "...";
    const int dots_w = utf8font_measure_text(dots);
    const char* p = source;
    size_t used = 0;
    int width = 0;
    while (*p) {
        const uint8_t len = utf8_char_length(static_cast<uint8_t>(*p));
        if (!len) { ++p; continue; }
        int advance = get_glyph_adv_width(decode_utf8_to_codepoint(p, len));
        if (advance < 0) advance = 0;
        if (width + advance + dots_w > max_width ||
            used + len + 4 > out_size) break;
        memcpy(out + used, p, len);
        used += len;
        width += advance;
        p += len;
    }
    out[used] = 0;
    if (used + 4 <= out_size) memcpy(out + used, dots, 4);
}

bool prepare_cover(const BookEntry& book, char* out, size_t out_size) {
    if (!book.epub || !book.id[0]) return false;
    if (thumbnail_failure_cached(book.id)) return false;
    ensure_dir("/sdcard/temp");
    ensure_dir(reader_storage_cache_root());
    char dir[544];
    snprintf(dir, sizeof(dir), "%s/%s", reader_storage_cache_root(), book.id);
    if (!ensure_dir(dir)) return false;
    char stem[544];
    snprintf(stem, sizeof(stem), "%s/shelf-cover-%dx%d", dir,
             kCoverW - 2 * kCoverFrame, kCoverH - 2 * kCoverFrame);
    const char* extensions[] = {".jpg", ".png"};
    for (const char* ext : extensions) {
        const int n = snprintf(out, out_size, "%s%s", stem, ext);
        struct stat st = {};
        if (n > 0 && static_cast<size_t>(n) < out_size &&
            stat(out, &st) == 0 && S_ISREG(st.st_mode)) return true;
    }
    out[0] = 0;
    const bool ok = epub_cover_extract(book.path, stem, out, out_size);
    if (!ok) thumbnail_failure_store(book.id, "extract");
    return ok;
}

void cover_ready_path(const BookEntry& book, char* out, size_t out_size) {
    snprintf(out, out_size, "%s/%s/shelf-cover.ready", reader_storage_cache_root(),
             book.id);
}

bool cover_ready(const BookEntry& book) {
    if (!book.epub || !book.id[0] || thumbnail_failure_cached(book.id))
        return true;
    char path[544];
    cover_ready_path(book, path, sizeof(path));
    struct stat st = {};
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

void mark_cover_ready(const BookEntry& book) {
    char path[544];
    cover_ready_path(book, path, sizeof(path));
    FILE* file = fopen(path, "wb");
    if (file) fclose(file);
}

bool visible_page_needs_cover_index() {
    const int start = g_page * kPerPage;
    const int end = min(g_count, start + kPerPage);
    for (int i = start; i < end; ++i) {
        if (!cover_ready(g_books[i])) return true;
    }
    return false;
}

void draw_cover_name(const BookEntry& book, int x, int y) {
    char source[272];
    snprintf(source, sizeof(source), "%s.%s", book.name,
             book.epub ? "EPUB" : "TXT");
    const FontIndexHeader* font = utf8font_header();
    const int line_h = font ? max(1, static_cast<int>(font->glyph_height)) : 80;
    const int left = x + 24;
    const int right = x + kCoverW - 24;
    const int max_lines = max(1, min(6, (kCoverH - 48) / line_h));
    const int max_width = right - left;
    const char* dots = "...";
    const int dots_w = utf8font_measure_text(dots);
    char label[272] = {};
    size_t used = 0;
    int line = 0;
    int width = 0;
    bool truncated = false;
    for (const char* p = source; *p;) {
        const uint8_t len = utf8_char_length(static_cast<uint8_t>(*p));
        if (!len) { ++p; continue; }
        int advance = get_glyph_adv_width(decode_utf8_to_codepoint(p, len));
        if (advance < 0) advance = 0;
        if (width > 0 && width + advance > max_width) {
            ++line;
            width = 0;
        }
        if (line >= max_lines || used + len + 4 > sizeof(label)) {
            truncated = true;
            break;
        }
        if (line == max_lines - 1 && p[len] &&
            width + advance + dots_w > max_width) {
            truncated = true;
            break;
        }
        memcpy(label + used, p, len);
        used += len;
        width += advance;
        p += len;
    }
    label[used] = 0;
    if (truncated && used + 4 <= sizeof(label)) memcpy(label + used, dots, 4);
    const int lines = min(line + 1, max_lines);
    const int text_y = y + max(24, (kCoverH - lines * line_h) / 2);
    utf8font_drawSentance_buf(label, left, text_y, right, line_h,
                              g_disp->currentBuffer(), screen_w(), screen_h());
}

void draw_cover(const BookEntry& book, int x, int y) {
    char cover[544] = {};
    bool rendered = false;
    if (prepare_cover(book, cover, sizeof(cover))) {
        const int old_rotation = img_get_rotation();
        img_set_rotation(90);
        img_set_force_linear_gray(app_settings_gallery_default_linear_gray());
        img_set_floyd_steinberg(app_settings_gallery_floyd_steinberg());
        img_set_force_fullscreen(false);
        img_set_target_rect(x + kCoverFrame, y + kCoverFrame,
                            kCoverW - 2 * kCoverFrame,
                            kCoverH - 2 * kCoverFrame);
        const char* ext = strrchr(cover, '.');
        rendered = ext && strcasecmp(ext, ".png") == 0
            ? img_show_png_cached(*g_disp, cover)
            : img_show_jpg_cached(*g_disp, cover);
        img_clear_target_rect();
        img_set_force_fullscreen(true);
        img_set_force_linear_gray(false);
        img_set_floyd_steinberg(false);
        img_set_rotation(old_rotation);
        if (!rendered) thumbnail_failure_store(book.id, "render");
        else mark_cover_ready(book);
    }
    if (!rendered) draw_cover_name(book, x, y);
    for (int inset = 0; inset < kCoverFrame; ++inset)
        g_disp->drawRect(x + inset, y + inset, kCoverW - inset * 2,
                         kCoverH - inset * 2, BBEP_BLACK);
}

void draw_add_file_card(int x, int y) {
    for (int inset = 0; inset < kCoverFrame; ++inset)
        g_disp->drawRect(x + inset, y + inset, kCoverW - inset * 2,
                         kCoverH - inset * 2, BBEP_BLACK);
    const int center_x = x + kCoverW / 2;
    const int center_y = y + kCoverH / 2;
    const int arm = 75;
    const int thickness = 8;
    g_disp->fillRect(center_x - arm, center_y - thickness / 2,
                     arm * 2, thickness, BBEP_BLACK);
    g_disp->fillRect(center_x - thickness / 2, center_y - arm,
                     thickness, arm * 2, BBEP_BLACK);
    const char* label = "添加文件";
    const int label_w = utf8font_measure_text(label);
    utf8font_drawSingleLine_buf(
        label, x + max(0, (kCoverW - label_w) / 2), y + kCoverH + 10,
        x + kCoverW, kTitleH, g_disp->currentBuffer(), screen_w(),
        screen_h());
}

void draw_tabs() {
    const FontIndexHeader* font = utf8font_header();
    const int font_h = font ? font->glyph_height : 80;
    const int text_y = kTabStripTop + max(0, (kTabH - font_h) / 2);
    for (int i = 0; i < 3; ++i) {
        const int text_w = utf8font_measure_text(kTabLabels[i]);
        const int text_x = tab_center(i) - text_w / 2;
        if (i == g_tab) {
            g_disp->fillRect(tab_left(i) + 2, kTabStripTop,
                             tab_width(i) - 4, kTabH,
                             BBEP_BLACK);
            utf8font_drawSingleLine_inverted_buf(
                kTabLabels[i], text_x, text_y,
                tab_left(i) + tab_width(i), font_h,
                g_disp->currentBuffer(), screen_w(), screen_h());
        } else {
            utf8font_drawSingleLine_buf(kTabLabels[i], text_x, text_y,
                                        tab_left(i) + tab_width(i), font_h,
                                        g_disp->currentBuffer(), screen_w(),
                                        screen_h());
        }
    }
}

void draw_back_row() {
    const char* label = "返回";
    const int width = utf8font_measure_text(label);
    const FontIndexHeader* font = utf8font_header();
    const int font_h = font ? font->glyph_height : 80;
    const int text_y = kBackY + max(0, (kBackH - font_h) / 2);
    utf8font_drawSingleLine_buf(label, (screen_w() - width) / 2, text_y,
                                screen_w() - kMarginX, font_h,
                                g_disp->currentBuffer(), screen_w(),
                                screen_h());
    // Draw the rules last. Glyph bitmaps include white background pixels and
    // can otherwise erase a rule when font offsets touch the row boundary.
    g_disp->fillRect(kMarginX, kBackY, screen_w() - 2 * kMarginX, 2,
                     BBEP_BLACK);
    g_disp->fillRect(kMarginX, kBackY + kBackH - 2,
                     screen_w() - 2 * kMarginX, 2, BBEP_BLACK);
}

void format_opened_ago(uint64_t opened_at, char* out, size_t out_size) {
    if (!out || out_size == 0) return;
    if (!opened_at) {
        snprintf(out, out_size, "未打开");
        return;
    }
    const uint64_t now = sysmode_rtc_timestamp();
    if (!now || now <= opened_at) {
        snprintf(out, out_size, "刚刚");
        return;
    }
    const uint64_t seconds = now - opened_at;
    const uint64_t minutes = seconds / 60;
    const uint64_t hours = seconds / 3600;
    const uint64_t days = seconds / 86400;
    if (minutes < 1) snprintf(out, out_size, "刚刚");
    else if (hours < 1)
        snprintf(out, out_size, "%llum前", (unsigned long long)minutes);
    else if (days < 1)
        snprintf(out, out_size, "%lluh%llum前",
                 (unsigned long long)hours,
                 (unsigned long long)(minutes % 60));
    else if (days < 7)
        snprintf(out, out_size, "%llud%lluh前",
                 (unsigned long long)days,
                 (unsigned long long)(hours % 24));
    else if (days < 30)
        snprintf(out, out_size, "%lluw%llud前",
                 (unsigned long long)(days / 7),
                 (unsigned long long)(days % 7));
    else if (days < 365)
        snprintf(out, out_size, "%llum%llud前",
                 (unsigned long long)(days / 30),
                 (unsigned long long)(days % 30));
    else
        snprintf(out, out_size, "%lluy%llum前",
                 (unsigned long long)(days / 365),
                 (unsigned long long)((days % 365) / 30));
}

void draw_footer() {
    const int y = screen_h() - 102;
    const int mv = sysmode_read_battery_mv();
    char battery[16], time_text[16], page[32];
    sysmode_format_footer_battery(battery, sizeof(battery), mv);
    sysmode_format_rtc_time(time_text, sizeof(time_text));
    const int pages = (slot_count() + kPerPage - 1) / kPerPage;
    snprintf(page, sizeof(page), "%d/%d", pages ? g_page + 1 : 0, pages);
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

void draw_focus(uint8_t color) {
    int x = 0, y = 0, w = 0, h = 0;
    if (g_focus == FOCUS_BOOK) {
        const int visible = g_selected - g_page * kPerPage;
        if (visible < 0 || visible >= kPerPage) return;
        x = card_x(visible) - kSelectionPad;
        y = card_y(visible) - kSelectionPad;
        w = kCoverW + 2 * kSelectionPad;
        h = kCoverH + kTitleH + kTimeH + 2 * kSelectionPad;
    } else if (g_focus == FOCUS_BACK) {
        x = kMarginX;
        y = kBackY + 8;
        w = screen_w() - 2 * kMarginX;
        h = kBackH - 16;
    } else if (g_focus == FOCUS_TAB) {
        x = tab_left(g_tab_cursor) + 10;
        y = kTabStripTop + 8;
        w = tab_width(g_tab_cursor) - 20;
        h = kTabH - 16;
    }
    for (int inset = 0; inset < kSelectionWidth; ++inset)
        g_disp->drawRect(x + inset, y + inset, w - inset * 2,
                         h - inset * 2, color);
    const bool on_black_tab = g_focus == FOCUS_TAB && g_tab_cursor == g_tab;
    // Cleanup belongs to erasure, not to showing the focus. The active tab
    // has an inverted white frame: expand only its return to black.
    if (on_black_tab && color == BBEP_BLACK)
        g_disp->seed1bppPreviousWhiteFrameMask(
            x, y, w, h, kSelectionWidth);
    else if (!on_black_tab && color == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(
            x, y, w, h, kSelectionWidth);
}

void partial_logical_x(int left, int right) {
    // Focus bounds use a right-exclusive endpoint. The rotated conversion
    // includes the neighboring scan line at each endpoint.
    if (left > right) { const int t = left; left = right; right = t; }
    left = max(0, left);
    right = min(screen_w() - 1, right);
    if (right < left) return;
    int start = 0, end = g_disp->height() - 1;
    const int rotation = g_disp->getRotation();
    if (rotation == 90 || rotation == 270) {
        start = screen_w() - right - 1;
        end = screen_w() - left;
    }
    g_disp->partialUpdate(false, max(0, start), min(screen_w() - 1, end));
}

void focus_bounds(Focus focus, int selected, int page, int* left, int* right) {
    if (focus == FOCUS_BOOK) {
        const int visible = selected - page * kPerPage;
        *left = card_x(visible) - kSelectionPad;
        *right = *left + kCoverW + 2 * kSelectionPad;
    } else if (focus == FOCUS_BACK) {
        *left = kMarginX;
        *right = screen_w() - kMarginX;
    } else {
        *left = tab_left(g_tab_cursor) + 10;
        *right = tab_left(g_tab_cursor) + tab_width(g_tab_cursor) - 10;
    }
}

uint8_t focus_frame_color(bool visible) {
    if (g_focus == FOCUS_TAB && g_tab_cursor == g_tab)
        return visible ? BBEP_WHITE : BBEP_BLACK;
    return visible ? BBEP_BLACK : BBEP_WHITE;
}

void refresh_focus(Focus old_focus, int old_selected, int old_page) {
    int l0, r0, l1, r1;
    focus_bounds(old_focus, old_selected, old_page, &l0, &r0);
    // Redraw old as white first, then current black.
    Focus current_focus = g_focus;
    int current_selected = g_selected;
    int current_page = g_page;
    g_focus = old_focus; g_selected = old_selected; g_page = old_page;
    draw_focus(focus_frame_color(false));
    g_focus = current_focus; g_selected = current_selected; g_page = current_page;
    draw_focus(focus_frame_color(true));
    focus_bounds(g_focus, g_selected, g_page, &l1, &r1);
    partial_logical_x(min(l0, l1) - 1, max(r0, r1) + 1);
}

void draw_tab_shift_line(int tab, uint8_t color) {
    const int x = tab_left(tab) + 20;
    const int y = tab_strip_bottom() + 8;
    const int w = tab_width(tab) - 40;
    if (color == BBEP_WHITE) {
        // Erase the solid underline plus its one-pixel perimeter. Seed the
        // history too, so even already-white neighbors receive cleanup pulses.
        g_disp->fillRect(x - 1, y - 1, w + 2, 9, BBEP_WHITE);
        g_disp->seed1bppPreviousBlackRect(x - 1, y - 1, w + 2, 9);
    } else {
        g_disp->fillRect(x, y, w, 7, color);
    }
}

void refresh_tab_cursor(int old_cursor) {
    const int current = g_tab_cursor;
    g_disp->setMode(BB_MODE_1BPP);
    g_tab_cursor = old_cursor;
    draw_focus(old_cursor == g_tab ? BBEP_BLACK : BBEP_WHITE);
    const int old_left = tab_left(old_cursor) + 10;
    const int old_right = tab_left(old_cursor) + tab_width(old_cursor) - 10;
    g_tab_cursor = current;
    draw_focus(current == g_tab ? BBEP_WHITE : BBEP_BLACK);
    const int new_left = tab_left(current) + 10;
    const int new_right = tab_left(current) + tab_width(current) - 10;
    if (app_is_shift()) {
        draw_tab_shift_line(old_cursor, BBEP_WHITE);
        draw_tab_shift_line(current, BBEP_BLACK);
    }
    partial_logical_x(min(old_left, new_left) - 1,
                      max(old_right, new_right) + 1);
}

void draw_page_4bpp() {
    g_disp->setMode(BB_MODE_4BPP);
    g_disp->fillScreen(0x0f);
    if (g_secondary) {
        const FontIndexHeader* font = utf8font_header();
        const int font_h = font ? font->glyph_height : 80;
        utf8font_drawSingleLine_buf(
            "S2", 25, kTabStripTop, kTabStripLeft - 30, font_h,
            g_disp->currentBuffer(), screen_w(), screen_h());
    }
    draw_tabs();
    draw_back_row();
    const int start = g_page * kPerPage;
    const int end = min(slot_count(), start + kPerPage);
    for (int i = start; i < end; ++i) {
        const int visible = i - start;
        const int x = card_x(visible);
        const int y = card_y(visible);
        if (i == g_count) {
            draw_add_file_card(x, y);
            continue;
        }
        draw_cover(g_books[i], x, y);
        char title[256];
        fit_ellipsis(g_books[i].name, title, sizeof(title), kCoverW);
        const int title_w = utf8font_measure_text(title);
        utf8font_drawSingleLine_buf(title, x + max(0, (kCoverW - title_w) / 2),
                                    y + kCoverH + 10, x + kCoverW,
                                    kTitleH, g_disp->currentBuffer(),
                                    screen_w(), screen_h());
        char opened[48];
        format_opened_ago(g_books[i].opened_at, opened, sizeof(opened));
        const int opened_w = utf8font_measure_text(opened);
        utf8font_drawSingleLine_buf(
            opened, x + max(0, (kCoverW - opened_w) / 2),
            y + kCoverH + kTitleH, x + kCoverW, kTimeH,
            g_disp->currentBuffer(), screen_w(), screen_h());
        t2_btn_capture_poll();
        loading_ui_poll();
    }
    draw_footer();
}

void refresh_full() {
    if (!g_disp) return;
    t2_btn_capture_begin();
    loading_ui_begin();
    if (visible_page_needs_cover_index())
        loading_ui_promote(LOADING_UI_COVER_INDEX);
    img_cache_batch_begin();
    draw_page_4bpp();
    loading_ui_take_shown();
    g_disp->fullUpdate(CLEAR_FAST, false);
    img_cache_batch_end();
    loading_ui_end();
    g_disp->begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);
    // The active tab was physically rendered as a black 4bpp rectangle. Seed
    // that small known region into both 1bpp planes so the first white focus
    // frame produces a real black->white partial transition.
    g_disp->seed1bppOverlayBlackRect(tab_left(g_tab) + 2, kTabStripTop,
                                     tab_width(g_tab) - 4, kTabH);
    draw_focus(focus_frame_color(true));
    int left, right;
    focus_bounds(g_focus, g_selected, g_page, &left, &right);
    if (app_is_shift() && g_focus == FOCUS_TAB) {
        const int mode_left = tab_left(g_tab_cursor) + 20;
        const int mode_right = tab_left(g_tab_cursor) +
                               tab_width(g_tab_cursor) - 20;
        draw_tab_shift_line(g_tab_cursor, BBEP_BLACK);
        left = min(left, mode_left);
        right = max(right, mode_right);
    }
    partial_logical_x(left - 1, right + 1);
    t2_btn_capture_end();
    if (app_is_shift()) sysmode_refresh_shift_indicator(*g_disp);
}

void switch_tab_to(int tab) {
    if (tab < 0 || tab > 2 || tab == g_tab) return;
    g_tab = tab;
    g_tab_cursor = tab;
    g_selected = 0;
    g_page = 0;
    loading_ui_begin();
    scan_tab();
    refresh_full();
    loading_ui_end();
}

} // namespace

void app_bookshelf_init(FASTEPD& disp) {
    g_disp = &disp;
    configure_layout();
}

bool app_bookshelf_open(bool secondary) {
    if (!g_disp) return false;
    g_secondary = secondary;
    reader_storage_set_secondary(secondary);
    ensure_dir(g_secondary ? "/sdcard/Books2" : "/sdcard/Books");
    for (int tab = 0; tab < 3; ++tab) ensure_dir(tab_folder(tab));
    g_tab = 1;
    g_tab_cursor = g_tab;
    g_selected = 0;
    g_page = 0;
    g_focus = FOCUS_BOOK;
    loading_ui_begin();
    if (!scan_tab()) {
        loading_ui_end();
        return false;
    }
    refresh_full();
    loading_ui_end();
    return true;
}

bool app_bookshelf_is_secondary() { return g_secondary; }

void app_bookshelf_close() {
    free(g_books);
    g_books = nullptr;
    g_count = g_capacity = 0;
    g_selected = g_page = 0;
}

void app_bookshelf_refresh() {
    loading_ui_begin();
    char selected_id[17] = {};
    if (g_focus == FOCUS_BOOK && g_selected >= 0 && g_selected < g_count)
        strncpy(selected_id, g_books[g_selected].id, sizeof(selected_id) - 1);
    scan_tab();
    if (selected_id[0]) {
        for (int i = 0; i < g_count; ++i) {
            if (strcmp(g_books[i].id, selected_id) == 0) {
                g_selected = i;
                g_page = i / kPerPage;
                break;
            }
        }
    }
    refresh_full();
    loading_ui_end();
}

void app_bookshelf_move_horizontal(int delta) {
    if (!delta || !g_disp) return;
    if (g_focus == FOCUS_BOOK) {
        const int old_selected = g_selected;
        const int old_page = g_page;
        if (delta < 0 && g_selected == 0) {
            g_focus = FOCUS_BACK;
            refresh_focus(FOCUS_BOOK, old_selected, old_page);
            return;
        }
        const int slots = slot_count();
        g_selected = ((g_selected + delta) % slots + slots) % slots;
        g_page = g_selected / kPerPage;
        if (g_page != old_page) refresh_full();
        else refresh_focus(FOCUS_BOOK, old_selected, old_page);
    } else if (g_focus == FOCUS_BACK) {
        const Focus old = g_focus;
        g_focus = delta < 0 ? FOCUS_TAB : FOCUS_BOOK;
        if (g_focus == FOCUS_TAB) g_tab_cursor = g_tab;
        refresh_focus(old, g_selected, g_page);
    } else if (!app_is_shift() && delta > 0) {
        const Focus old = g_focus;
        g_focus = FOCUS_BACK;
        refresh_focus(old, g_selected, g_page);
    }
}

bool app_bookshelf_move_vertical(int delta) {
    if (!delta || !g_disp) return false;
    if (g_focus == FOCUS_TAB) {
        const int old_cursor = g_tab_cursor;
        g_tab_cursor = ((g_tab_cursor + delta) % 3 + 3) % 3;
        if (g_tab_cursor != old_cursor) refresh_tab_cursor(old_cursor);
        return false;
    }
    if (g_focus != FOCUS_BOOK) return false;
    const int old_selected = g_selected;
    const int old_page = g_page;
    const int target_unclamped = g_selected + delta * kColumns;
    if (target_unclamped < 0) {
        g_focus = FOCUS_BACK;
        refresh_focus(FOCUS_BOOK, old_selected, old_page);
        return true;
    }
    int target = target_unclamped;
    if (target < 0) target = 0;
    if (target >= slot_count()) target = slot_count() - 1;
    if (target == g_selected) return false;
    g_selected = target;
    g_page = g_selected / kPerPage;
    if (g_page != old_page) refresh_full();
    else refresh_focus(FOCUS_BOOK, old_selected, old_page);
    return false;
}

void app_bookshelf_shift_changed(bool enabled) {
    if (!g_disp) return;
    if (g_focus == FOCUS_TAB) {
        g_disp->setMode(BB_MODE_1BPP);
        draw_tab_shift_line(g_tab_cursor, enabled ? BBEP_BLACK : BBEP_WHITE);
        partial_logical_x(kTabStripLeft, tab_strip_right());
    }
    sysmode_refresh_shift_indicator(*g_disp);
}

BookshelfEnterResult app_bookshelf_enter() {
    if (g_focus == FOCUS_BACK) return BOOKSHELF_RETURN;
    if (g_focus == FOCUS_TAB) {
        if (g_tab_cursor != g_tab) switch_tab_to(g_tab_cursor);
        // Confirming the already active tab is deliberately a reserved no-op.
        return BOOKSHELF_STAY;
    }
    if (g_focus == FOCUS_BOOK && g_selected == g_count)
        return BOOKSHELF_ADD_FILE;
    return g_count > 0 ? BOOKSHELF_OPEN_BOOK : BOOKSHELF_STAY;
}

const char* app_bookshelf_selected_path() {
    return g_focus == FOCUS_BOOK && g_selected >= 0 && g_selected < g_count
        ? g_books[g_selected].path : "";
}
