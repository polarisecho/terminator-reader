#include "reader_document.h"
#include "app_settings.h"
#include "app_settings.h"

#include "app_reader_epub.h"
#include "app_reader_txt.h"
#include "epub_metadata.h"
#include "loading_ui.h"
#include "reader_storage.h"
#include "reader_cloud.h"
#include "reader_page_buffer.h"
#include "reader_footer_overlay.h"
#include "sysmode.h"
#include "FastEPD.h"
#include "vectorfont.h"
#include "utf8font.h"
#include "esp_heap_caps.h"

#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr uint32_t POSITION_FLAG_COVER = 1U;
constexpr uint32_t BOOKMARK_EMPTY = 0xffffffffU;
constexpr uint32_t SAVE_AFTER_PAGE_CHANGES = 5;
ReaderPageBuffer g_current_frame;
FASTEPD* g_frame_display = nullptr;
bool g_keep_current_frame = false;
bool g_reading_screen = false;

bool set_visible_tracking(FASTEPD& disp, int footer_px) {
    if (disp.enableVisibleTracking(footer_px)) return true;
    utf8font_trim_glyph_cache();
    if (disp.enableVisibleTracking(footer_px)) return true;
    Serial.printf("reader: visible tracking allocation failed (footer=%d)\n", footer_px);
    return false;
}

void reserve_current_frame(FASTEPD& disp) {
    if (g_reading_screen && !set_visible_tracking(disp, READER_VISIBLE_FOOTER_PX))
        return;
    const size_t frame_bytes = (size_t)disp.width() * disp.height() / 2;
    constexpr size_t vector_limit = 2 * 1024 * 1024;
    const bool has_vector = reader_txt_has_vector_styles();
    auto vector_headroom = [&]() -> size_t {
        const size_t live = vectorfont_memory().current_bytes;
        return has_vector && live < vector_limit ? vector_limit - live : 0;
    };
    auto room_for_current = [&]() {
        return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >=
            frame_bytes + vector_headroom();
    };
    if (!room_for_current()) utf8font_trim_glyph_cache();
    g_keep_current_frame = room_for_current() && g_current_frame.reserve(disp);
    if (!g_keep_current_frame && g_reading_screen) set_visible_tracking(disp, 0);
    Serial.printf("reader: PSRAM free=%u largest=%u current-frame=%s vector-headroom=%u\n",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
        g_keep_current_frame ? "retained" : "skipped", (unsigned)vector_headroom());
}

struct ReaderBackend {
    void (*init)(FASTEPD&, int, int, int, int);
    void (*set_storage_id)(const char*);
    bool (*open)(const char*);
    void (*close)();
    void (*next_page)();
    void (*prev_page)();
    void (*move_pages)(int);
    void (*render)();
    void (*show_current)();
    void (*pre_render)();
    int (*current_page)();
    int (*total_pages)();
    int (*chapter_count)();
    int (*current_chapter)();
    bool (*move_chapters)(int);
    int (*toc_count)();
    const char* (*toc_title)(int);
    int (*toc_depth)(int);
    int (*toc_page)(int);
    int (*current_toc)();
    bool (*toc_jump)(int);
    uint32_t (*current_offset)();
    uint32_t (*position_flags)();
    bool (*restore_location)(uint32_t, uint32_t);
    bool (*jump_location)(uint32_t, uint32_t);
    int (*page_for_location)(uint32_t, uint32_t);
    bool (*rebuild_index)();
};

int no_chapters() { return 0; }
int no_current_chapter() { return -1; }
bool cannot_move_chapters(int) { return false; }
const char* no_toc_title(int) { return ""; }
int no_toc_value(int) { return -1; }
bool cannot_jump_toc(int) { return false; }
uint32_t no_position_flags() { return 0; }

bool txt_restore_location(uint32_t offset, uint32_t) {
    return reader_txt_restore_offset(offset);
}
bool txt_jump_location(uint32_t offset, uint32_t) {
    return reader_txt_jump_offset(offset);
}
int txt_page_for_location(uint32_t offset, uint32_t) {
    return reader_txt_page_for_offset(offset);
}

