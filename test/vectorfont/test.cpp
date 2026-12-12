#include "vectorfont.h"
#include "utf8font.h"
#include "system_text_screens.h"
#include "FastEPD.h"
#include "esp_heap_caps.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_OUTLINE_H
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static std::string font_dir;
static FT_Library reference;
static int psram_allocations_left = -1;

void* heap_caps_malloc(size_t size, unsigned caps) {
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (psram_allocations_left == 0) return nullptr;
    if (psram_allocations_left > 0) --psram_allocations_left;
    return std::malloc(size);
}

// Use the real renderer with the production SD unmount/remount functions.
// Unmounting is permitted only after all live font allocations are released.
static int unmounts = 0;
static uint8_t g_sd_clk = 42, g_sd_cmd = 41, g_sd_d0 = 2;
static uint32_t g_sd_freq_khz = 40000;
struct SdBus {
    void end() { assert(vectorfont_memory().current_bytes == 0); ++unmounts; }
} SD_MMC;
struct SerialOutput {
    void println(const char*) {}
    template <class... Args> void printf(const char*, Args...) {}
} Serial;
static void delay(int) {}
static bool sd_init(uint8_t, uint8_t, uint8_t, uint32_t) { return true; }
#include "sd_lifecycle.inc"

using std::max;
using std::min;
static void* ps_malloc(size_t bytes) { return std::malloc(bytes); }
#include "font_under_test.inc"

static void write_fixture(const std::string& path, uint16_t em) {
    const FontIndexHeader header{0x0300, 2, em, 4, 4};
    // U+0087 deliberately collides with the low 16 bits of U+20087.
    const GlyphInfo glyphs[] = {{0x0087, 0, 2, 0, 0, 2}, {0x4e2d, 1, 2, 0, 0, 2}};
    const uint32_t end = 2;
    FILE* index = std::fopen((path + ".fdx").c_str(), "wb");
    assert(index && fwrite(&header, sizeof(header), 1, index) == 1);
    assert(fwrite(glyphs, sizeof(glyphs), 1, index) == 1);
    assert(fwrite(&end, sizeof(end), 1, index) == 1);
    fclose(index);
    FILE* data = std::fopen((path + ".fnt").c_str(), "wb");
    assert(data && fputc(0x00, data) == 0 && fputc(0x0f, data) == 0x0f);
    fclose(data);
}

static int reader_mode = BB_MODE_4BPP;
static int get_reader_mode() { return reader_mode; }
static uint8_t callback_cell[40 * 40];
static bool callback_called;
static void plot_reader_cell(int x, int y, uint8_t color) {
    assert(x >= 0 && x < 40 && y >= 0 && y < 40);
    if (!callback_called) {
        callback_called = true;
        utf8font_trim_glyph_cache();
    }
    callback_cell[y * 40 + x] = color;
}

