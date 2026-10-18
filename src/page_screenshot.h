#pragma once
#include <stdint.h>

class FASTEPD;

// Save an immutable native 4bpp canvas using the display's dimensions/rotation.
// The working display buffer may currently contain a 1bpp saving indicator.
bool page_screenshot_save(FASTEPD& disp, const uint8_t* framebuffer, const char* book_title,
                          int page_number,
                          char* out_path = nullptr,
                          unsigned out_path_size = 0);

// Screenshot cleanup helpers. Book titles are normalized exactly like save().
bool page_screenshot_clear_book(const char* book_title);
bool page_screenshot_clear_all();
