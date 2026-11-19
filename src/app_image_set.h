#pragma once

#include <stdbool.h>

class FASTEPD;

enum ImageSetResult {
    IMAGE_SET_STAY = 0,
    IMAGE_SET_CLOSE,
    IMAGE_SET_CHANGED,
    IMAGE_SET_DELETED,
};

void image_set_init(FASTEPD& disp, int x, int y, int right, int line_height);
bool image_set_open(const char* path, int default_angle,
                    bool default_linear_gray, bool default_fullscreen,
                    bool allow_delete,
                    bool default_floyd_steinberg = false);
void image_set_close();
void image_set_refresh();
bool image_set_clear_overrides();
ImageSetResult image_set_move(int delta);
ImageSetResult image_set_enter();
ImageSetResult image_set_back();

// Load a per-image override and apply it to img.cpp. Defaults are used until
// the user explicitly saves an override for that source path.
void image_set_apply(const char* path, int default_angle,
                     bool default_linear_gray, bool default_fullscreen,
                     bool floyd_steinberg = false);
// Persist a quick UP/DOWN rotation while preserving the image's gray and
// sizing choices (or their supplied defaults when no override exists yet).
void image_set_store_angle(const char* path, int angle,
                           bool default_linear_gray,
                           bool default_fullscreen,
                           bool default_floyd_steinberg = false);
