#pragma once

#include <stddef.h>
#include <stdint.h>

class FASTEPD;

// Original outline files in /font on the SD card (VFS: /sdcard/font).
enum VectorFont : uint8_t {
    VECTORFONT_CHINESE_1 = 0, // fzyx.otf
    VECTORFONT_CHINESE_2 = 1, // systb.otf
    VECTORFONT_ENGLISH = 2,   // zilla-slab.light.ttf
    VECTORFONT_AUTO = 3,      // Latin first for Latin text; Chinese 1 -> 2 otherwise
};

struct VectorFontMetrics {
    int advance = 0;
    // Ink bounds relative to the text's starting x and baseline; right/bottom
    // are exclusive. Empty strings and spaces have no ink bounds.
    int left = 0, top = 0, right = 0, bottom = 0;
    bool has_ink = false;
};

enum VectorFontError : uint8_t {
    VECTORFONT_OK = 0,
    VECTORFONT_INVALID_ARGUMENT,
    VECTORFONT_INVALID_UTF8,
    VECTORFONT_OUT_OF_MEMORY,
    VECTORFONT_FILE_ERROR,
    VECTORFONT_DECODE_ERROR,
    VECTORFONT_MISSING_GLYPH,
};

// A synchronous span sink in logical screen coordinates. Color is 0=black,
// 15=white. Callbacks must not reenter vectorfont APIs. The surface is opaque
// fg-on-bg text; clear the previous text area yourself before replacing it.
struct VectorFontSurface {
    void* context = nullptr;
    int width = 0, height = 0;
    void (*span)(void* context, int x, int y, int length, uint8_t color) = nullptr;
    uint8_t foreground = 0, background = 15;
};

// Lazy initialization: no font files or FreeType allocations until first use.
// set_directory closes the current font. The directory must be a VFS path.
bool vectorfont_set_directory(const char* directory);
const char* vectorfont_filename(VectorFont font);
// Close before SD unmount/remount. Safe to call repeatedly; can reopen later.
void vectorfont_close();
VectorFontError vectorfont_last_error();
const char* vectorfont_error_string(VectorFontError error);

// Packed 4bpp, white=15. An em-by-em cell aligned to the shipped bitmap
// font's reference baseline. Consume before the next call or font close.
const uint8_t* vectorfont_reader_glyph(uint32_t codepoint, int em);
int vectorfont_glyph_advance(uint32_t codepoint, int em);
bool vectorfont_draw_glyph(uint32_t codepoint, int em, int x, int baseline_y,
                           const VectorFontSurface& surface);
bool vectorfont_draw_glyph(FASTEPD& display, uint32_t codepoint, int em,
                           int x, int baseline_y, uint8_t background = 15);

// pixel_size is the scalable em size (1..4096), not exact visible ink height.
// UTF-8 supports full Unicode scalar values. One horizontal line, no shaping,
// wrapping, kerning or synthesized styles. AUTO can draw
// mixed Chinese/Latin with per-character fallback. Explicit fonts stay explicit.
bool vectorfont_measure_text(VectorFont font, int pixel_size, const char* text,
                             VectorFontMetrics* metrics);
bool vectorfont_draw_text(VectorFont font, int pixel_size, const char* text,
                          int x, int baseline_y, const VectorFontSurface& surface,
                          VectorFontMetrics* metrics = nullptr);
// Uses FASTEPD's rotation-aware drawing API and the current 1bpp/4bpp mode.
// This only draws into the display buffer; the caller owns panel refresh.
bool vectorfont_draw_text(FASTEPD& display, VectorFont font, int pixel_size,
                          const char* text, int x, int baseline_y,
                          VectorFontMetrics* metrics = nullptr,
                          uint8_t foreground = 0, uint8_t background = 15);

// Dynamic allocation payloads for FreeType and its glyph caches. Excludes
// allocator headers, stdio and the fixed read cache. Close resets the peak.
struct VectorFontMemory {
    size_t current_bytes, peak_bytes;
};
VectorFontMemory vectorfont_memory();
