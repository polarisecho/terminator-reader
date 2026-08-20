#pragma once

#include <stdbool.h>

class FASTEPD;

enum GalleryEnterResult {
    GALLERY_STAY = 0,
    GALLERY_RETURN_LAUNCHER,
    GALLERY_OPEN_IMAGE,
};

void app_gallery_init(FASTEPD& disp);
bool app_gallery_open();
void app_gallery_close();
void app_gallery_refresh();
void app_gallery_move(int delta);
// SHIFT navigation: move one visual row (or one text page) and change pages
// automatically while preserving the current column/row position.
void app_gallery_move_row(int delta);
GalleryEnterResult app_gallery_enter();
// Goes to the parent directory, or returns true at /img.
bool app_gallery_back();
const char* app_gallery_selected_path();
