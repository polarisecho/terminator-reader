#pragma once

class FASTEPD;

// Decode a JPEG from SD and draw into the current 4bpp buffer.
// The display should be in BB_MODE_4BPP and have a valid framebuffer.
bool img_draw_jpeg_4bpp_from_sd(FASTEPD& disp, const char* path, int x, int y);

// Decode a PNG from SD and draw into the current 4bpp buffer.
// The display should be in BB_MODE_4BPP and have a valid framebuffer.
bool img_draw_png_4bpp_from_sd(FASTEPD& disp, const char* path, int x, int y);

// ── JPG 缓存显示 ──
// 1. 先查 /sdcard/temp/<原路径结构>/<文件名>.jpg.tmp
// 2. 命中则直接绘制；未命中则渲染 JPG（居中，不缩放，超大显示中间）
// 3. 渲染结果存入缓存，下次秒开
bool img_show_jpg_cached(FASTEPD& disp, const char* jpg_path);