static void check_reader_fallback(const std::string& directory) {
    const std::string body = directory + "/body", title = directory + "/title";
    write_fixture(body, 40);
    write_fixture(title, 100);
    assert(utf8font_init((body + ".fdx").c_str(), (body + ".fnt").c_str()));
    assert(utf8font_load_font(UTF8FONT_HEADING, (title + ".fdx").c_str(),
                              (title + ".fnt").c_str()));
    utf8font_set_mode_callback(get_reader_mode);
    assert(decode_utf8_to_codepoint(u8"\U00020087", 4) == 0x20087);
    assert(decode_utf8_to_codepoint("\xed\xa0\x80", 3) == 0xfffd); // surrogate
    assert(decode_utf8_to_codepoint("\xf0\x80\x80\x87", 4) == 0xfffd); // overlong
    assert(utf8font_find_glyph(0x87) && !utf8font_find_glyph(0x20087));
    assert(utf8font_measure_text(u8"中\u3401\U00020087") == 82);
    assert(vectorfont_memory().current_bytes == 0);

    // Fail after FT_New_Library succeeds, leaving module registration partial.
    utf8font_set_display_rotation(0, 128, 128);
    std::vector<uint8_t> low_memory(128 * 128 / 2, 0xff), box = low_memory;
    psram_allocations_left = 1;
    assert(utf8font_draw_glyph_buf(0x20087, 7, 9, low_memory.data(), 128, 128) == 40);
    assert(vectorfont_memory().current_bytes == 0);
    assert(utf8font_draw_missing_buf(7, 9, box.data(), 128, 128) == 40 && box == low_memory);
    psram_allocations_left = -1;

    for (int mode : {BB_MODE_1BPP, BB_MODE_4BPP}) {
        reader_mode = mode;
        for (int angle : {0, 90, 180, 270}) {
            const int w = 160, h = 128;
            const int logical_w = angle % 180 ? h : w;
            const int logical_h = angle % 180 ? w : h;
            const int bytes = mode == BB_MODE_1BPP ? w * h / 8 : w * h / 2;
            utf8font_set_display_rotation(angle, w, h);
            std::vector<uint8_t> frame(bytes, 0xff), missing = frame, inverted(bytes);
            std::vector<uint8_t> expected = frame;
            std::vector<uint8_t> expected_inverted(bytes);
            assert(utf8font_draw_glyph_styled_buf(0x20087, 7, 9, frame.data(),
                logical_w, logical_h, UTF8FONT_STYLE_NORMAL) == 40);
            const uint8_t* cell = vectorfont_reader_glyph(0x20087, 40);
            assert(cell && utf8font_draw_glyph_inverted_buf(0x20087, 7, 9,
                inverted.data(), logical_w, logical_h) == 40);
            for (int y = 0; y < 40; ++y) {
                for (int x = 0; x < 40; ++x) {
                    const uint8_t pair = cell[y * 20 + x / 2];
                    const uint8_t gray = x % 2 ? pair & 15 : pair >> 4;
                    int nx = x + 7, ny = y + 9;
                    if (angle == 90) { nx = y + 9; ny = h - 1 - (x + 7); }
                    if (angle == 180) { nx = w - 1 - nx; ny = h - 1 - ny; }
                    if (angle == 270) { nx = w - 1 - (y + 9); ny = x + 7; }
                    if (mode == BB_MODE_1BPP) {
                        if (gray <= 5) expected[ny * (w / 8) + nx / 8] &= ~(0x80 >> (nx & 7));
                        if (gray < 15) expected_inverted[ny * (w / 8) + nx / 8] |= 0x80 >> (nx & 7);
                    } else {
                        uint8_t& out = expected[ny * (w / 2) + nx / 2];
                        uint8_t& inv = expected_inverted[ny * (w / 2) + nx / 2];
                        if (nx % 2) out = (out & 0xf0) | gray;
                        else out = (out & 0x0f) | (gray << 4);
                        if (nx % 2) inv = (inv & 0xf0) | (15 - gray);
                        else inv = (inv & 0x0f) | ((15 - gray) << 4);
                    }
                }
            }
            assert(frame == expected && frame != missing && inverted == expected_inverted);
            assert(utf8font_draw_missing_buf(7, 9, missing.data(), logical_w, logical_h) == 40);
            assert(frame != missing);
            frame.assign(bytes, 0xff);
            assert(utf8font_draw_glyph_buf(0x20bb7, 7, 9, frame.data(), logical_w, logical_h) == 40);
            assert(frame == missing);
        }
    }
    const uint8_t* rare = vectorfont_reader_glyph(0x4e02, 40);
    assert(rare);
    const std::vector<uint8_t> expected(rare, rare + 40 * 20);
    memset(callback_cell, 15, sizeof(callback_cell));
    callback_called = false;
    assert(utf8font_draw_glyph(0x4e02, 0, 0, plot_reader_cell) == 40 && callback_called);
    for (int i = 0; i < 40 * 40; ++i)
        assert(callback_cell[i] == (i % 2 ? expected[i / 2] & 15 : expected[i / 2] >> 4));
    assert(vectorfont_memory().current_bytes == 0);
    assert(utf8font_select_font(UTF8FONT_HEADING));
    assert(utf8font_measure_text(u8"中\u3401\U00020087") == 202);
    const uint8_t* cached = vectorfont_reader_glyph(0x3401, 100);
    assert(cached);
    const auto before_hit = vectorfont_memory();
    assert(vectorfont_reader_glyph(0x3401, 100) == cached);
    assert(vectorfont_memory().current_bytes == before_hit.current_bytes);
    assert(!vectorfont_reader_glyph(0x3401, 129));
    for (uint32_t cp = 0x3400; cp < 0x3420; ++cp) {
        assert(vectorfont_reader_glyph(cp, 128));
        assert(vectorfont_memory().peak_bytes < 2 * 1024 * 1024);
    }
    utf8font_trim_glyph_cache();
    assert(vectorfont_memory().current_bytes == 0);
    utf8font_deinit();
    utf8font_set_mode_callback(nullptr);
    std::puts("PASS: 32-bit bitmap/outline text, inverted and reentrant callback fallbacks, rotations, bounded cache");
}

