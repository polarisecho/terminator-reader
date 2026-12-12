#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Detect short dark runs between brighter flanks in the resized bitmap.
// Keep the input separate so an expanded pixel can't trigger another expansion.
struct TableImageEnhancement {
  static constexpr int kRidgeRadius = 4;
  static constexpr int kRows = 2 * kRidgeRadius + 1;
  static constexpr int kContrast = 48; // Resized 8-bit gray, before panel mapping and FS.
  static constexpr int kShoulderContrast = 32;
  static constexpr int kBackgroundContrast = 80;
  static constexpr int kRidgeMaxGray = 96;
  static constexpr int kRidgeValleyTolerance = 8;
  static constexpr int kAlongStrokeVariation = 24;
  uint8_t* storage = nullptr;
  bool smooth_x = false;
  bool smooth_y = false;

  static size_t storage_size(int width) { return (size_t)width * kRows * 2; }

  uint8_t* source(int y, int width) const { return storage + (size_t)(y % kRows) * width; }
  uint8_t* output(int y, int width) const { return source(y, width) + (size_t)kRows * width; }

  template <typename Emit>
  void push(int y, int width, int height, const uint8_t* input, Emit emit) {
    memcpy(source(y, width), input, width);
    uint8_t* current = output(y, width);
    memcpy(current, input, width);
    enhance_horizontal(width, input, current);

    const bool final = y + 1 == height;
    // Delay the vertical test until both sides of its ridge window are ready.
    // At the bottom edge, flush runs with whatever flanks still fit.
    const int first_core = y - kRidgeRadius;
    const int last_core = final ? height - 2 : first_core;
    for (int core = first_core < 1 ? 1 : first_core; core <= last_core; ++core)
      enhance_vertical(core, width, height);

    const int first = y - kRows + 1;
    const int last = final ? y : first;
    for (int ready = first < 0 ? 0 : first; ready <= last; ++ready)
      emit(ready, output(ready, width));
  }

 private:
  void enhance_horizontal(int width, const uint8_t* input, uint8_t* current) const {
    const int minimum = smooth_x ? kShoulderContrast : kContrast;
    for (int x = 1; x + 1 < width; ++x) {
      const uint8_t first = input[x], left = input[x - 1];
      if (int(left) - first < minimum) continue;
      const uint8_t far_left = x >= 2 ? input[x - 2] : 0;
      const uint8_t next = input[x + 1];
      const uint8_t after = x + 2 < width ? input[x + 2] : 0;
      const uint8_t far_right = x + 3 < width ? input[x + 3] : 0;
      const int length = stroke_width(first, left, far_left, next, after, far_right, smooth_x);
      if (!length) continue;
      current[x] = 0;
      if (length == 2) current[x + 1] = 0;
      darken(current[x - 1], first);
      darken(current[x + length], length == 2 ? next : first);
    }
  }

  void enhance_vertical(int y, int width, int height) const {
    const int minimum = smooth_y ? kShoulderContrast : kContrast;
    const uint8_t* first = source(y, width);
    const uint8_t* left = source(y - 1, width);
    const uint8_t* far_left = y >= 2 ? source(y - 2, width) : nullptr;
    const uint8_t* next = source(y + 1, width);
    const uint8_t* after = y + 2 < height ? source(y + 2, width) : nullptr;
    const uint8_t* far_right = y + 3 < height ? source(y + 3, width) : nullptr;
    const uint8_t* up3 = y >= 3 ? source(y - 3, width) : nullptr;
    const uint8_t* up4 = y >= kRidgeRadius ? source(y - kRidgeRadius, width) : up3;
    const uint8_t* down4 = y + kRidgeRadius < height ? source(y + kRidgeRadius, width) : far_right;
    uint8_t* above = output(y - 1, width);
    uint8_t* current = output(y, width);
    uint8_t* below = output(y + 1, width);
    uint8_t* second_below = output(y + 2, width);
    const bool sharpen_y = smooth_y && up3 && far_right;
    for (int x = 0; x < width; ++x) {
      const int gray = first[x];
      if (int(left[x]) - gray >= minimum) {
        const int length = stroke_width(gray, left[x], far_left ? far_left[x] : 0,
            next[x], after ? after[x] : 0, far_right ? far_right[x] : 0, smooth_y);
        if (length) {
          current[x] = 0;
          darken(above[x], gray);
          if (length == 2) {
            below[x] = 0;
            darken(second_below[x], next[x]);
          } else darken(below[x], gray);
          continue;
        }
      }
      // Darken a continuous ridge even if its close flanks are too soft to
      // widen. Use only original pixels to judge it, and keep its footprint.
      if (gray > kRidgeMaxGray || !current[x]) continue;
      if ((sharpen_y && x > 0 && x + 1 < width &&
           is_ridge(gray, left[x], brighter(up3[x], up4[x]), next[x],
                    brighter(far_right[x], down4[x]), first[x - 1], first[x + 1])) ||
          (smooth_x && x >= 3 && x + 3 < width &&
           is_ridge(gray, first[x - 1], brighter(first[x - 3], x >= 4 ? first[x - 4] : 0),
                    first[x + 1], brighter(first[x + 3], x + 4 < width ? first[x + 4] : 0),
                    left[x], next[x])))
        current[x] = 0;
    }
  }

  static bool is_ridge(int gray, int near_a, int far_a, int near_b, int far_b,
                       int along_a, int along_b) {
    return gray <= near_a + kRidgeValleyTolerance && gray <= near_b + kRidgeValleyTolerance &&
           far_a - gray >= kShoulderContrast && far_b - gray >= kShoulderContrast &&
           brighter(far_a, far_b) - gray >= kBackgroundContrast &&
           along_a - gray <= kAlongStrokeVariation && along_b - gray <= kAlongStrokeVariation;
  }

  static int brighter(int a, int b) { return a > b ? a : b; }

  static bool is_flank(uint8_t near, uint8_t far, uint8_t stroke, bool smooth) {
    const int contrast = int(near) - stroke;
    return contrast >= kContrast ||
           (smooth && contrast >= kShoulderContrast && int(far) - stroke >= kBackgroundContrast);
  }

  static int stroke_width(uint8_t first, uint8_t left, uint8_t far_left, uint8_t next,
                          uint8_t after, uint8_t far_right, bool smooth) {
    if (!is_flank(left, far_left, first, smooth)) return 0;
    if (is_flank(next, after, first, smooth)) return 1;
    // Test the flanks against the lighter of the two core pixels. A pair with
    // a strong step between its pixels belongs to the single-pixel detector.
    const uint8_t lighter = first > next ? first : next;
    const uint8_t darker = first < next ? first : next;
    const int minimum = smooth ? kShoulderContrast : kContrast;
    if (int(lighter) - darker >= minimum) return 0;
    return is_flank(left, far_left, lighter, smooth) &&
           is_flank(after, far_right, lighter, smooth) ? 2 : 0;
  }

  static void darken(uint8_t& pixel, uint8_t stroke) {
    if (stroke < pixel) pixel = stroke;
  }
};
