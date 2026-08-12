#include "reader_document.h"

#include "app_reader_epub.h"
#include "app_reader_txt.h"
#include "reader_storage.h"
#include "FastEPD.h"

#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr uint32_t POSITION_FLAG_COVER = 1U;
constexpr uint32_t BOOKMARK_EMPTY = 0xffffffffU;
constexpr uint32_t SAVE_AFTER_PAGE_CHANGES = 5;
constexpr uint32_t READING_IDLE_TIMEOUT_MS = 10U * 60U * 1000U;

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
};

const ReaderBackend* g_backend = nullptr;
ReaderDocumentType g_type = READER_DOCUMENT_NONE;
char g_document_name[512] = {};
char g_book_id[17] = {};
ReaderPersistentState g_state = {};
uint64_t g_total_reading_seconds = 0;

bool g_reading_active = false;
uint32_t g_timer_last_tick_ms = 0;
uint32_t g_last_activity_ms = 0;
uint64_t g_pending_reading_ms = 0;
uint32_t g_page_changes_since_save = 0;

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

// Accounts only the first ten minutes after the last navigation action.
// Returns true exactly when the active interval reaches its timeout.
bool account_reading_time(uint32_t now) {
    if (!g_reading_active) return false;
    const uint32_t elapsed = now - g_timer_last_tick_ms;
    const uint32_t idle_at_tick = g_timer_last_tick_ms - g_last_activity_ms;
    uint32_t valid = elapsed;
    if (idle_at_tick >= READING_IDLE_TIMEOUT_MS) {
        valid = 0;
    } else if (valid > READING_IDLE_TIMEOUT_MS - idle_at_tick) {
        valid = READING_IDLE_TIMEOUT_MS - idle_at_tick;
    }
    g_pending_reading_ms += valid;
    g_timer_last_tick_ms = now;
    if ((uint32_t)(now - g_last_activity_ms) >= READING_IDLE_TIMEOUT_MS) {
        g_reading_active = false;
        return true;
    }
    return false;
}

bool save_state_internal(const char* reason) {
    if (!g_backend || !g_book_id[0]) return false;
    account_reading_time(millis());

    ReaderPersistentState next = g_state;
    next.position_offset = g_backend->current_offset();
    next.position_flags = g_backend->position_flags();
    const uint64_t added_seconds = g_pending_reading_ms / 1000U;
    next.reading_seconds += added_seconds;
    if (!reader_storage_state_save(g_book_id, next)) {
        Serial.printf("reader-state: save failed reason=%s id=%s\n",
                      reason, g_book_id);
        return false;
    }

    g_state = next;
    g_pending_reading_ms %= 1000U;
    g_total_reading_seconds += added_seconds;
    if (!reader_storage_total_time_save(g_total_reading_seconds)) {
        Serial.println("reader-state: global time save failed");
    }
    g_page_changes_since_save = 0;
    Serial.printf(
        "reader-state: saved reason=%s offset=%u flags=%u book=%llus total=%llus\n",
        reason, (unsigned)g_state.position_offset,
        (unsigned)g_state.position_flags,
        (unsigned long long)g_state.reading_seconds,
        (unsigned long long)g_total_reading_seconds);
    return true;
}

void note_navigation(int changed_pages) {
    if (!g_backend || changed_pages <= 0) return;
    const uint32_t now = millis();
    const bool timed_out = account_reading_time(now);
    if (timed_out) save_state_internal("idle-10m");
    g_reading_active = true;
    g_timer_last_tick_ms = now;
    g_last_activity_ms = now;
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
    reader_document_close();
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
    strncpy(g_document_name, name, sizeof(g_document_name) - 1);
    g_document_name[sizeof(g_document_name) - 1] = 0;
    char* extension = strrchr(g_document_name, '.');
    if (extension) *extension = 0;

    backend->init(disp, viewport.x, viewport.y, viewport.max_width,
                  viewport.line_height);
    backend->set_storage_id(g_book_id);
    if (!backend->open(path)) {
        backend->close();
        g_document_name[0] = 0;
        g_book_id[0] = 0;
        return false;
    }

    g_backend = backend;
    g_type = type;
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
    }
    g_total_reading_seconds = reader_storage_total_time_load();
    g_pending_reading_ms = 0;
    g_page_changes_since_save = 0;
    const uint32_t now = millis();
    // Parsing and the first display update are not reading time. The app shell
    // starts the active interval once the first page is physically visible.
    g_reading_active = false;
    g_timer_last_tick_ms = now;
    g_last_activity_ms = now;
    return true;
}

void reader_document_close() {
    if (g_backend) save_state_internal("close");
    g_reading_active = false;
    if (g_backend) g_backend->close();
    g_backend = nullptr;
    g_type = READER_DOCUMENT_NONE;
    g_document_name[0] = 0;
    g_book_id[0] = 0;
    g_pending_reading_ms = 0;
    g_page_changes_since_save = 0;
}

bool reader_document_is_open() { return g_backend != nullptr; }
ReaderDocumentType reader_document_type() { return g_type; }
const char* reader_document_name() { return g_document_name; }

void reader_document_next_page() {
    if (!g_backend) return;
    const int before = g_backend->current_page();
    g_backend->next_page();
    note_navigation(page_distance(before, g_backend->current_page()));
}

void reader_document_prev_page() {
    if (!g_backend) return;
    const int before = g_backend->current_page();
    g_backend->prev_page();
    note_navigation(page_distance(before, g_backend->current_page()));
}

void reader_document_move_pages(int delta) {
    if (!g_backend) return;
    const int before = g_backend->current_page();
    g_backend->move_pages(delta);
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
    const bool moved = g_backend->move_chapters(delta);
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
    const bool moved = g_backend->toc_jump(index);
    if (moved) note_navigation(page_distance(before, g_backend->current_page()));
    return moved;
}

void reader_document_render() { if (g_backend) g_backend->render(); }
void reader_document_show_current() { if (g_backend) g_backend->show_current(); }
void reader_document_pre_render() { if (g_backend) g_backend->pre_render(); }

void reader_document_save_progress() {
    save_state_internal("explicit");
}

void reader_document_set_reading_active(bool active) {
    const uint32_t now = millis();
    if (!active) {
        account_reading_time(now);
        g_reading_active = false;
        return;
    }
    if (!g_backend) return;
    g_reading_active = true;
    g_timer_last_tick_ms = now;
    g_last_activity_ms = now;
}

void reader_document_poll() {
    if (g_backend && account_reading_time(millis()))
        save_state_internal("idle-10m");
}

int reader_document_current_page() {
    return g_backend ? g_backend->current_page() : 0;
}
int reader_document_total_pages() {
    return g_backend ? g_backend->total_pages() : 0;
}
uint32_t reader_document_reading_time_sec() {
    account_reading_time(millis());
    return (uint32_t)(g_state.reading_seconds + g_pending_reading_ms / 1000U);
}
uint64_t reader_document_total_reading_time_sec() {
    account_reading_time(millis());
    return g_total_reading_seconds + g_pending_reading_ms / 1000U;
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
    if (!g_backend->jump_location(g_state.bookmark_offsets[slot],
                                  g_state.bookmark_flags[slot])) return false;
    note_navigation(page_distance(before, g_backend->current_page()));
    save_state_internal("bookmark-jump");
    return true;
}
