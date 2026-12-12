#include "app_reader.h"
#include "app_launcher.h"
#include "app_bookshelf.h"
#include "app_file_set.h"
#include "app_gallery.h"
#include "app_image_set.h"
#include "app_reader_menu.h"
#include "app_reader_txt.h"
#include "app_reader_txt_set.h"
#include "app_settings.h"
#include "reader_document.h"
#include "reader_storage.h"
#include "sd.h"
#include "sysmode.h"
#include "img.h"
#include "btn.h"
#include "loading_ui.h"
#include "FastEPD.h"
#include "power.h"
#include "page_screenshot.h"
#include "ui_layout.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <string.h>
#include <sys/stat.h>

static FASTEPD* g_disp = nullptr;
static AppMode g_mode = APP_MODE_LAUNCHER;
static uint8_t g_btn_prev = 0x0F;
static bool g_shift = false;
static uint32_t g_last_shift_press_ms = 0;
static AppMode g_reader_return_mode = APP_MODE_MENU;
static AppMode g_file_set_return_mode = APP_MODE_MENU;
static bool g_bookshelf_file_browser = false;
static bool g_file_browser_secondary = false;
static AppMode g_image_set_return_mode = APP_MODE_GALLERY;

static void close_image_set(ImageSetResult result) {
    if (result == IMAGE_SET_STAY) return;
    image_set_close();
    g_shift = false;
    app_set_mode(g_image_set_return_mode);
    if (g_image_set_return_mode == APP_MODE_GALLERY) {
        app_gallery_refresh();
    } else if (g_image_set_return_mode == APP_MODE_READER) {
        reader_document_set_reading_active(true);
        reader_document_show_current();
    }
    g_btn_prev = t2_btnReadAll() & 0x0F;
}

static void close_file_set(bool reload_directory) {
    file_set_close();
    g_shift = false;
    if (g_file_set_return_mode == APP_MODE_BOOKSHELF) {
        app_set_mode(APP_MODE_BOOKSHELF);
        app_bookshelf_refresh();
        g_btn_prev = t2_btnReadAll() & 0x0F;
        return;
    }
    app_set_mode(APP_MODE_MENU);
    if (reload_directory) {
        char path[512];
        strncpy(path, sd_dir_path(), sizeof(path) - 1);
        path[sizeof(path) - 1] = 0;
        menu_reader_open(path);
    } else {
        menu_reader_refresh();
    }
    g_btn_prev = t2_btnReadAll() & 0x0F;
}

static void promote_new_book_index(const char* path) {
    uint64_t numeric_id = 0;
    char book_id[17] = {};
    if (!reader_storage_book_id(path, &numeric_id, book_id)) return;
    char index_path[128];
    snprintf(index_path, sizeof(index_path),
             "%s/%s/pages.idx", reader_storage_cache_root(), book_id);
    struct stat st = {};
    const bool missing = stat(index_path, &st) != 0 || !S_ISREG(st.st_mode);
    if (missing)
        loading_ui_promote(LOADING_UI_BOOK_INDEX, path);
}

static void handle_file_set_result(FileSetResult result) {
    if (result == FILE_SET_CLOSE) close_file_set(false);
    else if (result == FILE_SET_CLOSE_REFRESH) close_file_set(true);
}

static void ensure_reader_folders() {
    static const char* const paths[] = {
        "/Books", "/Books/Inbox", "/Books/Shelf", "/Books/Finished",
    };
    for (const char* path : paths) {
        if (!SD_MMC.exists(path) && !SD_MMC.mkdir(path))
            Serial.printf("APP: cannot create reader folder %s\n", path);
    }
}

static void return_to_launcher() {
    menu_reader_close();
    g_shift = false;
    g_bookshelf_file_browser = false;
    g_file_browser_secondary = false;
    app_gallery_close();
    reader_storage_set_secondary(false);
    app_set_mode(APP_MODE_LAUNCHER);
    app_launcher_show();
    g_btn_prev = t2_btnReadAll() & 0x0F;
}

static bool show_bookshelf(bool secondary) {
    app_bookshelf_close();
    g_shift = false;
    g_bookshelf_file_browser = false;
    g_file_browser_secondary = false;
    app_set_mode(APP_MODE_BOOKSHELF);
    if (app_bookshelf_open(secondary)) {
        g_btn_prev = t2_btnReadAll() & 0x0F;
        return true;
    }
    return false;
}

static void return_to_primary_bookshelf() {
    if (show_bookshelf(false)) return;
    reader_storage_set_secondary(false);
    app_set_mode(APP_MODE_MENU);
    menu_reader_open("/Books");
    g_btn_prev = t2_btnReadAll() & 0x0F;
}

static void enter_secondary_bookshelf() {
    if (show_bookshelf(true)) return;
    Serial.println("bookshelf: S2 open failed, returning to primary");
    return_to_primary_bookshelf();
}

