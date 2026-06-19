#pragma once

class FASTEPD;

// Decode a JPEG from SD and draw into the current 4bpp buffer.
// The display should be in BB_MODE_4BPP and have a valid framebuffer.
bool img_draw_jpeg_4bpp_from_sd(FASTEPD& disp, const char* path, int x, int y);

// Decode a PNG from SD and draw into the current 4bpp buffer.
// The display should be in BB_MODE_4BPP and have a valid framebuffer.
bool img_draw_png_4bpp_from_sd(FASTEPD& disp, const char* path, int x, int y);
