#pragma once

class FASTEPD;

// Save the current 4bpp logical display canvas as a grayscale PNG. The caller
// must render the page to disp.currentBuffer() immediately before calling.
bool page_screenshot_save(FASTEPD& disp, const char* document_name,
                          int page_number, char* out_path = nullptr,
                          unsigned out_path_size = 0);