static void open_bookshelf_file_browser(bool secondary) {
    app_bookshelf_close();
    g_shift = false;
    g_bookshelf_file_browser = true;
    g_file_browser_secondary = secondary;
    reader_storage_set_secondary(secondary);
    app_set_mode(APP_MODE_MENU);
    if (menu_reader_open("/")) {
        g_btn_prev = t2_btnReadAll() & 0x0F;
        return;
    }
    Serial.println("bookshelf: add-file browser open failed");
    show_bookshelf(secondary);
}

static void folder_up_or_launcher() {
    if (menu_reader_up()) return;
    if (g_bookshelf_file_browser) {
        const bool secondary = g_file_browser_secondary;
        menu_reader_close();
        show_bookshelf(secondary);
    } else {
        return_to_launcher();
    }
}

static void open_launcher_item(AppLauncherItem item) {
    switch (item) {
        case APP_LAUNCHER_FOLDER:
            app_set_mode(APP_MODE_MENU);
            menu_reader_open("/");
            break;
        case APP_LAUNCHER_READER:
            ensure_reader_folders();
            g_shift = false;
            app_set_mode(APP_MODE_BOOKSHELF);
            if (!app_bookshelf_open(false)) {
                app_set_mode(APP_MODE_MENU);
                menu_reader_open("/Books");
            }
            break;
        case APP_LAUNCHER_GALLERY:
            app_set_mode(APP_MODE_GALLERY);
            if (!app_gallery_open()) return_to_launcher();
            break;
        case APP_LAUNCHER_SETTINGS:
            g_shift = false;
            app_set_mode(APP_MODE_SET);
            app_settings_open();
            break;
        case APP_LAUNCHER_NETWORK:
            g_shift = false;
            app_set_mode(APP_MODE_SET);
            app_network_transfer_open();
            break;
        default:
            break;
    }
}

static void open_launcher_item_settings(AppLauncherItem item) {
    g_shift = false;
    app_set_mode(APP_MODE_SET);
    switch (item) {
        case APP_LAUNCHER_READER:
            app_settings_open_section(APP_SETTINGS_READER);
            break;
        case APP_LAUNCHER_GALLERY:
            app_settings_open_section(APP_SETTINGS_GALLERY);
            break;
        case APP_LAUNCHER_FOLDER:
            app_settings_open_section(APP_SETTINGS_FOLDER);
            break;
        case APP_LAUNCHER_NETWORK:
            app_network_transfer_open();
            break;
        case APP_LAUNCHER_SETTINGS:
        default:
            app_settings_open();
            break;
    }
}

static void move_reader_with_shift(int delta) {
    if (!delta) return;
    bool moved = false;
    // Keep SHIFT active throughout synchronous navigation. The reader already
    // suppresses next-page rendering in this state, including captured input.
    if (reader_document_chapter_count() > 0) {
        moved = reader_document_move_chapters(delta);
    } else {
        const int current = reader_document_current_page();
        const int total = reader_document_total_pages();
        if (total <= 0) return;
        int64_t target = (int64_t)current + (int64_t)delta * 10;
        if (target < 0) target = 0;
        if (target >= total) target = total - 1;
        if (target != current) {
            reader_document_move_pages((int)target - current);
            moved = reader_document_current_page() != current;
        }
    }
    if (moved) {
        reader_txt_invalidate_pre_render();
        sysmode_refresh_shift_indicator(*g_disp);
    }
}

enum ImageType : uint8_t {
    IMAGE_TYPE_NONE,
    IMAGE_TYPE_JPG,
    IMAGE_TYPE_PNG,
};

static ImageType g_image_type = IMAGE_TYPE_NONE;
static char g_image_path[544] = {};
static AppMode g_image_return_mode = APP_MODE_MENU;

static void clear_current_image() {
    g_image_type = IMAGE_TYPE_NONE;
    g_image_path[0] = 0;
}

static bool render_current_image() {
    if (!g_disp || g_image_type == IMAGE_TYPE_NONE || !g_image_path[0]) {
        return false;
    }

    loading_ui_begin();
    g_disp->setMode(BB_MODE_4BPP);
    g_disp->fillScreen(0x0F);
    image_set_apply(g_image_path, 0,
                    app_settings_gallery_default_linear_gray(),
                    app_settings_gallery_default_fullscreen(),
                    app_settings_gallery_floyd_steinberg());
    // Decode once, then keep this 4bpp frame unchanged through refresh/write.
    img_cache_batch_begin(g_disp->currentBuffer());
    const bool decoded = g_image_type == IMAGE_TYPE_JPG
        ? img_show_jpg_cached(*g_disp, g_image_path)
        : img_show_png_cached(*g_disp, g_image_path);
    img_set_force_linear_gray(false);
    img_set_floyd_steinberg(false);
    if (!decoded) {
        const int error = img_get_last_error();
        img_draw_error_placeholder(*g_disp, g_image_path, error);
        Serial.printf("IMG: placeholder err=%d %s\n", error, g_image_path);
    }
    loading_ui_take_shown();
    // Cache availability only changes loading time. Finish the image with one
    // black/white clearing cycle after either loading path.
    g_disp->fullUpdate(CLEAR_FAST, false);
    img_cache_batch_end();
    g_disp->backupPlane();
    loading_ui_end();
    return true;
}

