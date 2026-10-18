#pragma once
#include <stdint.h>
#include <string.h>

// Exact unsigned division by an image-constant denominator. The reciprocal
// rounds down, so the high product is either the quotient or one below it:
// n * (1/d - floor((2^32-1)/d)/2^32) < 1 for every uint32_t n. One remainder
// comparison restores the exact quotient, including all rounding boundaries.
struct GrayExactDivider {
  uint32_t divisor = 1, reciprocal = UINT32_MAX;
  void prepare(uint32_t d) {
    divisor = d;
    reciprocal = UINT32_MAX / d;
  }
  // The firmware uses -Os: force this tiny operation inline so each pixel
  // uses muluh/mull directly instead of paying for a function call.
  inline __attribute__((always_inline)) uint32_t divide(uint32_t n) const {
    const uint32_t q = (uint32_t)((uint64_t(n) * reciprocal) >> 32);
    return q + (n - q * divisor >= divisor);
  }
};

// Separable streaming resize. Intermediate samples retain eight fractional
// bits; quantization and dithering belong exclusively to the output callback.
struct GrayResampler {
  // Only used within can_use_narrow(): indices and weights fit in 16 bits.
  struct Axis { uint16_t first, last, left, right; };
  int sw, sh, dw, dh, next_y = 0;
  uint32_t* rows[2];
  uint64_t* sums;
  uint32_t* sums32 = nullptr;
  Axis* xmap = nullptr;
  bool narrow = false;
  GrayExactDivider horizontal_divisor, vertical_divisor;
  uint8_t* output;
  void (*emit)(void*, int, const uint8_t*);
  void* user;

  static void bilinear_axis(int d, int src, int dst,
                            int& a, int& b, int64_t& fraction) {
    const int64_t denominator = 2LL * dst;
    int64_t p = (2LL * d + 1) * src - dst;
    if (p < 0) p = 0;
    if (p > (src - 1) * denominator) p = (src - 1) * denominator;
    a = (int)(p / denominator);
    b = a + (a + 1 < src ? 1 : 0);
    fraction = p % denominator;
  }

  // Bounds include the rounding term: 65408 * 65535 < UINT32_MAX.
  // Large/exceptional dimensions retain the original wide arithmetic path.
  bool can_use_narrow() const {
    return sw > 0 && sh > 0 && dw > 0 && dh > 0 &&
           sw <= 65535 && sh <= 65535 && dw <= 32767 && dh <= 32767;
  }

  void prepare() {
    narrow = can_use_narrow() && (dw == sw || xmap) &&
             (dh >= sh || sums32);
    if (!narrow) return;
    horizontal_divisor.prepare(dw > sw ? 2U * dw : (uint32_t)sw);
    vertical_divisor.prepare((dh > sh ? 2U * dh : (uint32_t)sh) * 256U);
    if (dw == sw) return;
    for (int x = 0; x < dw; ++x) {
      Axis& m = xmap[x];
      if (dw > sw) {
        int a, b; int64_t f;
        bilinear_axis(x, sw, dw, a, b, f);
        m = {(uint16_t)a, (uint16_t)b, (uint16_t)(2 * dw - f), (uint16_t)f};
      } else {
        const uint32_t begin = (uint32_t)x * sw, end = begin + sw;
        m.first = begin / dw;
        m.last = (end - 1) / dw;
        m.left = (m.first + 1) * dw - begin;
        m.right = end - m.last * dw;
      }
    }
  }

