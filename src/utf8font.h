// UTF-8 font index/data helpers
#pragma once

#include <stdint.h>
#include <stddef.h>

struct FontIndexHeader {
	uint16_t version;        
	uint16_t range_count;   //分段数量
	uint16_t glyph_height;  //高度（排版用）
	uint16_t bpp;
};

struct RangeEntry {
	uint32_t start_codepoint;
	uint32_t count;
	uint32_t info_offset;
};

struct __attribute__((packed)) GlyphInfo {
	uint16_t codepoint;         // Unicode 码点
	uint8_t glyph_width;        // 字形位图的宽度（像素）
	uint8_t glyph_offset_width; // 字形位图的水平偏移（相对于字符起点，单位像素）
	uint8_t glyph_offset_height;
	uint8_t advance_width;      //到下一个字符的水平 advance（单位像素）
	uint32_t data_offset;       // 字形位图数据在   .fnt 中的偏移
	uint16_t data_size;
};

bool utf8font_init(const char* idx_path, const char* fnt_path);
void utf8font_deinit();

uint8_t utf8_char_length(uint8_t first_byte);
uint16_t decode_utf8_to_codepoint(const char* s, uint8_t len);

const FontIndexHeader* utf8font_header();
const GlyphInfo* utf8font_find_glyph(uint16_t cp);
uint8_t get_glyph_adv_width(uint16_t cp);
bool utf8font_read_glyph(uint16_t cp, uint8_t* out_buf, size_t buf_len, GlyphInfo* out_info);

// Optional global pixel callback for simple rendering.
void utf8font_set_pixel_callback(void (*set_pixel)(int px, int py, uint8_t color));

// Render a single glyph to a pixel callback. Returns advance width or 0 on failure.
uint8_t utf8font_draw_glyph(uint16_t cp, int x, int y, void (*set_pixel)(int px, int py, uint8_t color));

// Render a single glyph using the registered callback.
uint8_t utf8font_draw_glyph_at(uint16_t cp, int x, int y);

// Render a single glyph into a 4bpp buffer (2 pixels per byte, high nibble is left pixel).
uint8_t utf8font_draw_glyph_4bpp(uint16_t cp, int x, int y,
								 uint8_t* buf, int buf_w, int buf_h);
								 
void utf8font_drawSentance_4bpp(const char* str, int x, int y, int max_width, int line_height,
                                uint8_t* buf, int buf_w, int buf_h) ;
