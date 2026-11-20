#pragma once
#include <stdint.h>

inline uint8_t cover_blend(uint8_t previous, int paint, int coverage) {
    const int target = paint < 0 ? 15 - previous : paint;
    return (target * coverage + previous * (15 - coverage) + 7) / 15;
}
