#include "reader_page_buffer.h"
#include "FastEPD.h"
#include "utf8font.h"
#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

bool ReaderPageBuffer::reserve(FASTEPD& disp) {
    const int w = disp.width(), h = disp.height();
    if (w <= 0 || h <= 0) return false;
    const size_t bytes = (size_t)w * h / 2;
    if (pixels_ && bytes_ == bytes) return true;
    release();
    pixels_ = (uint8_t*)ps_malloc(bytes);
    if (!pixels_) {
        utf8font_trim_glyph_cache();
        pixels_ = (uint8_t*)ps_malloc(bytes);
    }
    if (!pixels_) {
        Serial.printf("reader: current-page buffer unavailable bytes=%u\n", (unsigned)bytes);
        return false;
    }
    bytes_ = bytes;
    Serial.printf("reader: current-page buffer allocated bytes=%u\n", (unsigned)bytes_);
    return true;
}

void ReaderPageBuffer::release() {
    free(pixels_);
    pixels_ = nullptr;
    bytes_ = 0;
    invalidate();
}

bool ReaderPageBuffer::capture(FASTEPD& disp, int page) {
    invalidate();
    if (page < 0 || disp.getMode() != BB_MODE_4BPP ||
        !disp.currentBuffer() || !reserve(disp)) return false;
    memcpy(pixels_, disp.currentBuffer(), bytes_);
    width_ = disp.width(); height_ = disp.height(); rotation_ = disp.getRotation();
    page_ = page;
    return true;
}

const uint8_t* ReaderPageBuffer::get(FASTEPD& disp, int page) const {
    return pixels_ && page >= 0 && page == page_ &&
        width_ == disp.width() && height_ == disp.height() &&
        rotation_ == disp.getRotation() ? pixels_ : nullptr;
}

bool ReaderPageBuffer::restore(FASTEPD& disp, int page) const {
    const uint8_t* source = get(disp, page);
    if (!source || !disp.currentBuffer()) return false;
    disp.setMode(BB_MODE_4BPP);
    memcpy(disp.currentBuffer(), source, bytes_);
    return true;
}
