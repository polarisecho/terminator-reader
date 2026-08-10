#pragma once

#include <stdbool.h>
#include <stdint.h>

class FASTEPD;

// File formats known by the reader shell. A type can be recognized before a
// backend is implemented; reader_document_can_open() reports whether it is
// currently usable.
enum ReaderDocumentType : uint8_t {
    READER_DOCUMENT_NONE = 0,
    READER_DOCUMENT_TXT,
    READER_DOCUMENT_EPUB,
};

struct ReaderViewport {
    int x;
    int y;
    int max_width;
    int line_height;
};

#define READER_BOOKMARK_COUNT 5

// Default reading viewport used by the application shell. Format backends may
// apply their own paragraph and inline-content rules inside this rectangle.
#define READER_DEFAULT_MARGIN_LEFT   120
#define READER_DEFAULT_MARGIN_TOP    120
#define READER_DEFAULT_MARGIN_RIGHT  120
#define READER_DEFAULT_LINE_HEIGHT   100

ReaderDocumentType reader_document_detect_type(const char* path);
bool reader_document_can_open(ReaderDocumentType type);

// One document can be active at a time. This matches the current device UI and
// keeps format-specific state behind a stable interface for future EPUB work.
bool reader_document_open(FASTEPD& disp, const char* path,
                          ReaderDocumentType type,
                          const ReaderViewport& viewport);
void reader_document_close();
bool reader_document_is_open();
ReaderDocumentType reader_document_type();

void reader_document_next_page();
void reader_document_prev_page();
void reader_document_move_pages(int delta);

void reader_document_render();
void reader_document_show_current();
void reader_document_pre_render();
void reader_document_save_progress();

int reader_document_current_page();
int reader_document_total_pages();
uint32_t reader_document_reading_time_sec();

int reader_document_bookmark_page(int slot);
bool reader_document_bookmark_set_current(int slot);
bool reader_document_bookmark_jump(int slot);
