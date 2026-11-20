#pragma once
#include <stdint.h>
#include "cover_composite.h"

// Exact replacement for the measured-level linear search, including ties.
inline void image_build_quantizer(const int16_t* levels, uint8_t* table) {
  int level = 0;
  for (int value = 0; value <= 15 * 256; ++value) {
    while (level < 15 && value > (levels[level] + levels[level + 1]) / 2) ++level;
    table[value] = (uint8_t)level;
  }
}

inline uint8_t image_fs_quantize(const int16_t* gray_levels,
                               const int16_t* output_levels, const uint8_t* quantizer,
                               int16_t* curr, int16_t* next, int x, uint8_t gray) {
  int value = gray_levels[gray] + curr[x + 1];
  if (value < 0) value = 0;
  if (value > 3840) value = 3840;
  const int level = quantizer ? quantizer[value] : (value + 128) >> 8;
  const int error = value - (quantizer ? output_levels[level] : level * 256);
  curr[x + 2] += (int16_t)((error * 7) / 16);
  next[x] += (int16_t)((error * 3) / 16);
  next[x + 1] += (int16_t)((error * 5) / 16);
  next[x + 2] += (int16_t)(error / 16);
  return (uint8_t)level;
}

// Coordinates are composed once, before entering any per-pixel loops.
struct ImageNativeWriter {
  uint8_t* buffer = nullptr;
  int mask_paint = -2; // -2 keeps original grayscale pixels.
  int clip_width = 0, clip_height = 0;
  int pitch = 0, x0 = 0, y0 = 0, dx = 0, dy = 0, row_dx = 0, row_dy = 0;

  static void packed_row(uint8_t* dst, int x, int direction,
                         const uint8_t* src, int stride, int count) {
    if (count && ((direction > 0 && (x & 1)) || (direction < 0 && !(x & 1)))) {
      uint8_t& cell = dst[x >> 1];
      cell = (x & 1) ? (uint8_t)((cell & 0xf0) | *src)
                     : (uint8_t)((cell & 0x0f) | (*src << 4));
      src += stride; x += direction; --count;
    }
    while (count >= 2) {
      const uint8_t a = *src; src += stride;
      const uint8_t b = *src; src += stride;
      dst[x >> 1] = direction > 0 ? (uint8_t)((a << 4) | b) : (uint8_t)((b << 4) | a);
      x += direction * 2; count -= 2;
    }
    if (count) {
      uint8_t& cell = dst[x >> 1];
      cell = (x & 1) ? (uint8_t)((cell & 0xf0) | *src)
                     : (uint8_t)((cell & 0x0f) | (*src << 4));
    }
  }

  // Source rows are already quantized in their original FS scan order.
  // Transposing a small strip here makes sideways output contiguous too.
  void write(int first_y, const uint8_t* rows, int width, int count) const {
    if (clip_width > 0) {
      for(int y=0;y<count;++y)for(int x=0;x<width;++x){
        const int nx=x0+x*dx+(first_y+y)*row_dx,ny=y0+x*dy+(first_y+y)*row_dy;
        if(nx<0||ny<0||nx>=clip_width||ny>=clip_height)continue;
        uint8_t& cell=buffer[ny*pitch+nx/2];uint8_t c=rows[y*width+x];
        if (mask_paint >= -1) {
          if (c == 15) continue;
          const uint8_t previous = (nx&1) ? cell&15 : cell>>4;
          c = cover_blend(previous, mask_paint, 15 - c);
        }
        cell=(nx&1)?(uint8_t)((cell&0xf0)|c):(uint8_t)((cell&0x0f)|(c<<4));
      }
      return;
    }
    if (dy == 0) {
      for (int y = 0; y < count; ++y)
        packed_row(buffer + (y0 + (first_y + y) * row_dy) * pitch,
                   x0, dx, rows + y * width, 1, width);
    } else {
      for (int x = 0; x < width; ++x)
        packed_row(buffer + (y0 + x * dy) * pitch,
                   x0 + first_y * row_dx, row_dx, rows + x, width, count);
    }
  }
};
