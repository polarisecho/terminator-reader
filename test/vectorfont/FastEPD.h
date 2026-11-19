#pragma once
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

// Fail promptly without the Windows CRT assertion dialog in unattended tests.
#undef assert
#define assert(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Check failed: %s (%s:%d)\n", #condition, __FILE__, __LINE__); \
    std::exit(1); } } while (0)

constexpr int BB_MODE_1BPP = 1, BB_MODE_4BPP = 3;
constexpr uint8_t BBEP_BLACK = 0, BBEP_WHITE = 1;
constexpr int BBEP_SUCCESS = 0, BBEP_ERROR_BAD_PARAMETER = -1;
struct FASTEPDSTATE {
    int native_width, width, height, rotation, last_error;
    uint8_t* pCurrent;
};
// Compile the actual checked and fast packed pixel writers. Only the state
// fields they access are modeled; framebuffer addressing is production code.
#include "pixel_under_test.inc"
// Rotation-aware host surface for compiling the unchanged display adapter.
class FASTEPD {
public:
    int native_w, native_h, rotation, mode;
    std::vector<uint8_t> pixels;
    std::vector<uint8_t> packed;
    struct Circle { int x, y, radius; uint8_t color; };
    std::vector<Circle> circles;
    FASTEPD(int w, int h, int angle = 0, int depth = BB_MODE_4BPP)
        : native_w(w), native_h(h), rotation(angle), mode(depth), pixels(w * h, 15), packed(w * h / 2, 255) {}
    int width() { return rotation == 90 || rotation == 270 ? native_h : native_w; }
    int height() { return rotation == 90 || rotation == 270 ? native_w : native_h; }
    int getMode() { return mode; }
    int loadBMP(uint8_t*, int, int, int, int) { return BBEP_ERROR_BAD_PARAMETER; }
    void clear(uint8_t gray) {
        std::fill(pixels.begin(), pixels.end(), gray);
        std::fill(packed.begin(), packed.end(), gray * 17);
    }
    void fillRect(int x, int y, int w, int h, uint8_t color) {
        for (int py = y; py < y + h; ++py)
            for (int px = x; px < x + w; ++px)
                if (px >= 0 && px < width() && py >= 0 && py < height()) drawPixel(px, py, color);
    }
    void fillCircle(int x, int y, int radius, uint8_t color) {
        circles.push_back({x, y, radius, color});
        for (int dy = -radius; dy <= radius; ++dy)
            for (int dx = -radius; dx <= radius; ++dx)
                if (dx * dx + dy * dy <= radius * radius &&
                    x + dx >= 0 && x + dx < width() && y + dy >= 0 && y + dy < height())
                    drawPixel(x + dx, y + dy, color);
    }
    void drawPixel(int x, int y, uint8_t color) {
        assert(x >= 0 && x < width() && y >= 0 && y < height());
        if (mode == BB_MODE_4BPP) {
            FASTEPDSTATE state{native_w, width(), height(), rotation, 0, packed.data()};
            assert(bbepSetPixel16Clr(&state, x, y, color) == BBEP_SUCCESS);
        }
        const int old_x = x;
        if (rotation == 90) { x = y; y = native_h - 1 - old_x; }
        else if (rotation == 180) { x = native_w - 1 - x; y = native_h - 1 - y; }
        else if (rotation == 270) { x = native_w - 1 - y; y = old_x; }
        // Match the production bbepSetPixel2Clr contract, then normalize to
        // 0..15 for comparison/preview. Mono WHITE is 1, not grayscale 15.
        if (mode == BB_MODE_1BPP) pixels[y * native_w + x] = color == BBEP_WHITE ? 15 : 0;
        else {
            const int index = y * native_w + (x & ~1);
            const uint8_t pair = packed[index / 2];
            pixels[index] = pair >> 4;
            pixels[index + 1] = pair & 15;
        }
    }
    // Independent logical-to-native reference used by the bitmap oracle.
    void referencePixel(int x, int y, uint8_t color) {
        const int old_x = x;
        if (rotation == 90) { x = y; y = native_h - 1 - old_x; }
        else if (rotation == 180) { x = native_w - 1 - x; y = native_h - 1 - y; }
        else if (rotation == 270) { x = native_w - 1 - y; y = old_x; }
        pixels[y * native_w + x] = mode == BB_MODE_1BPP ? (color == BBEP_WHITE ? 15 : 0) : color;
    }
};