const ReaderBackend kTxtBackend = {
    reader_txt_init,
    reader_txt_set_storage_id,
    reader_txt_open,
    reader_txt_close,
    reader_txt_next_page,
    reader_txt_prev_page,
    reader_txt_move_pages,
    reader_txt_render,
    reader_txt_show_current,
    reader_txt_pre_render,
    reader_txt_current_page,
    reader_txt_total_pages,
    no_chapters,
    no_current_chapter,
    cannot_move_chapters,
    no_chapters,
    no_toc_title,
    no_toc_value,
    no_toc_value,
    no_current_chapter,
    cannot_jump_toc,
    reader_txt_current_offset,
    no_position_flags,
    txt_restore_location,
    txt_jump_location,
    txt_page_for_location,
    reader_txt_rebuild_index,
};

const ReaderBackend kEpubBackend = {
    reader_epub_init,
    reader_epub_set_storage_id,
    reader_epub_open,
    reader_epub_close,
    reader_epub_next_page,
    reader_epub_prev_page,
    reader_epub_move_pages,
    reader_epub_render,
    reader_epub_show_current,
    reader_epub_pre_render,
    reader_epub_current_page,
    reader_epub_total_pages,
    reader_epub_chapter_count,
    reader_epub_current_chapter,
    reader_epub_move_chapters,
    reader_epub_toc_count,
    reader_epub_toc_title,
    reader_epub_toc_depth,
    reader_epub_toc_page,
    reader_epub_current_toc,
    reader_epub_toc_jump,
    reader_epub_current_offset,
    reader_epub_position_flags,
    reader_epub_restore_location,
    reader_epub_jump_location,
    reader_epub_page_for_location,
    reader_epub_rebuild_index,
};

const ReaderBackend* g_backend = nullptr;
ReaderDocumentType g_type = READER_DOCUMENT_NONE;
char g_document_name[512] = {};
char g_document_filename[256] = {};
char g_document_title[256] = {};
char g_book_id[17] = {};
ReaderPersistentState g_state = {};
uint64_t g_total_reading_seconds = 0;

bool g_reading_active = false;
uint64_t g_open_reading_seconds = 0;
uint64_t g_session_started_rtc = 0;
uint64_t g_session_excluded_seconds = 0;
uint64_t g_session_carried_seconds = 0;
uint64_t g_inactive_started_rtc = 0;
uint32_t g_page_changes_since_save = 0;
bool g_daily_enabled = false;
bool g_primary_document = false;
bool g_position_valid = false;
uint64_t g_daily_checkpoint_rtc = 0;

constexpr uint64_t MIN_DAILY_TIMESTAMP = 946684800ULL; // 2000-01-01
constexpr uint64_t DAILY_BOUNDARY_OFFSET = 5ULL * 3600ULL;

const ReaderBackend* backend_for(ReaderDocumentType type) {
    switch (type) {
        case READER_DOCUMENT_TXT: return &kTxtBackend;
        case READER_DOCUMENT_EPUB: return &kEpubBackend;
        default: return nullptr;
    }
}

void reset_state(uint64_t book_id) {
    memset(&g_state, 0, sizeof(g_state));
    g_state.book_id = book_id;
    for (int i = 0; i < READER_BOOKMARK_COUNT; ++i) {
        g_state.bookmark_offsets[i] = BOOKMARK_EMPTY;
        g_state.bookmark_flags[i] = 0;
    }
}

uint64_t reading_clock_seconds() {
    return sysmode_rtc_timestamp();
}

bool valid_daily_timestamp(uint64_t timestamp) {
    return timestamp >= MIN_DAILY_TIMESTAMP;
}

uint32_t reading_day_number(uint64_t timestamp) {
    return static_cast<uint32_t>(
        (timestamp - DAILY_BOUNDARY_OFFSET) / 86400ULL);
}

void commit_daily_until(uint64_t now) {
    if (!g_daily_enabled || !g_reading_active ||
        !valid_daily_timestamp(g_daily_checkpoint_rtc)) return;
    if (!valid_daily_timestamp(now) || now <= g_daily_checkpoint_rtc) {
        // An invalid/backward RTC interval is never written. If the clock has
        // become valid again, start a fresh interval from the new value.
        g_daily_checkpoint_rtc = valid_daily_timestamp(now) ? now : 0;
        return;
    }

    uint64_t cursor = g_daily_checkpoint_rtc;
    while (cursor < now) {
        const uint32_t day = reading_day_number(cursor);
        const uint64_t next_boundary =
            (static_cast<uint64_t>(day) + 1ULL) * 86400ULL +
            DAILY_BOUNDARY_OFFSET;
        const uint64_t end = min(now, next_boundary);
        if (!reader_storage_daily_add(g_book_id, day, end - cursor,
                                      g_document_title,
                                      g_document_filename)) {
            Serial.printf("reader-daily: save failed day=%lu id=%s\n",
                          static_cast<unsigned long>(day), g_book_id);
            return;
        }
        cursor = end;
        // Advance after every successful slice so a failure after a 05:00
        // boundary cannot duplicate the earlier day's already-saved time.
        g_daily_checkpoint_rtc = cursor;
    }
}

