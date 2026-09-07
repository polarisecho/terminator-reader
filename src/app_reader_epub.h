#pragma once

#include <stdbool.h>
#include <stdint.h>

class FASTEPD;

void reader_epub_init(FASTEPD& disp, int x, int y, int max_w, int line_h);
void reader_epub_set_storage_id(const char* book_id);
bool reader_epub_open(const char* epub_path);
void reader_epub_close();
bool reader_epub_rebuild_index();

void reader_epub_next_page();
void reader_epub_prev_page();
void reader_epub_move_pages(int delta);
int reader_epub_chapter_count();
int reader_epub_current_chapter();
bool reader_epub_move_chapters(int delta);
int reader_epub_toc_count();
const char* reader_epub_toc_title(int index);
int reader_epub_toc_depth(int index);
int reader_epub_toc_page(int index);
int reader_epub_current_toc();
bool reader_epub_toc_jump(int index);
void reader_epub_render();
void reader_epub_render_screenshot();
void reader_epub_show_current();
void reader_epub_pre_render();
void reader_epub_save_progress();

int reader_epub_current_page();
int reader_epub_total_pages();
const char* reader_epub_current_image_path();
uint32_t reader_epub_reading_time_sec();

int reader_epub_bookmark_page(int slot);
bool reader_epub_bookmark_set_current(int slot);
bool reader_epub_bookmark_jump(int slot);

uint32_t reader_epub_current_offset();
uint32_t reader_epub_position_flags();
bool reader_epub_restore_location(uint32_t offset, uint32_t flags);
bool reader_epub_jump_location(uint32_t offset, uint32_t flags);
int reader_epub_page_for_location(uint32_t offset, uint32_t flags);
