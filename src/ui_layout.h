#pragma once

#include <stdint.h>

// UI measurements are authored against the ED115OC1 portrait canvas
// (2070 x 2760 after the 90-degree rotation). ED103TC2 has the same aspect
// ratio, so non-font geometry can scale from the logical short side.
struct UiLayout {
    int short_side;

    bool compact() const { return short_side < 1800; }

    int px(int ed115_pixels) const {
        if (ed115_pixels == 0 || short_side == 2070) return ed115_pixels;
        const int64_t scaled =
            static_cast<int64_t>(ed115_pixels) * short_side;
        return static_cast<int>((scaled + 1035) / 2070);
    }
};

inline UiLayout ui_layout(int width, int height) {
    return {width < height ? width : height};
}