uint64_t session_reading_seconds(uint64_t now) {
    if (g_session_started_rtc == 0 || now < g_session_started_rtc)
        return g_open_reading_seconds + g_session_carried_seconds;

    uint64_t excluded = g_session_excluded_seconds;
    if (!g_reading_active && g_inactive_started_rtc != 0 &&
        now > g_inactive_started_rtc) {
        excluded += now - g_inactive_started_rtc;
    }

    const uint64_t elapsed = now - g_session_started_rtc;
    if (excluded > elapsed) excluded = elapsed;
    return g_open_reading_seconds + g_session_carried_seconds + elapsed - excluded;
}

void resume_reading_at(uint64_t now) {
    if (g_session_started_rtc == 0) {
        g_session_started_rtc = now;
        g_reading_active = true;
        g_daily_checkpoint_rtc = valid_daily_timestamp(now) ? now : 0;
        return;
    }
    if (!g_reading_active && g_inactive_started_rtc != 0 &&
        now > g_inactive_started_rtc) {
        g_session_excluded_seconds += now - g_inactive_started_rtc;
    }
    g_inactive_started_rtc = 0;
    g_reading_active = true;
    g_daily_checkpoint_rtc = valid_daily_timestamp(now) ? now : 0;
}

bool save_state_internal(const char* reason) {
    if (!g_backend || !g_book_id[0] || !g_position_valid) return false;
    const uint64_t reading_seconds =
        session_reading_seconds(reading_clock_seconds());

    ReaderPersistentState next = g_state;
    next.position_offset = g_backend->current_offset();
    next.position_flags = g_backend->position_flags();
    // Always overwrite from the open-session RTC baseline. Repeated five-page
    // saves never add rounded slices to the value saved by the previous slice.
    next.reading_seconds = reading_seconds;
    if (!reader_storage_state_save(g_book_id, next)) {
        Serial.printf("reader-state: save failed reason=%s id=%s\n",
                      reason, g_book_id);
        return false;
    }
    g_state = next;

    bool saved = true;
    if(!reader_storage_is_secondary()){
        ReaderBookSnapshot snapshot={};snapshot.state=next;
        snapshot.page_index = reader_document_current_page();
        snapshot.total_pages = reader_document_total_pages();
        snprintf(snapshot.book_id,sizeof(snapshot.book_id),"%s",g_book_id);
        snprintf(snapshot.title,sizeof(snapshot.title),"%s",reader_document_title());
        for(int i=0;i<READER_BOOKMARK_COUNT;++i)snapshot.bookmark_pages[i]=-1;
        if(!reader_storage_snapshot_save(snapshot)){
            Serial.println("reader-state: cloud snapshot save failed");
            saved = false;
        }
        else reader_storage_book_touch(g_book_id,sysmode_rtc_timestamp());
    }
    const uint64_t session_added = reading_seconds >= g_open_reading_seconds
        ? reading_seconds - g_open_reading_seconds : 0;
    if (!reader_storage_total_time_save(g_total_reading_seconds +
                                        session_added)) {
        Serial.println("reader-state: global time save failed");
        saved = false;
    }
    commit_daily_until(reading_clock_seconds());
    if (saved) g_page_changes_since_save = 0;
    return saved;
}

void note_navigation(int changed_pages) {
    if (!g_backend || changed_pages <= 0) return;
    if (!g_reading_active) resume_reading_at(reading_clock_seconds());
    g_page_changes_since_save += (uint32_t)changed_pages;
    if (g_page_changes_since_save >= SAVE_AFTER_PAGE_CHANGES)
        save_state_internal("5-page-turns");
}

int page_distance(int before, int after) {
    if (before == after) return 0;
    const int distance = abs(after - before);
    return distance > 0 ? distance : 1;
}

} // namespace

ReaderDocumentType reader_document_detect_type(const char* path) {
    if (!path) return READER_DOCUMENT_NONE;
    const char* ext = strrchr(path, '.');
    if (!ext) return READER_DOCUMENT_NONE;
    if (strcasecmp(ext, ".txt") == 0) return READER_DOCUMENT_TXT;
    if (strcasecmp(ext, ".epub") == 0) return READER_DOCUMENT_EPUB;
    return READER_DOCUMENT_NONE;
}

