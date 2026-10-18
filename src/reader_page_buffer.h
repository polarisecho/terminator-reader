#pragma once
#include <stddef.h>
#include <stdint.h>

class FASTEPD;

// One immutable displayed page, paired with FastEPD's existing work arena.
// The work arena can hold next-page composition, menus or 1bpp overlays.
class ReaderPageBuffer {
public:
    bool reserve(FASTEPD& disp);
    void release();
    void invalidate() { page_ = -1; }
    bool capture(FASTEPD& disp, int page);
    const uint8_t* get(FASTEPD& disp, int page) const;
    bool restore(FASTEPD& disp, int page) const;
private:
    uint8_t* pixels_ = nullptr;
    size_t bytes_ = 0;
    int page_ = -1;
    int width_ = 0, height_ = 0, rotation_ = 0;
};
