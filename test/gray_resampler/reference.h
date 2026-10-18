#pragma once
#include <stdint.h>
#include <string.h>

// Separable streaming resize. Intermediate samples retain eight fractional
// bits; quantization and dithering belong exclusively to the output callback.
struct GrayResamplerReference {
  int sw, sh, dw, dh, next_y = 0;
  uint32_t* rows[2];
  uint64_t* sums;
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

  void push(int y, const uint8_t* input) {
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