bool reader_document_can_open(ReaderDocumentType type) {
    return backend_for(type) != nullptr;
}

bool reader_document_open(FASTEPD& disp, const char* path,
                          ReaderDocumentType type,
                          const ReaderViewport& viewport) {
    if (!reader_document_close()) return false;
    const ReaderBackend* backend = backend_for(type);
    if (!backend || !path || !path[0]) return false;

    uint64_t numeric_id = 0;
    if (!reader_storage_book_id(path, &numeric_id, g_book_id)) {
        Serial.printf("reader-state: cannot fingerprint %s\n", path);
        g_book_id[0] = 0;
        return false;
    }

    const char* name = strrchr(path, '/');
    name = name ? name + 1 : path;
    strncpy(g_document_filename, name, sizeof(g_document_filename) - 1);
    g_document_filename[sizeof(g_document_filename) - 1] = 0;
    strncpy(g_document_name, name, sizeof(g_document_name) - 1);
    g_document_name[sizeof(g_document_name) - 1] = 0;
    char* extension = strrchr(g_document_name, '.');
    if (extension) *extension = 0;
    strncpy(g_document_title, g_document_name,
            sizeof(g_document_title) - 1);
    g_document_title[sizeof(g_document_title) - 1] = 0;
    if (type == READER_DOCUMENT_EPUB) {
        EpubMetadata metadata = {};
        if (epub_metadata_read(path, &metadata) && metadata.title[0]) {
            strncpy(g_document_title, metadata.title,
                    sizeof(g_document_title) - 1);
            g_document_title[sizeof(g_document_title) - 1] = 0;
        }
    }

    backend->init(disp, viewport.x, viewport.y, viewport.max_width,
                  viewport.line_height);
    backend->set_storage_id(g_book_id);
    if (!backend->open(path)) {
        backend->close();
        g_document_name[0] = 0;
        g_document_filename[0] = 0;
        g_document_title[0] = 0;
        g_book_id[0] = 0;
        return false;
    }

    g_backend = backend;
    g_position_valid = true;
    g_type = type;
    g_frame_display = &disp;
    reserve_current_frame(disp);
    reset_state(numeric_id);
    ReaderPersistentState saved = {};
    if (reader_storage_state_load(g_book_id, &saved) &&
        saved.book_id == numeric_id) {
        g_state = saved;
        backend->restore_location(saved.position_offset, saved.position_flags);
        Serial.printf("reader-state: restored id=%s offset=%u flags=%u time=%llus\n",
                      g_book_id, (unsigned)saved.position_offset,
                      (unsigned)saved.position_flags,
                      (unsigned long long)saved.reading_seconds);
    } else if(!reader_storage_is_secondary()) {
        reader_cloud_cached_bookmarks(g_book_id,g_state.bookmark_offsets,g_state.bookmark_flags);
    }
    g_total_reading_seconds = reader_storage_total_time_load();
    g_open_reading_seconds = g_state.reading_seconds;
    g_session_started_rtc = 0;
    g_session_excluded_seconds = 0;
    g_session_carried_seconds = 0;
    g_inactive_started_rtc = 0;
    g_page_changes_since_save = 0;
    g_primary_document = !reader_storage_is_secondary();
    g_daily_enabled = g_primary_document && app_settings_daily_stats_enabled();
    g_daily_checkpoint_rtc = 0;
    // Parsing and the first display update are not reading time. The app shell
    // starts the active interval once the first page is physically visible.
    g_reading_active = false;
    return true;
}

bool reader_document_close() {
    const bool sync_primary = g_backend && g_primary_document;
    if (g_backend && g_position_valid && !save_state_internal("close")) return false;
    g_current_frame.release();
    g_keep_current_frame = false;
    if (g_frame_display) set_visible_tracking(*g_frame_display, 0);
    g_frame_display = nullptr;
    if (g_backend) {
        if (g_book_id[0] &&
            !reader_storage_mark_opened(g_book_id, reading_clock_seconds()))
            Serial.printf("bookshelf: cannot mark closed id=%s\n", g_book_id);
    }
    g_reading_active = false;
    if (g_backend) g_backend->close();
    g_backend = nullptr;
    g_position_valid = false;
    g_type = READER_DOCUMENT_NONE;
    g_document_name[0] = 0;
    g_document_filename[0] = 0;
    g_document_title[0] = 0;
    g_book_id[0] = 0;
    g_open_reading_seconds = 0;
    g_session_started_rtc = 0;
    g_session_excluded_seconds = 0;
    g_session_carried_seconds = 0;
    g_inactive_started_rtc = 0;
    g_page_changes_since_save = 0;
    g_daily_enabled = false;
    g_primary_document = false;
    g_daily_checkpoint_rtc = 0;
    if (sync_primary) reader_cloud_queue_reading_sync(true);
    return true;
}

