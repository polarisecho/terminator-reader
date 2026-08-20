#pragma once

#include <stdbool.h>

class FASTEPD;

enum BookshelfEnterResult {
    BOOKSHELF_STAY = 0,
    BOOKSHELF_RETURN,
    BOOKSHELF_OPEN_BOOK,
    BOOKSHELF_ADD_FILE,
};

void app_bookshelf_init(FASTEPD& disp);
bool app_bookshelf_open(bool secondary = false);
void app_bookshelf_close();
void app_bookshelf_refresh();
bool app_bookshelf_is_secondary();

void app_bookshelf_move_horizontal(int delta);
// Returns true when landing on the Back row should cancel SHIFT.
bool app_bookshelf_move_vertical(int delta);
void app_bookshelf_shift_changed(bool enabled);
BookshelfEnterResult app_bookshelf_enter();
const char* app_bookshelf_selected_path();
