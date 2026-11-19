#pragma once

#include <stdbool.h>

class FASTEPD;

enum FileSetResult {
    FILE_SET_STAY = 0,
    FILE_SET_CLOSE,
    FILE_SET_CLOSE_REFRESH,
};

void file_set_init(FASTEPD& disp, int x, int y, int max_width, int line_height);
bool file_set_open(const char* full_path);
void file_set_close();
void file_set_refresh();
FileSetResult file_set_move_selection(int delta);
FileSetResult file_set_enter();
FileSetResult file_set_back();