bool reader_document_is_open() { return g_backend != nullptr; }
bool reader_document_position_valid() { return g_position_valid; }
ReaderDocumentType reader_document_type() { return g_type; }
const char* reader_document_name() { return g_document_name; }
const char* reader_document_title() { return g_document_title; }

void reader_document_next_page() {
    if (!g_backend) return;
    const int before = g_backend->current_page();
    loading_ui_suppress_led(true);
    g_backend->next_page();
    loading_ui_suppress_led(false);
    note_navigation(page_distance(before, g_backend->current_page()));
}

void reader_document_prev_page() {
    if (!g_backend) return;
    const int before = g_backend->current_page();
    loading_ui_suppress_led(true);
    g_backend->prev_page();
    loading_ui_suppress_led(false);
    note_navigation(page_distance(before, g_backend->current_page()));
}

void reader_document_move_pages(int delta) {
    if (!g_backend) return;
    const int before = g_backend->current_page();
    loading_ui_suppress_led(true);
    g_backend->move_pages(delta);
    loading_ui_suppress_led(false);
    note_navigation(page_distance(before, g_backend->current_page()));
}

int reader_document_chapter_count() {
    return g_backend ? g_backend->chapter_count() : 0;
}
int reader_document_current_chapter() {
    return g_backend ? g_backend->current_chapter() : -1;
}
bool reader_document_move_chapters(int delta) {
    if (!g_backend) return false;
    const int before = g_backend->current_page();
    loading_ui_suppress_led(true);
    const bool moved = g_backend->move_chapters(delta);
    loading_ui_suppress_led(false);
    if (moved) note_navigation(page_distance(before, g_backend->current_page()));
    return moved;
}

int reader_document_toc_count() { return g_backend ? g_backend->toc_count() : 0; }
const char* reader_document_toc_title(int index) {
    return g_backend ? g_backend->toc_title(index) : "";
}
int reader_document_toc_depth(int index) {
    return g_backend ? g_backend->toc_depth(index) : 0;
}
int reader_document_toc_page(int index) {
    return g_backend ? g_backend->toc_page(index) : -1;
}
int reader_document_current_toc() {
    return g_backend ? g_backend->current_toc() : -1;
}
bool reader_document_toc_jump(int index) {
    if (!g_backend) return false;
    const int before = g_backend->current_page();
    loading_ui_suppress_led(true);
    const bool moved = g_backend->toc_jump(index);
    loading_ui_suppress_led(false);
    if (moved) note_navigation(page_distance(before, g_backend->current_page()));
    return moved;
}

void reader_document_render() { if (g_backend) g_backend->render(); }
void reader_document_set_reading_screen(bool active) {
    g_reading_screen = active;
    if (!g_frame_display) return;
    if (active && !g_keep_current_frame) {
        reserve_current_frame(*g_frame_display);
    } else {
        set_visible_tracking(*g_frame_display,
            active && g_keep_current_frame ? READER_VISIBLE_FOOTER_PX : 0);
    }
}

void reader_document_capture_current_frame() {
    if (g_keep_current_frame && g_backend && g_frame_display)
        g_current_frame.capture(*g_frame_display, reader_document_current_page());
}
bool reader_document_release_current_frame() {
    if (!g_keep_current_frame) return false;
    g_keep_current_frame = false;
    g_current_frame.release();
    if (g_frame_display) set_visible_tracking(*g_frame_display, 0);
    Serial.println("reader: released current-frame cache for vector rendering");
    return true;
}
const uint8_t* reader_document_current_frame() {
    return g_backend && g_frame_display
        ? g_current_frame.get(*g_frame_display, reader_document_current_page()) : nullptr;
}
bool reader_document_restore_current_frame() {
    return g_backend && g_frame_display &&
        g_current_frame.restore(*g_frame_display, reader_document_current_page());
}
void reader_document_invalidate_current_frame() { g_current_frame.invalidate(); }
void reader_document_render_screenshot() {
    if (!g_backend) return;
    if (g_type == READER_DOCUMENT_EPUB) reader_epub_render_screenshot();
    else reader_txt_render_screenshot();
}
void reader_document_show_current() { if (g_backend) g_backend->show_current(); }
void reader_document_pre_render() { if (g_backend) g_backend->pre_render(); }

