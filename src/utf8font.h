// UTF-8 font index/data helpers
#pragma once

#include <stdint.h>
#include <stddef.h>

class FASTEPD;
struct VectorFontSurface;

struct FontIndexHeader {
	uint16_t version;        
	uint16_t glyph_count;
	uint16_t glyph_height;  //高度（排版用）
	uint16_t bpp;
	uint16_t space_advance; // v3: source font's U+0020 advance
};

struct __attribute__((packed)) GlyphInfo {
	uint16_t codepoint;         // Unicode 码点
	uint32_t data_offset;       // 字形位图数据在 .fnt 中的偏移
	uint8_t glyph_width;        // 字形位图的宽度（像素）
	uint8_t glyph_offset_width; // 字形位图的水平偏移（相对于字符起点，单位像素）
	uint8_t glyph_offset_height;
	uint8_t advance_width;      //到下一个字符的水平 advance（单位像素）
};

bool utf8font_init(const char* idx_path, const char* fnt_path);
void utf8font_deinit();

enum Utf8FontId : uint8_t {
    UTF8FONT_BODY = 0,
    UTF8FONT_HEADING = 1,
    UTF8FONT_ASCII_40 = 2,
    UTF8FONT_ASCII_60 = 3,
    UTF8FONT_ASCII_80 = 4,
    UTF8FONT_ASCII_72 = 5,
    UTF8FONT_ASCII_100 = 6,
    UTF8FONT_ASCII_120 = 7,
    UTF8FONT_SMALL = 8,
    UTF8FONT_COVER = 9,
};

constexpr int READER_BODY_FONT_PX = 80;
constexpr int READER_SMALL_FONT_PX = 72;
constexpr int READER_TITLE_FONT_PX = 100;
constexpr int READER_MAX_VECTOR_FONT_PX = 240;

bool utf8font_load_reader_small();
int utf8font_flash_ascii_size(Utf8FontId font_id);
// Register immutable, memory-mapped FDX/FNT data before loading the SD fonts.
bool utf8font_register_flash_ascii(Utf8FontId font_id, const uint8_t* index,
    size_t index_size, const uint8_t* pixels, size_t pixel_size);

struct FooterGlyphMetrics {
    int advance;
    int right;
};
int utf8font_footer_ascii_height();
int utf8font_footer_height(int line_height);
FooterGlyphMetrics utf8font_footer_glyph_metrics(uint32_t cp);
int utf8font_measure_footer_text(const char* text);
void utf8font_draw_footer_line(const char* text, int x, int y, int right_x,
    int line_height, uint8_t* buf, int buf_w, int buf_h, bool inverted);
uint8_t utf8font_draw_footer_glyph(uint32_t cp, int x, int y, int line_height,
    void (*set_pixel)(int px, int py, uint8_t color));

// Load an additional size while keeping the body font active. Glyph caches
// are keyed by font id, so the same codepoint can safely exist at both sizes.
bool utf8font_load_font(uint8_t font_id, const char* idx_path,
                        const char* fnt_path);
bool utf8font_select_font(uint8_t font_id);
uint8_t utf8font_current_font();
bool utf8font_font_loaded(uint8_t font_id);
int utf8font_font_height(uint8_t font_id);

void utf8font_prepare_cover_bitmap(int em);
// With a null surface, only measure. A negative result means no usable bitmap.
int utf8font_cover_bitmap(uint32_t cp, int em, int x, int baseline,
                          const VectorFontSurface* surface);

// Release glyph caches and the vector face while keeping the bitmap .fdx index
// and data handle. Image decoders use this to make room in PSRAM.
void utf8font_trim_glyph_cache();

uint8_t utf8_char_length(uint8_t first_byte);
uint32_t decode_utf8_to_codepoint(const char* s, uint8_t len);
bool utf8font_is_line_break(uint32_t cp);
bool utf8font_is_ignorable(uint32_t cp);

const FontIndexHeader* utf8font_header();
bool utf8font_find_glyph(uint32_t cp, GlyphInfo* out = nullptr);
uint8_t get_glyph_adv_width(uint32_t cp);
int utf8font_measure_text(const char* str);
bool utf8font_read_glyph(uint32_t cp, uint8_t* out_buf, size_t buf_len, GlyphInfo* out_info);

