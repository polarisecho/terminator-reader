#include "reader_footer_overlay.h"
#include "FastEPD.h"
#include "utf8font.h"
#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct FooterCanvas {
    uint8_t* pixels = nullptr;
    uint8_t* mask = nullptr;
    bool erasing = false;
    int logical_w, logical_h, rotation;
    int x, y, w, h;

    void native(int& px, int& py) const {
        const int old_x = px, old_y = py;
        if (rotation == 90) { px = old_y; py = logical_w - 1 - old_x; }
        else if (rotation == 180) { px = logical_w - 1 - old_x; py = logical_h - 1 - old_y; }
        else if (rotation == 270) { px = logical_h - 1 - old_y; py = old_x; }
    }

    void mark(int px, int py, bool black) {
        if (px < 0 || py < 0 || px >= w || py >= h) return;
        const int offset = py * ((w + 7) / 8) + px / 8;
        const uint8_t bit = 0x80 >> (px & 7);
        mask[offset] |= bit;
        if (black) pixels[offset] &= ~bit;
    }
};

FASTEPD* last_display = nullptr;
uint32_t last_serial = 0;
int last_width = 0, last_height = 0, last_rotation = 0, last_font_height = 0;
char last_text[16] = {};

// Font callbacks are synchronous. Only this tiny canvas is exposed to them;
// global font/display mode and both full-page buffers stay untouched.
FooterCanvas* drawing = nullptr;
void footer_pixel(int x, int y, uint8_t color) {
    if (!drawing || color > 5) return;
    drawing->native(x, y);
    x -= drawing->x;
    y -= drawing->y;
    if (drawing->erasing) {
        // Dilate the old ink, not its rectangular bounds. Include diagonals
        // and internal glyph edges; unrelated whitespace stays idle.
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) drawing->mark(x + dx, y + dy, false);
    } else {
        drawing->mark(x, y, true);
    }
}

int label_ink_width(const char* text) {
    int pen = 0, right = 0;
    for (const char* p = text; *p; ++p) {
        const GlyphInfo* glyph = utf8font_find_glyph((uint8_t)*p);
        const int advance = get_glyph_adv_width((uint8_t)*p);
        right = max(right, pen + (glyph
            ? max(advance, (int)glyph->glyph_offset_width + glyph->glyph_width)
            : advance));
        pen += advance;
    }
    return right;
}
}

void reader_footer_overlay(FASTEPD& display, const char* text,
                            const char* previous_if_unknown) {
    if (!text) text = "";
    if (strlen(text) >= sizeof(last_text)) return;
    const FontIndexHeader* header = utf8font_header();
    const int font_h = header ? header->glyph_height : 100;
    FooterCanvas canvas;
    canvas.logical_w = display.width();
    canvas.logical_h = display.height();
    canvas.rotation = display.getRotation();
    const bool known = last_display == &display && last_serial == display.fullUpdateSerial() &&
        last_width == canvas.logical_w && last_height == canvas.logical_h &&
        last_rotation == canvas.rotation && last_font_height == font_h;
    const char* previous = known ? last_text : (previous_if_unknown ? previous_if_unknown : "");
    if (!previous[0] && !text[0]) return;
    const int center = canvas.logical_w * 3 / 4;
    int left = center, right = center;
    const char* labels[] = {"SHIFT", "saving", text, previous};
    for (const char* label : labels) {
        const int start = center - utf8font_measure_text(label) / 2;
        left = min(left, start);
        right = max(right, start + label_ink_width(label));
    }
    const int text_y = canvas.logical_h - font_h - 20;
    // One-pixel cleanup margin, plus the full descender area down to the edge.
    left = max(0, left - 1);
    right = min(canvas.logical_w - 1, right + 1);
    int top = max(0, text_y - 1), bottom = canvas.logical_h - 1;
    canvas.native(left, top);
    canvas.native(right, bottom);
    canvas.x = min(left, right);
    canvas.y = min(top, bottom);
    canvas.w = abs(right - left) + 1;
    canvas.h = abs(bottom - top) + 1;
    const size_t size = (size_t)((canvas.w + 7) / 8) * canvas.h;
    canvas.pixels = (uint8_t*)ps_malloc(size * 2);
    if (!canvas.pixels) {
        Serial.printf("reader footer: allocation failed (%u bytes)\n", (unsigned)(size * 2));
        return;
    }
    memset(canvas.pixels, 0xff, size);
    canvas.mask = canvas.pixels + size;
    memset(canvas.mask, 0, size);
    drawing = &canvas;
    bool rendered = true;
    for (int pass = 0; pass < 2 && rendered; ++pass) {
        canvas.erasing = pass == 0;
        const char* label = canvas.erasing ? previous : text;
        int pen = center - utf8font_measure_text(label) / 2;
        for (const char* p = label; *p; ++p) {
            const int advance = utf8font_draw_glyph((uint8_t)*p, pen, text_y, footer_pixel);
            if (!advance) { rendered = false; break; }
            pen += advance;
        }
    }
    drawing = nullptr;
    if (rendered) {
        const int rc = display.partialUpdateRegion(canvas.pixels, canvas.x, canvas.y,
                                                   canvas.w, canvas.h, false, canvas.mask);
        if (rc != BBEP_SUCCESS) Serial.printf("reader footer: update failed rc=%d\n", rc);
        else {
            last_display = &display;
            last_serial = display.fullUpdateSerial();
            last_width = canvas.logical_w;
            last_height = canvas.logical_h;
            last_rotation = canvas.rotation;
            last_font_height = font_h;
            strcpy(last_text, text);
        }
    }
    free(canvas.pixels);
}