static FT_Face face(VectorFont font, int size) {
    FT_Face result;
    const std::string path = font_dir + "/" + vectorfont_filename(font);
    assert(!FT_New_Face(reference, path.c_str(), 0, &result));
    assert(!FT_Select_Charmap(result, FT_ENCODING_UNICODE));
    assert(!FT_Set_Pixel_Sizes(result, 0, size));
    return result;
}

static std::string utf8(uint32_t cp) {
    std::string result;
    if (cp < 0x80) result += (char)cp;
    else if (cp < 0x800) {
        result += (char)(0xc0 | (cp >> 6)); result += (char)(0x80 | (cp & 63));
    } else if (cp < 0x10000) {
        result += (char)(0xe0 | (cp >> 12)); result += (char)(0x80 | ((cp >> 6) & 63)); result += (char)(0x80 | (cp & 63));
    } else {
        result += (char)(0xf0 | (cp >> 18)); result += (char)(0x80 | ((cp >> 12) & 63));
        result += (char)(0x80 | ((cp >> 6) & 63)); result += (char)(0x80 | (cp & 63));
    }
    return result;
}

static std::vector<uint32_t> scalars(const char* text) {
    std::vector<uint32_t> result;
    const uint8_t* p = (const uint8_t*)text;
    while (*p) {
        uint32_t cp = *p++;
        int count = 0;
        if (cp >= 0xf0) { cp &= 7; count = 3; }
        else if (cp >= 0xe0) { cp &= 15; count = 2; }
        else if (cp >= 0xc0) { cp &= 31; count = 1; }
        while (count--) cp = (cp << 6) | (*p++ & 63);
        result.push_back(cp);
    }
    return result;
}

// Independent whole-bitmap FreeType reference. Production uses only outlines
// and direct spans; this catches placement, clipping, polarity and stride bugs.
static VectorFontMetrics reference_draw(FASTEPD& display, VectorFont font, int size,
                                         const char* text, int x, int baseline,
                                         uint8_t fg = 0, uint8_t bg = 15) {
    VectorFontMetrics metrics;
    for (uint32_t cp : scalars(text)) {
        const VectorFont latin[] = {VECTORFONT_ENGLISH, VECTORFONT_CHINESE_1, VECTORFONT_CHINESE_2};
        const VectorFont chinese[] = {VECTORFONT_CHINESE_1, VECTORFONT_CHINESE_2, VECTORFONT_ENGLISH};
        FT_Face selected = nullptr;
        for (int i = 0; i < (font == VECTORFONT_AUTO ? 3 : 1); ++i) {
            VectorFont choice = font == VECTORFONT_AUTO ? (cp <= 0x024f ? latin[i] : chinese[i]) : font;
            selected = face(choice, size);
            const FT_UInt index = FT_Get_Char_Index(selected, cp);
            if (index) {
                assert(!FT_Load_Glyph(selected, index, FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT | FT_LOAD_NO_BITMAP));
                break;
            }
            FT_Done_Face(selected); selected = nullptr;
        }
        assert(selected);
        FT_GlyphSlot glyph = selected->glyph;
        FT_BBox box;
        FT_Outline_Get_CBox(&glyph->outline, &box);
        const int left = metrics.advance + (int)(box.xMin >> 6);
        const int right = metrics.advance + (int)((box.xMax + 63) >> 6);
        const int top = -(int)((box.yMax + 63) >> 6), bottom = -(int)(box.yMin >> 6);
        if (glyph->outline.n_points && right > left && bottom > top) {
            if (!metrics.has_ink) {
                metrics.left = left; metrics.right = right; metrics.top = top; metrics.bottom = bottom;
                metrics.has_ink = true;
            } else {
                metrics.left = std::min(metrics.left, left); metrics.right = std::max(metrics.right, right);
                metrics.top = std::min(metrics.top, top); metrics.bottom = std::max(metrics.bottom, bottom);
            }
        }
        assert(!FT_Render_Glyph(glyph, FT_RENDER_MODE_NORMAL));
        const FT_Bitmap& bitmap = glyph->bitmap;
        for (unsigned row = 0; row < bitmap.rows; ++row)
            for (unsigned col = 0; col < bitmap.width; ++col) {
                const int coverage = bitmap.buffer[row * bitmap.pitch + col];
                if (!coverage) continue;
                const int px = x + metrics.advance + glyph->bitmap_left + (int)col;
                const int py = baseline - glyph->bitmap_top + (int)row;
                if (px < 0 || py < 0 || px >= display.width() || py >= display.height()) continue;
                uint8_t color = (fg * coverage + bg * (255 - coverage) + 127) / 255;
                if (display.getMode() == BB_MODE_1BPP) color = color <= 5 ? BBEP_BLACK : BBEP_WHITE;
                display.referencePixel(px, py, color);
            }
        metrics.advance += (int)((glyph->advance.x + 32) >> 6);
        FT_Done_Face(selected);
    }
    return metrics;
}