static bool open_image(const char* path, ImageType type,
                       AppMode return_mode = APP_MODE_MENU) {
    if (!path || !path[0]) return false;
    strncpy(g_image_path, path, sizeof(g_image_path) - 1);
    g_image_path[sizeof(g_image_path) - 1] = 0;
    g_image_type = type;
    g_image_return_mode = return_mode;

    img_set_cache_variant(nullptr);
    image_set_apply(g_image_path, 0,
                    app_settings_gallery_default_linear_gray(),
                    app_settings_gallery_default_fullscreen(),
                    app_settings_gallery_floyd_steinberg());
    img_clear_target_rect();
    const bool cache_ready = img_cache_ready(g_image_path);
    const bool gallery_loading = return_mode == APP_MODE_GALLERY;
    // Cover the complete gallery transition with one loading cycle so the LED
    // also blinks while a ready cache is restored.
    if (gallery_loading) loading_ui_begin();

    if (gallery_loading && cache_ready) {
        // A cache hit does not need the long text overlay. Give it a visible
        // full-screen black loading transition.
        t2_btn_capture_begin();
        g_disp->setMode(BB_MODE_4BPP);
        g_disp->fillScreen(0x00);
        g_disp->fullUpdate(CLEAR_BLACK, true);
        g_disp->backupPlane();
        t2_btn_capture_end();
        Serial.printf("IMG: pre-clear BLACK cache=hit %s\n", g_image_path);
    }
    // On a cache miss, keep the gallery/file list physically visible until
    // the contrast loading overlay is drawn. The completed image owns the
    // final clearing cycle; preparing its white RAM canvas does not refresh.
    app_set_mode(APP_MODE_IMAGE);
    const bool rendered = render_current_image();
    if (gallery_loading) loading_ui_end();
    return rendered;
}

static void save_reader_screenshot() {
    if (!g_disp || !reader_document_is_open()) return;

    // SHIFT+MID reads the retained displayed page. The small footer overlay
    // preserves the next page in the work arena and never enters the PNG.
    const uint8_t* frame = reader_document_current_frame();
    g_shift = false;
    sysmode_show_reader_action_indicator(*g_disp, "saving");

    if (!frame) {
        // Low-memory fallback: keep screenshot support if the second frame
        // could not be allocated. Only this fallback overwrites the next page.
        reader_txt_invalidate_pre_render();
        g_disp->setMode(BB_MODE_4BPP);
        g_disp->fillScreen(0x0f);
        reader_document_render_screenshot();
        frame = g_disp->currentBuffer();
    }
    char saved_path[640] = {};
    const bool saved = page_screenshot_save(
        *g_disp, frame, reader_document_title(),
        reader_document_current_page() + 1, saved_path, sizeof(saved_path));

    sysmode_show_reader_action_indicator(*g_disp, "");
    Serial.printf("screenshot: result=%s path=%s\n",
                  saved ? "ok" : "failed", saved_path);

    // Screenshot input may have interrupted the next-page render. Once PNG
    // saving and footer cleanup finish, rebuild only a missing future frame.
    // Synchronize the release before capture starts, as when leaving SHIFT.
    g_btn_prev = t2_btnReadAll() & 0x0F;
    sysmode_sync_button_state(g_btn_prev);
    reader_document_pre_render();
}

static void return_from_image() {
    const AppMode target = g_image_return_mode;
    clear_current_image();
    app_set_mode(target);
    if (target == APP_MODE_GALLERY) app_gallery_refresh();
    else menu_reader_refresh();
}

static void rotate_current_image(int delta) {
    img_set_rotation(img_get_rotation() + delta);
    image_set_store_angle(g_image_path, img_get_rotation(),
                          app_settings_gallery_default_linear_gray(),
                          app_settings_gallery_default_fullscreen(),
                          app_settings_gallery_floyd_steinberg());
    Serial.printf("IMG: rotate %s -> %d deg\n",
                  delta > 0 ? "left" : "right", img_get_rotation());
    if (!render_current_image()) {
        Serial.printf("IMG: rotate/render failed %s\n", g_image_path);
        return_from_image();
    }
}

void app_reader_init(FASTEPD& disp) {
    g_disp = &disp;
    g_mode = APP_MODE_LAUNCHER;
    g_btn_prev = 0x0F;
    g_shift = false;
    clear_current_image();

    disp.setMode(BB_MODE_1BPP);

    const UiLayout ui = ui_layout(disp.width(), disp.height());
    const int menu_x = ui.px(120);
    const int settings_x = ui.px(400);
    const int menu_y = ui.px(50);
    const int menu_right = disp.width() - ui.px(40);
    // Keep the current 80px body font and its 100px UI row height on both
    // panels. Only non-font geometry scales for ED103TC2.
    constexpr int line_height = 100;

    menu_reader_init(disp, menu_x, menu_y, menu_right, line_height);
    if (!menu_reader_is_1bpp()) menu_reader_toggle_mode();
    app_launcher_init(disp);
    app_bookshelf_init(disp);
    app_gallery_init(disp);
    image_set_init(disp, settings_x, menu_y, menu_right, line_height);
    app_launcher_show();

    // Discard button taps captured during the first launcher refresh.
    uint16_t ignored_up = 0;
    uint16_t ignored_down = 0;
    t2_btn_capture_take(&ignored_up, &ignored_down);

    // 阅读器设置菜单（居中列表，复用主菜单布局参数）
    reader_txt_set_init(disp, settings_x, menu_y, menu_right, line_height);
    file_set_init(disp, settings_x, menu_y, menu_right, line_height);
    app_settings_init(disp, settings_x, menu_y, menu_right, line_height);

    // 同步当前按钮状态，避免进入时残留按键触发误操作
    //g_btn_prev = t2_btnReadAll() & 0x0F;
}

