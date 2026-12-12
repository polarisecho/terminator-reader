#pragma once

#include <stddef.h>
#include <stdint.h>

// Conservative paper/ink test on decoded source pixels. Count boundaries in
// both axes so horizontal rules in diagrams contribute as well as vertical ones.
struct DocumentImageContrast {
  static constexpr size_t kMaxSourcePixels = 2U * 1024U * 1024U;
  uint8_t* source = nullptr;
  int rows = 0;
  uint32_t paper = 0;
  uint32_t ink = 0;
  uint32_t ink_edges = 0;

  static bool fits(int width, int height) {
    return width > 0 && height > 0 && (size_t)width <= kMaxSourcePixels / height;
  }

  void count_row(const uint8_t* pixels, const uint8_t* above, int width) {
    bool previous_ink = pixels[0] <= 135;
    for (int x = 0; x < width; ++x) {
      const bool current_ink = pixels[x] <= 135;
      paper += pixels[x] >= 235;
      ink += current_ink;
      ink_edges += (current_ink != previous_ink) + (current_ink != (above[x] <= 135));
      previous_ink = current_ink;
    }
  }

  bool white_document(uint32_t pixels) const {
    return pixels && paper * 100 >= pixels * 85 && (paper + ink) * 100 >= pixels * 92 &&
           ink * 200 >= pixels && ink_edges * 2 >= ink;
  }

  // Continuous curve for white paper. Gray ink becomes darker uniformly; the
  // transition and near-white background stay separate without a width test.
  static uint8_t ink_gray(int gray) {
    const int range = 110;
    const int distance = gray <= 121 ? 0 : gray >= 231 ? range : gray - 121;
    return (255 * distance * distance + (range * range) / 2) / (range * range);
  }
};