static void same_metrics(const VectorFontMetrics& a, const VectorFontMetrics& b) {
    assert(a.advance == b.advance && a.has_ink == b.has_ink);
    assert(a.left == b.left && a.right == b.right && a.top == b.top && a.bottom == b.bottom);
}

static void compare(VectorFont font, int size, const char* text, int x, int baseline,
                     int rotation = 0, int mode = BB_MODE_4BPP, int fg = 0, int bg = 15,
                     int gray_tolerance = 0) {
    FASTEPD actual(1404, 1872, rotation, mode), expected(1404, 1872, rotation, mode);
    actual.clear(bg);
    expected.clear(bg);
    VectorFontMetrics measured, drawn;
    assert(vectorfont_measure_text(font, size, text, &measured));
    const bool ok = vectorfont_draw_text(actual, font, size, text, x, baseline, &drawn, fg, bg);
    if (!ok) std::fprintf(stderr, "draw failed: %s\n", vectorfont_error_string(vectorfont_last_error()));
    assert(ok);
    same_metrics(measured, drawn);
    same_metrics(measured, reference_draw(expected, font, size, text, x, baseline, fg, bg));
    if (actual.pixels != expected.pixels) {
        size_t different = 0;
        int max_difference = 0;
        for (size_t i = 0; i < actual.pixels.size(); ++i) if (actual.pixels[i] != expected.pixels[i]) {
            max_difference = std::max(max_difference, std::abs((int)actual.pixels[i] - expected.pixels[i]));
            ++different;
        }
        // The clipped negative-bearing curve in 'j' differs by one gray level
        // at one pixel between FreeType's full-bitmap and direct-span paths.
        if (different > 2 || max_difference > gray_tolerance) {
            std::fprintf(stderr, "different pixels=%zu max delta=%d font=%d size=%d xy=%d,%d rotation=%d\n", different, max_difference, font, size, x, baseline, rotation);
            assert(false);
        }
    }
}

static void write_pgm(const std::string& path, const FASTEPD& display) {
    FILE* f = std::fopen(path.c_str(), "wb"); assert(f);
    std::fprintf(f, "P5\n%d %d\n255\n", display.native_w, display.native_h);
    for (uint8_t p : display.pixels) { const uint8_t value = p * 17; std::fwrite(&value, 1, 1, f); }
    std::fclose(f);
}