AppMode app_get_mode() { return g_mode; }

bool app_close_book_for_sleep() {
    const bool leaving_reader = g_mode == APP_MODE_READER || g_mode == APP_MODE_BOOK_SET;
    if (!reader_document_close()) return false;
    if (g_mode == APP_MODE_BOOK_SET) reader_txt_set_close();
    if (!leaving_reader) return true;
    if (g_reader_return_mode == APP_MODE_BOOKSHELF && app_bookshelf_is_secondary()) {
        return_to_primary_bookshelf();
    } else {
        app_set_mode(g_reader_return_mode);
    }
    return true;
}

bool app_deep_sleep_timeout_allowed() {
    return !app_settings_blocks_deep_sleep_timeout();
}

bool app_is_reader_mode() { return g_mode == APP_MODE_READER; }

void app_restore_after_cancelled_sleep() {
    if (!g_disp) return; // Boot screen has not entered the application yet.
    switch (g_mode) {
        case APP_MODE_LAUNCHER: app_launcher_show(); break;
        case APP_MODE_MENU: menu_reader_refresh(); break;
        case APP_MODE_READER: reader_document_show_current(); break;
        case APP_MODE_BOOK_SET: reader_txt_set_refresh(); break;
        case APP_MODE_SET: app_settings_refresh(); break;
        case APP_MODE_IMAGE: render_current_image(); break;
        case APP_MODE_FILE_SET: file_set_refresh(); break;
        case APP_MODE_BOOKSHELF: app_bookshelf_refresh(); break;
        case APP_MODE_GALLERY: app_gallery_refresh(); break;
        case APP_MODE_IMAGE_SET: image_set_refresh(); break;
    }
}

void app_set_mode(AppMode mode) {
    const bool was_reading = g_mode == APP_MODE_READER;
    g_mode = mode;
    const bool reading = mode == APP_MODE_READER;
    if (was_reading != reading) reader_document_set_reading_screen(reading);
    g_btn_prev = 0x0F;
}

bool app_is_shift()     { return g_shift; }
void app_toggle_shift() { g_shift = !g_shift; }

int app_refresh_reading_page(FASTEPD& disp, int clear_mode) {
    const int rc = disp.fullUpdate(clear_mode, false);
    if (!app_is_shift()) disp.einkPower(0);
    return rc;
}

// ── 边沿检测 ──
static inline bool btn_released(uint8_t mask, uint8_t cur, uint8_t prev) {
    return ((prev & mask) == 0) && ((cur & mask) != 0);
}

static void leave_book_settings() {
    reader_txt_set_close();
    if (g_reader_return_mode == APP_MODE_BOOKSHELF && app_bookshelf_is_secondary()) {
        return_to_primary_bookshelf();
        return;
    }
    app_set_mode(g_reader_return_mode);
    if (g_reader_return_mode == APP_MODE_BOOKSHELF)
        app_bookshelf_refresh();
    else
        menu_reader_refresh();
    g_btn_prev = t2_btnReadAll() & 0x0F;
}

static void handle_txt_set_action(TxtSetAction act) {
    switch (act) {
        case TXT_SET_SHUTDOWN:
            power_request_deep_sleep();
            break;
        case TXT_SET_RETURN:
        case TXT_SET_BOOKMARK_READ:
            reader_txt_set_close();
            app_set_mode(APP_MODE_READER);
            reader_document_set_reading_active(true);
            reader_document_show_current();
            g_btn_prev = t2_btnReadAll() & 0x0F;
            break;
        case TXT_SET_TOC_READ:
            // The TOC jump renders the target page synchronously.
            reader_txt_set_close();
            app_set_mode(APP_MODE_READER);
            reader_document_set_reading_active(true);
            g_btn_prev = t2_btnReadAll() & 0x0F;
            break;
        case TXT_SET_REBUILD: {
            loading_ui_set_default_name(reader_document_name());
            loading_ui_begin();
            loading_ui_promote(LOADING_UI_BOOK_INDEX,
                               reader_document_name());
            const bool rebuilt = reader_document_rebuild_index();
            if (rebuilt) {
                reader_txt_set_close();
                app_set_mode(APP_MODE_READER);
                g_disp->setMode(BB_MODE_4BPP);
                g_disp->fillScreen(0x0f);
                reader_document_render();
                loading_ui_take_shown();
                if (app_refresh_reading_page(*g_disp, CLEAR_FAST) == BBEP_SUCCESS)
                    reader_document_capture_current_frame();
                g_disp->backupPlane();
                reader_document_set_reading_active(true);
                reader_document_pre_render();
            } else if (!reader_document_position_valid()) {
                reader_document_close();
                leave_book_settings();
                sysmode_show_reader_action_indicator(*g_disp, "Rebuild failed");
            } else {
                reader_txt_set_refresh();
                sysmode_show_reader_action_indicator(*g_disp, "Save failed");
            }
            loading_ui_end();
            g_btn_prev = t2_btnReadAll() & 0x0F;
            break;
        }
        case TXT_SET_EXIT:
            if (reader_document_close()) leave_book_settings();
            else sysmode_show_reader_action_indicator(*g_disp, "Save failed");
            break;
        default:
            break;
    }
}