  void push(int y, const uint8_t* input) {
    if (dw == sw && dh == sh) {
      emit(user, next_y++, input);
      return;
    }
    if (!narrow) { push_wide(y, input); return; }
    uint32_t* row = rows[y & 1];
    if (dw == sw) {
      for (int x = 0; x < dw; ++x) row[x] = (uint32_t)input[x] << 8;
    } else if (dw > sw) {
      const uint32_t den = 2U * dw;
      for (int x = 0; x < dw; ++x) {
        const Axis& m = xmap[x];
        row[x] = horizontal_divisor.divide(
            (input[m.first] * m.left + input[m.last] * m.right) * 256U + den / 2);
      }
    } else {
      for (int x = 0; x < dw; ++x) {
        const Axis& m = xmap[x];
        uint32_t sum = input[m.first] * m.left + input[m.last] * m.right;
        for (uint32_t s = m.first + 1; s < m.last; ++s) sum += input[s] * (uint32_t)dw;
        row[x] = horizontal_divisor.divide(sum * 256U + (uint32_t)sw / 2);
      }
    }
    if (dh == sh) {
      for (int x = 0; x < dw; ++x) output[x] = (uint8_t)((row[x] + 128U) >> 8);
      emit(user, next_y++, output);
    } else if (dh > sh) {
      while (next_y < dh) {
        int a, b; int64_t fraction;
        bilinear_axis(next_y, sh, dh, a, b, fraction);
        if (b > y) break;
        const uint32_t den = 2U * dh, f = (uint32_t)fraction;
        const uint32_t* ra = rows[a & 1];
        const uint32_t* rb = rows[b & 1];
        for (int x = 0; x < dw; ++x) {
          const uint32_t v = ra[x] * (den - f) + rb[x] * f;
          output[x] = (uint8_t)vertical_divisor.divide(v + den * 128U);
        }
        emit(user, next_y++, output);
      }
    } else {
      uint32_t begin = (uint32_t)y * dh, end = begin + dh;
      while (begin < end && next_y < dh) {
        const uint32_t boundary = (uint32_t)(next_y + 1) * sh;
        const uint32_t stop = end < boundary ? end : boundary;
        for (int x = 0; x < dw; ++x) sums32[x] += row[x] * (stop - begin);
        begin = stop;
        if (stop == boundary) {
          const uint32_t half = (uint32_t)sh * 128U;
          for (int x = 0; x < dw; ++x) {
            output[x] = (uint8_t)vertical_divisor.divide(sums32[x] + half);
            sums32[x] = 0;
          }
          emit(user, next_y++, output);
        }
      }
    }
  }

  void push_wide(int y, const uint8_t* input) {
    if (dw == sw && dh == sh) {
      emit(user, next_y++, input);
      return;
    }
    uint32_t* row = rows[y & 1];
    for (int x = 0; x < dw; ++x) {
      if (dw >= sw) {
        int a, b; int64_t f;
        bilinear_axis(x, sw, dw, a, b, f);
        const int64_t den = 2LL * dw;
        row[x] = (uint32_t)(((input[a] * (den - f) + input[b] * f) * 256 + den / 2) / den);
      } else {
        const int64_t begin = (int64_t)x * sw;
        const int64_t end = begin + sw;
        uint64_t sum = 0;
        for (int s = (int)(begin / dw); (int64_t)s * dw < end; ++s) {
          const int64_t lo = begin > (int64_t)s * dw ? begin : (int64_t)s * dw;
          const int64_t hi = end < (int64_t)(s + 1) * dw ? end : (int64_t)(s + 1) * dw;
          sum += (uint64_t)input[s] * (hi - lo);
        }
        row[x] = (uint32_t)((sum * 256 + sw / 2) / sw);
      }
    }
    if (dh >= sh) {
      while (next_y < dh) {
        int a, b; int64_t f;
        bilinear_axis(next_y, sh, dh, a, b, f);
        if (b > y) break;
        const int64_t den = 2LL * dh;
        for (int x = 0; x < dw; ++x) {
          const uint64_t v = rows[a & 1][x] * (den - f) + rows[b & 1][x] * f;
          output[x] = (uint8_t)((v + den * 128) / (den * 256));
        }
        emit(user, next_y++, output);
      }
    } else {
      int64_t begin = (int64_t)y * dh;
      const int64_t end = begin + dh;
      while (begin < end && next_y < dh) {
        const int64_t boundary = (int64_t)(next_y + 1) * sh;
        const int64_t stop = end < boundary ? end : boundary;
        for (int x = 0; x < dw; ++x) sums[x] += (uint64_t)row[x] * (stop - begin);
        begin = stop;
        if (stop == boundary) {
          for (int x = 0; x < dw; ++x) {
            output[x] = (uint8_t)((sums[x] + (uint64_t)sh * 128) / ((uint64_t)sh * 256));
            sums[x] = 0;
          }
          emit(user, next_y++, output);
        }
      }
    }
  }
};