static void check_system_screens(int width, int height, int mode, const std::string& output) {
    FASTEPD boot(width, height, 0, mode), clock(width, height, 0, mode);
    assert(system_draw_boot_title(boot));
    assert(system_draw_alarm_clock(clock, "07:05"));
    assert(boot.circles.size() == 6 && clock.circles.empty());
    int mark_bottom = 0;
    for (int i = 0; i < 6; i += 2) {
        const auto& outer = boot.circles[i];
        const auto& inner = boot.circles[i + 1];
        assert(outer.x == inner.x && outer.y == inner.y);
        assert(outer.color == BBEP_BLACK && inner.color == (mode == BB_MODE_1BPP ? BBEP_WHITE : 15) && outer.radius > inner.radius);
        assert(boot.pixels[outer.y * width + outer.x] == 15); // Hollow ring.
        for (int dy = -inner.radius + 1; dy < inner.radius; ++dy)
            for (int dx = -inner.radius + 1; dx < inner.radius; ++dx)
                if (dx * dx + dy * dy < (inner.radius - 1) * (inner.radius - 1))
                    assert(boot.pixels[(outer.y + dy) * width + outer.x + dx] == 15);
        mark_bottom = std::max(mark_bottom, outer.y + outer.radius + 1);
    }
    int title_top = height;
    for (int y = mark_bottom; y < height; ++y)
        for (int x = 0; x < width; ++x)
            if (boot.pixels[y * width + x] < 15) title_top = std::min(title_top, y);
    assert(title_top - mark_bottom >= std::min(width, height) / 20);
    size_t gray_edges = 0;
    int text_left = width, text_right = -1;
    for (int y = title_top; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const uint8_t pixel = boot.pixels[y * width + x];
            if (pixel > 0 && pixel < 15) ++gray_edges;
            if (pixel < 15) { text_left = std::min(text_left, x); text_right = std::max(text_right, x); }
        }
    assert(mode == BB_MODE_4BPP ? gray_edges > 100 : gray_edges == 0);
    assert(text_right - text_left <= width * 3 / 4); // Relaxed Logo text width.
    int left = width, right = -1, top = height, bottom = -1;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) if (boot.pixels[y * width + x] < 15) {
            left = std::min(left, x); right = std::max(right, x);
            top = std::min(top, y); bottom = std::max(bottom, y);
        }
    assert(right > left && bottom > top);
    assert(left >= width / 25 && right < width - width / 25);
    assert(std::abs(left + right + 1 - width) < width / 30);
    assert(std::abs(top + bottom + 1 - height) < height / 30);
    assert(bottom - top > height / 5); // Large text rather than the old 80px label.

    // Locate the clock's large ink band independently of the small label.
    std::vector<bool> row_ink(height, false);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) if (clock.pixels[y * width + x] < 15) row_ink[y] = true;
    int longest_top = 0, longest_bottom = 0;
    for (int y = 0; y < height;) {
        if (!row_ink[y]) { ++y; continue; }
        const int start = y;
        while (y < height && row_ink[y]) ++y;
        if (y - start > longest_bottom - longest_top) { longest_top = start; longest_bottom = y; }
    }
    assert(longest_bottom - longest_top > height / 8);
    assert(std::abs(longest_top + longest_bottom - height) < height / 30);
    left = width; right = -1;
    for (int y = longest_top; y < longest_bottom; ++y)
        for (int x = 0; x < width; ++x) if (clock.pixels[y * width + x] < 15) {
            left = std::min(left, x); right = std::max(right, x);
        }
    assert(std::abs(left + right + 1 - width) < width / 30);
    assert(left >= width / 25 && right < width - width / 25);
    if (!output.empty()) {
        write_pgm(output + "/boot-preview.pgm", boot);
        write_pgm(output + "/alarm-preview.pgm", clock);
    }
    vectorfont_close();
    assert(vectorfont_memory().current_bytes == 0);
}