// Optional global pixel callback for simple rendering.
void utf8font_set_pixel_callback(void (*set_pixel)(int px, int py, uint8_t color));

// Mode callback: returns current rendering mode (BB_MODE_1BPP=1, BB_MODE_4BPP=3, etc.)
typedef int (*utf8font_get_mode_fn)(void);
void utf8font_set_mode_callback(utf8font_get_mode_fn fn);

// Rotation support: set rotation angle and native panel dimensions.
// Must be called after epaper.setRotation() with matching values.
void utf8font_set_display_rotation(int angle, int native_w, int native_h);

// Universal: draws a single glyph into buffer, dispatching to 1bpp or 4bpp based on mode callback.
uint8_t utf8font_draw_glyph_buf(uint32_t cp, int x, int y,
                                uint8_t* buf, int buf_w, int buf_h);
// Draws a glyph over an existing 4bpp background. White source pixels leave
// the background intact and antialiasing is blended toward it.
uint8_t utf8font_draw_glyph_buf_blended(uint32_t cp, int x, int y,
                                        uint8_t* buf, int buf_w, int buf_h);

// Universal: draws a sentence into buffer, dispatching to 1bpp or 4bpp based on mode callback.
void utf8font_drawSentance_buf(const char* str, int x, int y, int max_width, int line_height,
                               uint8_t* buf, int buf_w, int buf_h);

// Draw text for a pre-cleared black background. In 1bpp every non-white
// source glyph pixel is written as pure white; in 4bpp write 15-source.
void utf8font_drawSentance_inverted_buf(const char* str, int x, int y,
                                        int max_width, int line_height,
                                        uint8_t* buf, int buf_w, int buf_h);

// Draw one physical line only. Characters that do not fit before right_x are
// not painted; this function never advances y or wraps remaining text.
void utf8font_drawSingleLine_buf(const char* str, int x, int y, int right_x,
                                 int line_height, uint8_t* buf,
                                 int buf_w, int buf_h);
void utf8font_drawSingleLine_inverted_buf(const char* str, int x, int y,
                                          int right_x, int line_height,
                                          uint8_t* buf, int buf_w, int buf_h);

// Render a single glyph to a pixel callback. Returns advance width or 0 on failure.
uint8_t utf8font_draw_glyph(uint32_t cp, int x, int y, void (*set_pixel)(int px, int py, uint8_t color));

// Render a single glyph using the registered callback.
uint8_t utf8font_draw_glyph_at(uint32_t cp, int x, int y);

// Render a single glyph into a 4bpp buffer (2 pixels per byte, high nibble is left pixel).
uint8_t utf8font_draw_glyph_4bpp(uint32_t cp, int x, int y,
								 uint8_t* buf, int buf_w, int buf_h);
								 
void utf8font_drawSentance_4bpp(const char* str, int x, int y, int max_width, int line_height,
                                uint8_t* buf, int buf_w, int buf_h) ;

// Render a single glyph into a 1bpp buffer (8 pixels per byte, MSB first).
// Source glyph data is 4bpp (0=black, 15=white): 0..5 become black,
// 6..15 become white.
uint8_t utf8font_draw_glyph_1bpp(uint32_t cp, int x, int y,
                                 uint8_t* buf, int buf_w, int buf_h);

void utf8font_drawSentance_1bpp(const char* str, int x, int y, int max_width, int line_height,
                                uint8_t* buf, int buf_w, int buf_h) ;

// 从 SD 卡加载 BMP 并绘制到屏幕
bool load_bmp_from_sd(FASTEPD& disp, const char* path, int x, int y, int fg, int bg);

// Synthetic ink styles leave advances and line metrics unchanged.
enum Utf8FontStyle : uint8_t {
    UTF8FONT_STYLE_NORMAL = 0, UTF8FONT_STYLE_BOLD = 1, UTF8FONT_STYLE_ITALIC = 2,
};
uint8_t utf8font_draw_glyph_styled_buf(uint32_t cp, int x, int y,
    uint8_t* buf, int buf_w, int buf_h, uint8_t style, bool blend_background = false);

// Explicitly draw the existing generated box with crossing diagonals (no glyph lookup).
uint8_t utf8font_draw_missing_buf(int x, int y, uint8_t* buf, int buf_w, int buf_h);
