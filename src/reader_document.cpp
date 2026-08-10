#include "reader_document.h"

#include "app_reader_epub.h"
#include "app_reader_txt.h"
#include "FastEPD.h"

#include <string.h>

namespace {

struct ReaderBackend {
    void (*init)(FASTEPD&, int, int, int, int);
    bool (*open)(const char*);
    void (*close)();
    void (*next_page)();
    void (*prev_page)();
    void (*move_pages)(int);
    void (*render)();
    void (*show_current)();
    void (*pre_render)();
    void (*save_progress)();
    int (*current_page)();
    int (*total_pages)();
    uint32_t (*reading_time_sec)();
    int (*bookmark_page)(int);
    bool (*bookmark_set_current)(int);
    bool (*bookmark_jump)(int);
    int (*chapter_count)();
    int (*current_chapter)();
    bool (*move_chapters)(int);
    int (*toc_count)();
    const char* (*toc_title)(int);
    int (*toc_depth)(int);
    int (*toc_page)(int);
    int (*current_toc)();
    bool (*toc_jump)(int);
};

int no_chapters() { return 0; }
int no_current_chapter() { return -1; }
bool cannot_move_chapters(int) { return false; }
const char* no_toc_title(int) { return ""; }
int no_toc_value(int) { return -1; }
bool cannot_jump_toc(int) { return false; }

const ReaderBackend kTxtBackend = {
    reader_txt_init,
    reader_txt_open,
    reader_txt_close,
    reader_txt_next_page,
    reader_txt_prev_page,
    reader_txt_move_pages,
    reader_txt_render,
    reader_txt_show_current,
    reader_txt_pre_render,
    reader_txt_save_page,
    reader_txt_current_page,
    reader_txt_total_pages,
    reader_txt_reading_time_sec,
    reader_txt_bookmark_page,
    reader_txt_bookmark_set_current,
    reader_txt_bookmark_jump,
    no_chapters,
    no_current_chapter,
    cannot_move_chapters,
    no_chapters,
    no_toc_title,
    no_toc_value,
    no_toc_value,
    no_current_chapter,
    cannot_jump_toc,
};

const ReaderBackend kEpubBackend = {
    reader_epub_init,
    reader_epub_open,
    reader_epub_close,
    reader_epub_next_page,
    reader_epub_prev_page,
    reader_epub_move_pages,
    reader_epub_render,
    reader_epub_show_current,
    reader_epub_pre_render,
    reader_epub_save_progress,
    reader_epub_current_page,
    reader_epub_total_pages,
    reader_epub_reading_time_sec,
    reader_epub_bookmark_page,
    reader_epub_bookmark_set_current,
    reader_epub_bookmark_jump,
    reader_epub_chapter_count,
    reader_epub_current_chapter,
    reader_epub_move_chapters,
    reader_epub_toc_count,
    reader_epub_toc_title,
    reader_epub_toc_depth,
    reader_epub_toc_page,
    reader_epub_current_toc,
    reader_epub_toc_jump,
};

const ReaderBackend* g_backend = nullptr;
ReaderDocumentType g_type = READER_DOCUMENT_NONE;
char g_document_name[512] = {};

const ReaderBackend* backend_for(ReaderDocumentType type) {
    switch (type) {
        case READER_DOCUMENT_TXT:
            return &kTxtBackend;
        case READER_DOCUMENT_EPUB:
            return &kEpubBackend;
        case READER_DOCUMENT_NONE:
        default:
            return nullptr;
    }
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

    const char* name = strrchr(path, '/');
    name = name ? name + 1 : path;
    strncpy(g_document_name, name, sizeof(g_document_name) - 1);
    g_document_name[sizeof(g_document_name) - 1] = 0;
    char* extension = strrchr(g_document_name, '.');
    if (extension) *extension = 0;

    backend->init(disp, viewport.x, viewport.y, viewport.max_width,
                  viewport.line_height);
    if (!backend->open(path)) {
        backend->close();
        g_document_name[0] = 0;
        return false;
    }

    g_backend = backend;
    g_type = type;
    return true;
}

void reader_document_close() {
    if (g_backend) g_backend->close();
    g_backend = nullptr;
    g_type = READER_DOCUMENT_NONE;
    g_document_name[0] = 0;
}

bool reader_document_is_open() { return g_backend != nullptr; }
ReaderDocumentType reader_document_type() { return g_type; }
const char* reader_document_name() { return g_document_name; }

void reader_document_next_page() {
    if (g_backend) g_backend->next_page();
}

void reader_document_prev_page() {
    if (g_backend) g_backend->prev_page();
}

void reader_document_move_pages(int delta) {
    if (g_backend) g_backend->move_pages(delta);
}

int reader_document_chapter_count() {
    return g_backend ? g_backend->chapter_count() : 0;
}

int reader_document_current_chapter() {
    return g_backend ? g_backend->current_chapter() : -1;
}

bool reader_document_move_chapters(int delta) {
    return g_backend && g_backend->move_chapters(delta);
}

int reader_document_toc_count() {
    return g_backend ? g_backend->toc_count() : 0;
}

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
    return g_backend && g_backend->toc_jump(index);
}

void reader_document_render() {
    if (g_backend) g_backend->render();
}

void reader_document_show_current() {
    if (g_backend) g_backend->show_current();
}

void reader_document_pre_render() {
    if (g_backend) g_backend->pre_render();
}

void reader_document_save_progress() {
    if (g_backend) g_backend->save_progress();
}

int reader_document_current_page() {
    return g_backend ? g_backend->current_page() : 0;
}

int reader_document_total_pages() {
    return g_backend ? g_backend->total_pages() : 0;
}

uint32_t reader_document_reading_time_sec() {
    return g_backend ? g_backend->reading_time_sec() : 0;
}

int reader_document_bookmark_page(int slot) {
    return g_backend ? g_backend->bookmark_page(slot) : -1;
}

bool reader_document_bookmark_set_current(int slot) {
    return g_backend && g_backend->bookmark_set_current(slot);
}

bool reader_document_bookmark_jump(int slot) {
    return g_backend && g_backend->bookmark_jump(slot);
}