static bool open_reader_document(const char* full_path,
                                 ReaderDocumentType doc_type,
                                 AppMode return_mode) {
    if (!full_path || !reader_document_can_open(doc_type)) return false;
    // Load the reading fonts before the book validates or builds its page index.
    app_settings_apply_reader_fonts();
    g_reader_return_mode = return_mode;
    app_set_mode(APP_MODE_READER);
    g_disp->setMode(BB_MODE_4BPP);
    const ReaderViewport viewport = {
        READER_DEFAULT_MARGIN_LEFT,
        READER_DEFAULT_MARGIN_TOP,
        g_disp->width() - READER_DEFAULT_MARGIN_LEFT -
            READER_DEFAULT_MARGIN_RIGHT,
        READER_DEFAULT_LINE_HEIGHT,
    };
    t2_btn_capture_begin();
    loading_ui_set_default_name(full_path);
    loading_ui_begin();
    promote_new_book_index(full_path);
    const uint32_t started = millis();
    if (!reader_document_open(*g_disp, full_path, doc_type, viewport)) {
        loading_ui_end();
        t2_btn_capture_end();
        reader_document_close();
        app_set_mode(return_mode);
        return false;
    }
    g_disp->fillScreen(0x0f);
    reader_document_render();
    loading_ui_take_shown();
    if (app_refresh_reading_page(*g_disp, CLEAR_FAST) == BBEP_SUCCESS)
        reader_document_capture_current_frame();
    g_disp->backupPlane();
    loading_ui_end();
    t2_btn_capture_end();
    reader_document_set_reading_active(true);
    Serial.printf("DOC: bookshelf visible-total=%lums\n",
                  (unsigned long)(millis() - started));
    if (g_shift) {
        reader_txt_invalidate_pre_render();
        sysmode_refresh_shift_indicator(*g_disp);
    } else if (!t2_btn_capture_pending()) {
        reader_document_pre_render();
    }
    return true;
}