int main(int argc, char** argv) {
    assert(argc == 4); font_dir = argv[1];
    assert(!FT_Init_FreeType(&reference));
    assert(vectorfont_memory().current_bytes == 0);
    assert(vectorfont_set_directory((font_dir + "/").c_str()));
    check_reader_fallback(argv[3]);
    for (int size : {100, 176}) {
        VectorFontMetrics metrics;
        assert(vectorfont_measure_text(VECTORFONT_AUTO, size, u8"中", &metrics));
        assert(vectorfont_glyph_advance(0x4e2d, size) == metrics.advance);
        FASTEPD scalar(320, 320), text(320, 320);
        assert(vectorfont_draw_glyph(scalar, 0x4e2d, size, 5, 220));
        assert(vectorfont_draw_text(text, VECTORFONT_AUTO, size, u8"中", 5, 220));
        assert(scalar.pixels == text.pixels);
    }
    assert(!vectorfont_filename(VECTORFONT_AUTO));
    const char* chinese = u8"闹钟 星期一";
    for (int size : {40, 300, 600, 1200}) {
        compare(VECTORFONT_CHINESE_1, size, chinese, 20, 900);
        compare(VECTORFONT_CHINESE_2, size, chinese, 20, 900);
        compare(VECTORFONT_ENGLISH, size, "07:30 AM", 20, 900);
    }
    for (int rotation : {0, 90, 180, 270})
        for (int mode : {BB_MODE_1BPP, BB_MODE_4BPP}) {
            compare(VECTORFONT_AUTO, 600, u8"07:30 闹钟", -140, 420, rotation, mode);
            compare(VECTORFONT_AUTO, 300, u8"星期一 18:45", 1000, 1900, rotation, mode, 15, 0);
        }
    compare(VECTORFONT_ENGLISH, 600, "j 1", -80, 140, 0, BB_MODE_4BPP, 0, 15, 1); // Negative bearing/top clipping.
    compare(VECTORFONT_CHINESE_2, 600, u8"钟", 3000, -100); // Completely outside.
    VectorFontMetrics metrics;
    assert(vectorfont_measure_text(VECTORFONT_ENGLISH, 600, "   ", &metrics));
    assert(metrics.advance > 0 && !metrics.has_ink);
    assert(vectorfont_measure_text(VECTORFONT_ENGLISH, 600, "", &metrics));
    assert(metrics.advance == 0 && !metrics.has_ink);
    assert(vectorfont_measure_text(VECTORFONT_CHINESE_2, 600, u8"钟", &metrics));
    assert(metrics.advance > 255 && metrics.bottom - metrics.top > 255);

    // Find real coverage differences to exercise fallback and 32-bit codepoints.
    FT_Face chinese1 = face(VECTORFONT_CHINESE_1, 600), chinese2 = face(VECTORFONT_CHINESE_2, 600);
    uint32_t fallback_cp = 0, supplementary = 0;
    FT_UInt glyph_index;
    for (FT_ULong cp = FT_Get_First_Char(chinese2, &glyph_index); glyph_index;
         cp = FT_Get_Next_Char(chinese2, cp, &glyph_index)) {
        if (!fallback_cp && cp >= 0x4e00 && cp <= 0x9fff && !FT_Get_Char_Index(chinese1, cp)) fallback_cp = (uint32_t)cp;
        if (!supplementary && cp >= 0x20000 && cp <= 0x3134f) supplementary = (uint32_t)cp;
    }
    FT_Done_Face(chinese1); FT_Done_Face(chinese2);
    assert(fallback_cp && supplementary);
    compare(VECTORFONT_AUTO, 600, utf8(fallback_cp).c_str(), 50, 800);
    compare(VECTORFONT_CHINESE_2, 600, utf8(supplementary).c_str(), 50, 800);
    std::printf("PASS: actual font pixels at 40/300/600/1200px, rotations, clipping, 1/4bpp, fallback U+%04X, supplementary U+%X\n", fallback_cp, supplementary);

    for (const char* malformed : {"\x80", "\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe4\xb8", "\xf0\x9f"}) {
        assert(!vectorfont_measure_text(VECTORFONT_AUTO, 300, malformed, &metrics));
        assert(vectorfont_last_error() == VECTORFONT_INVALID_UTF8);
    }
    assert(!vectorfont_measure_text(VECTORFONT_AUTO, 0, "1", &metrics));
    assert(!vectorfont_measure_text(VECTORFONT_AUTO, 4097, "1", &metrics));
    assert(!vectorfont_measure_text((VectorFont)99, 300, "1", &metrics));
    assert(!vectorfont_measure_text(VECTORFONT_AUTO, 300, nullptr, &metrics));
    assert(!vectorfont_measure_text(VECTORFONT_AUTO, 300, "1", nullptr));
    assert(!vectorfont_measure_text(VECTORFONT_AUTO, 300, "a\nb", &metrics));
    assert(!vectorfont_measure_text(VECTORFONT_AUTO, 300, utf8(0x10ffff).c_str(), &metrics));
    assert(vectorfont_last_error() == VECTORFONT_MISSING_GLYPH);
    assert(!vectorfont_set_directory(nullptr));
    vectorfont_close(); vectorfont_close();
    assert(vectorfont_memory().current_bytes == 0);
    assert(vectorfont_set_directory((font_dir + "/missing").c_str()));
    assert(!vectorfont_measure_text(VECTORFONT_CHINESE_1, 300, "1", &metrics));
    assert(vectorfont_last_error() == VECTORFONT_FILE_ERROR);
    // The first font is malformed and the English font is missing here.
    // AUTO must still reach Chinese 2, while an explicit font reports error.
    assert(vectorfont_set_directory(argv[3]));
    assert(!vectorfont_measure_text(VECTORFONT_CHINESE_1, 300, "1", &metrics));
    assert(vectorfont_last_error() == VECTORFONT_DECODE_ERROR);
    assert(vectorfont_measure_text(VECTORFONT_AUTO, 300, u8"闹钟 08:00", &metrics));
    vectorfont_close();
    assert(vectorfont_memory().current_bytes == 0);
    assert(vectorfont_set_directory(font_dir.c_str()));
    for (int i = 0; i < 12; ++i) {
        assert(vectorfont_measure_text((VectorFont)(i % 3), 600, "8", &metrics));
        vectorfont_close();
        assert(vectorfont_memory().current_bytes == 0);
    }
    assert(vectorfont_measure_text(VECTORFONT_CHINESE_2, 600, u8"钟", &metrics));
    sd_deinit();
    assert(unmounts == 1);
    assert(vectorfont_measure_text(VECTORFONT_CHINESE_1, 600, u8"钟", &metrics));
    assert(sd_reinit() && unmounts == 2);
    assert(vectorfont_measure_text(VECTORFONT_ENGLISH, 600, "8", &metrics));
    g_sd_freq_khz = 0;
    assert(!sd_reinit() && unmounts == 3);
    assert(vectorfont_memory().current_bytes == 0);
    std::puts("PASS: live font resources released before SD unmount/remount, including failed remount");
    std::puts("PASS: invalid UTF-8/arguments, missing glyph/file, font switching and close/reopen");

    vectorfont_close();
    assert(vectorfont_measure_text(VECTORFONT_CHINESE_2, 40, u8"钟", &metrics));
    const auto small = vectorfont_memory();
    assert(vectorfont_measure_text(VECTORFONT_CHINESE_2, 600, u8"钟", &metrics));
    const auto large = vectorfont_memory();
    assert(large.current_bytes < small.current_bytes + 16384); // Outline storage does not scale with bitmap area.
    std::printf("FreeType live allocations: 40px=%zu B, 600px=%zu B, peak=%zu B\n", small.current_bytes, large.current_bytes, large.peak_bytes);

    FASTEPD preview(1404, 1872);
    assert(vectorfont_draw_text(preview, VECTORFONT_ENGLISH, 500, "07:30", 55, 480));
    assert(vectorfont_draw_text(preview, VECTORFONT_CHINESE_1, 300, u8"闹钟", 360, 900));
    assert(vectorfont_draw_text(preview, VECTORFONT_CHINESE_2, 300, u8"闹钟", 360, 1300));
    assert(vectorfont_draw_text(preview, VECTORFONT_AUTO, 110, u8"星期一  稍后提醒  08:00", 60, 1570));
    write_pgm(std::string(argv[2]) + "/preview.pgm", preview);
    const auto drawn_memory = vectorfont_memory();
    std::printf("Preview FreeType allocations: live=%zu B, peak=%zu B (no glyph bitmaps cached)\n", drawn_memory.current_bytes, drawn_memory.peak_bytes);
    vectorfont_close();
    for (int mode : {BB_MODE_1BPP, BB_MODE_4BPP}) {
        check_system_screens(1404, 1872, mode, "");
        check_system_screens(2070, 2760, mode, mode == BB_MODE_4BPP ? argv[2] : "");
    }
    std::puts("PASS: real boot-title and five-minute clock layouts centered at OC1/TC2 sizes in 1/4bpp");
    FT_Done_FreeType(reference);
}