void reader_document_save_progress() {
    save_state_internal("explicit");
}

bool reader_document_rebuild_index() {
    if (!g_backend || !g_position_valid || !g_backend->rebuild_index) return false;
    if (!save_state_internal("before-rebuild")) return false;
    g_current_frame.release(); // let the index builder use this PSRAM as well
    g_keep_current_frame = false;
    if (g_frame_display) set_visible_tracking(*g_frame_display, 0);
    g_position_valid = g_backend->rebuild_index();
    if (!g_position_valid) {
        Serial.println("reader-state: index rebuild failed");
        return false;
    }
    if (g_frame_display) reserve_current_frame(*g_frame_display);
    // The persisted source offset remains valid across repagination.
    return true;
}

void reader_document_set_reading_active(bool active) {
    const uint64_t now = reading_clock_seconds();
    if (!active) {
        if (g_reading_active) {
            commit_daily_until(now);
            g_inactive_started_rtc = now;
        }
        g_reading_active = false;
        g_daily_checkpoint_rtc = 0;
        return;
    }
    if (!g_backend) return;
    resume_reading_at(now);
}

void reader_document_poll() {
    // RTC differences are evaluated only when the value is displayed, saved,
    // paused, resumed, or navigation occurs. No 10 ms polling or periodic SD
    // write is needed while the CPU is awake.
}

int reader_document_current_page() {
    return g_backend ? g_backend->current_page() : 0;
}
int reader_document_total_pages() {
    return g_backend ? g_backend->total_pages() : 0;
}

const char* reader_document_current_image_path() {
    return g_type == READER_DOCUMENT_EPUB
        ? reader_epub_current_image_path() : "";
}
uint32_t reader_document_reading_time_sec() {
    return (uint32_t)session_reading_seconds(reading_clock_seconds());
}
uint64_t reader_document_total_reading_time_sec() {
    const uint64_t book_seconds =
        session_reading_seconds(reading_clock_seconds());
    const uint64_t session_added = book_seconds >= g_open_reading_seconds
        ? book_seconds - g_open_reading_seconds : 0;
    return g_total_reading_seconds + session_added;
}

int reader_document_bookmark_page(int slot) {
    if (!g_backend || slot < 0 || slot >= READER_BOOKMARK_COUNT ||
        g_state.bookmark_offsets[slot] == BOOKMARK_EMPTY) return -1;
    return g_backend->page_for_location(g_state.bookmark_offsets[slot],
                                        g_state.bookmark_flags[slot]);
}

bool reader_document_bookmark_set_current(int slot) {
    if (!g_backend || slot < 0 || slot >= READER_BOOKMARK_COUNT) return false;
    g_state.bookmark_offsets[slot] = g_backend->current_offset();
    g_state.bookmark_flags[slot] = g_backend->position_flags();
    return save_state_internal("bookmark-set");
}

bool reader_document_bookmark_jump(int slot) {
    if (!g_backend || slot < 0 || slot >= READER_BOOKMARK_COUNT ||
        g_state.bookmark_offsets[slot] == BOOKMARK_EMPTY) return false;
    const int before = g_backend->current_page();
    loading_ui_suppress_led(true);
    if (!g_backend->jump_location(g_state.bookmark_offsets[slot],
                                  g_state.bookmark_flags[slot])) {
        loading_ui_suppress_led(false);
        return false;
    }
    loading_ui_suppress_led(false);
    note_navigation(page_distance(before, g_backend->current_page()));
    save_state_internal("bookmark-jump");
    return true;
}

void reader_document_clock_changed(uint64_t old_time, uint64_t new_time) {
    if (!g_backend || !new_time) return;
    const uint64_t accumulated = session_reading_seconds(old_time);
    commit_daily_until(old_time);
    g_session_carried_seconds = accumulated >= g_open_reading_seconds
        ? accumulated - g_open_reading_seconds : 0;
    g_session_started_rtc = new_time;
    g_session_excluded_seconds = 0;
    g_inactive_started_rtc = g_reading_active ? 0 : new_time;
    g_daily_checkpoint_rtc = g_reading_active && valid_daily_timestamp(new_time)
        ? new_time : 0;
}