// ── 统一按钮入口 ──
void app_handle_btn(uint8_t btn_state) {
    uint8_t cur = btn_state & 0x0F;
    uint8_t prev = g_btn_prev;
    g_btn_prev = cur;
    // With release-triggered input, the all-released state may contain the
    // action edge. Ignore it only when it was already released last sample.
    if (cur == 0x0F && prev == 0x0F) return;

    // ── 圆形 SHIFT/BACK 键 ──
    if (btn_released(BTN_BACK, cur, prev)) {
        if (g_mode == APP_MODE_LAUNCHER) {
            app_toggle_shift();
            sysmode_refresh_shift_indicator(*g_disp);
            return;
        }
        if (g_mode == APP_MODE_IMAGE) {
            return_from_image();
            return;
        }
        if (g_mode == APP_MODE_GALLERY) {
            app_toggle_shift();
            sysmode_refresh_shift_indicator(*g_disp);
            return;
        }
        if (g_mode == APP_MODE_IMAGE_SET) {
            close_image_set(image_set_back());
            return;
        }
        if (g_mode == APP_MODE_READER) {
            const uint32_t now = millis();
            if (g_last_shift_press_ms != 0 &&
                (uint32_t)(now - g_last_shift_press_ms) < 250) return;
            g_last_shift_press_ms = now;
            app_toggle_shift();
            sysmode_refresh_shift_indicator(*g_disp);
            // Synchronize before pre-render's button capture starts, so the
            // SHIFT release cannot be replayed after this synchronous work.
            g_btn_prev = t2_btnReadAll() & 0x0F;
            sysmode_sync_button_state(g_btn_prev);
            if (!g_shift) reader_document_pre_render();
            return;
        }
        if (g_mode == APP_MODE_BOOK_SET) {
            // 设置里的圆形键始终返回阅读，不切换 SHIFT 状态。
            handle_txt_set_action(TXT_SET_RETURN);
            return;
        }
        if (g_mode == APP_MODE_FILE_SET) {
            handle_file_set_result(file_set_back());
            return;
        }
        if (g_mode == APP_MODE_SET) {
            if (app_settings_back()) {
                app_settings_close();
                return_to_launcher();
            }
            return;
        }
        if (g_mode == APP_MODE_BOOKSHELF) {
            app_toggle_shift();
            app_bookshelf_shift_changed(g_shift);
            return;
        }
        app_toggle_shift();
        sysmode_refresh_shift_indicator(*g_disp);
        return;
    }

    // ── 以下按钮受 shift 影响 ──

    if (btn_released(BTN_UP, cur, prev)) {
        switch (g_mode) {
            case APP_MODE_LAUNCHER:
                app_launcher_select_prev();
                g_btn_prev = t2_btnReadAll() & 0x0F;
                break;
            case APP_MODE_IMAGE:
                rotate_current_image(90);
                break;
            case APP_MODE_GALLERY:
                if (g_shift) app_gallery_move_row(-1);
                else app_gallery_move(-1);
                break;
            case APP_MODE_IMAGE_SET:
                image_set_move(-1);
                break;
            case APP_MODE_READER:
                if (g_shift)
                    move_reader_with_shift(-1);
                else
                    reader_document_prev_page();
                break;
            case APP_MODE_MENU:
                if (g_shift) menu_reader_page_up();
                else         menu_reader_select_prev();
                break;
            case APP_MODE_BOOK_SET:
                handle_txt_set_action(reader_txt_set_select_prev());
                break;
            case APP_MODE_FILE_SET:
                handle_file_set_result(file_set_move_selection(-1));
                break;
            case APP_MODE_BOOKSHELF:
                if (g_shift) {
                    if (app_bookshelf_move_vertical(-1)) {
                        g_shift = false;
                        app_bookshelf_shift_changed(false);
                    }
                } else {
                    app_bookshelf_move_horizontal(-1);
                }
                break;
            case APP_MODE_SET:
                app_settings_select_prev(g_shift);
                break;
        }
    }

    if (btn_released(BTN_DOWN, cur, prev)) {
        switch (g_mode) {
            case APP_MODE_LAUNCHER:
                app_launcher_select_next();
                g_btn_prev = t2_btnReadAll() & 0x0F;
                break;
            case APP_MODE_IMAGE:
                rotate_current_image(-90);
                break;
            case APP_MODE_GALLERY:
                if (g_shift) app_gallery_move_row(1);
                else app_gallery_move(1);
                break;
            case APP_MODE_IMAGE_SET:
                image_set_move(1);
                break;
            case APP_MODE_READER:
                if (g_shift)
                    move_reader_with_shift(1);
                else
                    reader_document_next_page();
                break;
            case APP_MODE_MENU:
                if (g_shift) menu_reader_page_down();
                else         menu_reader_select_next();
                break;
            case APP_MODE_BOOK_SET:
                handle_txt_set_action(reader_txt_set_select_next());
                break;
            case APP_MODE_FILE_SET:
                handle_file_set_result(file_set_move_selection(1));
                break;
            case APP_MODE_BOOKSHELF:
                if (g_shift) {
                    if (app_bookshelf_move_vertical(1)) {
                        g_shift = false;
                        app_bookshelf_shift_changed(false);
                    }
                } else {
                    app_bookshelf_move_horizontal(1);
                }
                break;
            case APP_MODE_SET:
                app_settings_select_next(g_shift);
                break;
        }
    }

    if (btn_released(BTN_OK, cur, prev)) {
        switch (g_mode) {
            case APP_MODE_LAUNCHER:
                if (g_shift)
                    open_launcher_item_settings(app_launcher_selected());
                else
                    open_launcher_item(app_launcher_selected());
                g_btn_prev = t2_btnReadAll() & 0x0F;
                break;
            case APP_MODE_IMAGE:
                return_from_image();
                break;
            case APP_MODE_GALLERY: {
                if (g_shift) {
                    const char* path = app_gallery_selected_path();
                    if (path && path[0] && image_set_open(
                            path, 0,
                            app_settings_gallery_default_linear_gray(),
                            app_settings_gallery_default_fullscreen(), true,
                            app_settings_gallery_floyd_steinberg())) {
                        g_shift = false;
                        g_image_set_return_mode = APP_MODE_GALLERY;
                        app_set_mode(APP_MODE_IMAGE_SET);
                    }
                    break;
                }
                const GalleryEnterResult result = app_gallery_enter();
                if (result == GALLERY_RETURN_LAUNCHER) {
                    return_to_launcher();
                } else if (result == GALLERY_OPEN_IMAGE) {
                    const char* path = app_gallery_selected_path();
                    const char* ext = path ? strrchr(path, '.') : nullptr;
                    const ImageType type = ext && strcasecmp(ext, ".png") == 0
                        ? IMAGE_TYPE_PNG : IMAGE_TYPE_JPG;
                    if (!open_image(path, type, APP_MODE_GALLERY)) {
                        app_set_mode(APP_MODE_GALLERY);
                        app_gallery_refresh();
                    }
                }
                break;
            }
            case APP_MODE_READER:
                if (g_shift) {
                    save_reader_screenshot();
                    g_btn_prev = t2_btnReadAll() & 0x0F;
                    return;
                }
                g_shift = false;
                reader_document_set_reading_active(false);
                app_set_mode(APP_MODE_BOOK_SET);
                reader_txt_set_open();
                g_btn_prev = t2_btnReadAll() & 0x0F;
                return;

            case APP_MODE_BOOK_SET: {
                handle_txt_set_action(reader_txt_set_enter());
                break;
            }

            case APP_MODE_FILE_SET:
                handle_file_set_result(file_set_enter());
                break;

            case APP_MODE_IMAGE_SET:
                close_image_set(image_set_enter());
                break;

            case APP_MODE_BOOKSHELF: {
                const BookshelfEnterResult result = app_bookshelf_enter();
                if (result == BOOKSHELF_RETURN) {
                    if (app_bookshelf_is_secondary()) {
                        return_to_primary_bookshelf();
                    } else if (g_shift) {
                        enter_secondary_bookshelf();
                    } else {
                        app_bookshelf_close();
                        return_to_launcher();
                    }
                    break;
                }
                if (result == BOOKSHELF_ADD_FILE) {
                    open_bookshelf_file_browser(
                        app_bookshelf_is_secondary());
                    break;
                }
                if (g_shift) {
                    const char* selected = app_bookshelf_selected_path();
                    if (selected && selected[0]) {
                        g_shift = false;
                        g_file_set_return_mode = APP_MODE_BOOKSHELF;
                        app_set_mode(APP_MODE_FILE_SET);
                        if (!file_set_open(selected)) close_file_set(false);
                        break;
                    }
                }
                if (result == BOOKSHELF_OPEN_BOOK) {
                    const char* path = app_bookshelf_selected_path();
                    const ReaderDocumentType type =
                        reader_document_detect_type(path);
                    Serial.printf("DOC: bookshelf opening type=%d %s\n",
                                  (int)type, path ? path : "");
                    if (!open_reader_document(path, type,
                                              APP_MODE_BOOKSHELF)) {
                        app_set_mode(APP_MODE_BOOKSHELF);
                        app_bookshelf_refresh();
                    }
                }
                break;
            }

            case APP_MODE_MENU:
                if (g_bookshelf_file_browser &&
                    menu_reader_selected_index() > 0 &&
                    !menu_reader_selected_is_dir()) {
                    const char* selected = menu_reader_selected_path();
                    if (reader_document_detect_type(selected) ==
                        READER_DOCUMENT_NONE) {
                        Serial.printf("file-set: unsupported add file %s\n",
                                      selected);
                        break;
                    }
                    char full[544];
                    snprintf(full, sizeof(full), "/sdcard%s", selected);
                    g_shift = false;
                    g_file_set_return_mode = APP_MODE_MENU;
                    app_set_mode(APP_MODE_FILE_SET);
                    if (!file_set_open(full)) close_file_set(false);
                    break;
                }
                if (g_shift) {
                    if (menu_reader_selected_index() > 0 &&
                        !menu_reader_selected_is_dir()) {
                        const char* selected = menu_reader_selected_path();
                        if (reader_document_detect_type(selected) ==
                            READER_DOCUMENT_NONE) {
                            Serial.printf("file-set: unsupported file %s\n",
                                          selected);
                            break;
                        }
                        char full[544];
                        snprintf(full, sizeof(full), "/sdcard%s", selected);
                        g_shift = false;
                        g_file_set_return_mode = APP_MODE_MENU;
                        app_set_mode(APP_MODE_FILE_SET);
                        if (!file_set_open(full)) close_file_set(false);
                    } else {
                        folder_up_or_launcher();
                    }
                } else {
                    int sel = menu_reader_selected_index();
                    int n   = menu_reader_count();
                    if (sel == 0) {
                        folder_up_or_launcher();
                    } else if (menu_reader_selected_is_dir()) {
                        menu_reader_enter();
                    } else {
                        const char* path = menu_reader_selected_path();
                        const char* ext = strrchr(path, '.');
                        if (!ext) break;

                        if (strcasecmp(ext, ".jpg") == 0 ||
                            strcasecmp(ext, ".jpeg") == 0)
                        {
                            char full[544];
                            snprintf(full, sizeof(full), "/sdcard%s", path);
                            Serial.printf("IMG: opening %s\n", full);
                            // ── 图片旋转入口：0=原始朝向(默认), 90/180/270 ──
                            if (!open_image(full, IMAGE_TYPE_JPG)) {
                                clear_current_image();
                                Serial.printf("IMG: 打开失败 %s\n", full);
                                app_set_mode(APP_MODE_MENU);
                                menu_reader_refresh();
                            }
                        }
                        else if (strcasecmp(ext, ".png") == 0)
                        {
                            char full[544];
                            snprintf(full, sizeof(full), "/sdcard%s", path);
                            Serial.printf("IMG: opening %s\n", full);
                            // ── 图片旋转入口：0=原始朝向(默认), 90/180/270 ──
                            if (!open_image(full, IMAGE_TYPE_PNG)) {
                                clear_current_image();
                                Serial.printf("IMG: 打开失败 %s\n", full);
                                app_set_mode(APP_MODE_MENU);
                                menu_reader_refresh();
                            }
                        }
                        else
                        {
                            const ReaderDocumentType doc_type =
                                reader_document_detect_type(path);
                            if (doc_type == READER_DOCUMENT_NONE) {
                                Serial.printf("FILE: unsupported ext=%s path=%s\n", ext, path);
                                break;
                            }
                            if (!reader_document_can_open(doc_type)) {
                                Serial.printf("DOC: backend unavailable type=%d path=%s\n",
                                              (int)doc_type, path);
                                break;
                            }
                            char full[544];
                            snprintf(full, sizeof(full), "/sdcard%s", path);
                            Serial.printf("DOC: opening type=%d %s\n", (int)doc_type, full);
                            app_settings_apply_reader_fonts();
                            g_reader_return_mode = APP_MODE_MENU;
                            app_set_mode(APP_MODE_READER);
                            g_disp->setMode(BB_MODE_4BPP);
                            const ReaderViewport viewport = {
                                READER_DEFAULT_MARGIN_LEFT,
                                READER_DEFAULT_MARGIN_TOP,
                                g_disp->width() - READER_DEFAULT_MARGIN_LEFT -
                                    READER_DEFAULT_MARGIN_RIGHT,
                                READER_DEFAULT_LINE_HEIGHT,
                            };
                            t2_btn_capture_begin();
                            loading_ui_set_default_name(full);
                            loading_ui_begin();
                            promote_new_book_index(full);
                            const uint32_t doc_start = millis();
                            if (reader_document_open(*g_disp, full, doc_type, viewport)) {
                                const uint32_t open_ms = millis() - doc_start;
                                const uint32_t render_start = millis();
                                g_disp->fillScreen(0x0f);
                                reader_document_render();
                                const uint32_t render_ms = millis() - render_start;
                                const uint32_t update_start = millis();
                                loading_ui_take_shown();
                                if (app_refresh_reading_page(*g_disp, CLEAR_FAST) == BBEP_SUCCESS)
                                    reader_document_capture_current_frame();
                                const uint32_t update_ms = millis() - update_start;
                                g_disp->backupPlane();
                                loading_ui_end();
                                Serial.printf(
                                    "DOC: timing open=%lums render=%lums "
                                    "display-update=%lums visible-total=%lums\n",
                                    (unsigned long)open_ms,
                                    (unsigned long)render_ms,
                                    (unsigned long)update_ms,
                                    (unsigned long)(millis() - doc_start));
                                t2_btn_capture_end();
                                reader_document_set_reading_active(true);
                                if (!t2_btn_capture_pending()) {
                                    reader_document_pre_render();
                                }
                            } else {
                                loading_ui_end();
                                t2_btn_capture_end();
                                Serial.printf("DOC: open failed type=%d %s\n",
                                              (int)doc_type, full);
                                reader_document_close();
                                app_set_mode(APP_MODE_MENU);
                                menu_reader_refresh();
                            }
                        }
                    }
                }
                break;

            case APP_MODE_SET:
                if (app_settings_enter()) {
                    app_settings_close();
                    return_to_launcher();
                }
                break;
        }
    }
}

void app_process_captured_buttons() {
    if (!g_disp) return;

    // A refresh started by one batch can collect another batch. Limit the
    // chain so continuously pressing buttons cannot monopolize the loop.
    for (int batch = 0; batch < 4; ++batch) {
        uint16_t up = 0, down = 0;
        t2_btn_capture_take(&up, &down);
        const int delta = (int)down - (int)up;
        if (delta == 0) break;

        power_note_user_activity();
        const uint8_t physical = t2_btnReadAll() & 0x0F;
        // This release was already recorded by the slow-update capture path.
        // Synchronize both edge trackers so the main loop cannot replay it.
        g_btn_prev = physical;
        sysmode_sync_button_state(physical);
        if (g_mode == APP_MODE_LAUNCHER) {
            app_launcher_move_selection(delta);
        } else if (g_mode == APP_MODE_MENU) {
            if (g_shift) menu_reader_goto_page(menu_reader_current_page() + delta);
            else menu_reader_move_selection(delta);
        } else if (g_mode == APP_MODE_READER) {
            if (g_shift)
                move_reader_with_shift(delta);
            else
                reader_document_move_pages(delta);
        } else if (g_mode == APP_MODE_BOOK_SET) {
            handle_txt_set_action(reader_txt_set_move_selection(delta));
        } else if (g_mode == APP_MODE_FILE_SET) {
            handle_file_set_result(file_set_move_selection(delta));
        } else if (g_mode == APP_MODE_BOOKSHELF) {
            if (g_shift) {
                if (app_bookshelf_move_vertical(delta)) {
                    g_shift = false;
                    app_bookshelf_shift_changed(false);
                }
            } else {
                app_bookshelf_move_horizontal(delta);
            }
        } else if (g_mode == APP_MODE_SET) {
            app_settings_move_selection(delta);
        } else if (g_mode == APP_MODE_GALLERY) {
            app_gallery_move(delta);
        } else if (g_mode == APP_MODE_IMAGE_SET) {
            image_set_move(delta);
        }
    }
}
