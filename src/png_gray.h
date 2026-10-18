#pragma once
#include <PNGdec.h>

// Preserve exactly the old RGB565 -> luminance rounding, without materializing
// RGB565 rows. Alpha and uncommon formats keep PNGdec's original conversion.
struct PngGrayConverter {
  uint8_t r[32], g[64], b[32], gray[256], palette[256];
  bool palette_ready = false;
  void init() {
    for (int i = 0; i < 32; ++i) {
      r[i] = (uint8_t)((i * 77 + 15) / 31);
      b[i] = (uint8_t)((i * 28 + 15) / 31);
    }
    for (int i = 0; i < 64; ++i) g[i] = (uint8_t)((i * 150 + 31) / 63);
    for (int i = 0; i < 256; ++i) gray[i] = rgb(i, i, i);
    palette_ready = false;
  }
  uint8_t rgb(uint8_t red, uint8_t green, uint8_t blue) const {
    return (uint8_t)(r[red >> 3] + g[green >> 2] + b[blue >> 3]);
  }
  uint8_t rgb565(uint16_t pixel) const {
    return (uint8_t)(r[pixel >> 11] + g[(pixel >> 5) & 63] + b[pixel & 31]);
  }
  bool convert(const PNGDRAW& draw, uint8_t* out) {
    const uint8_t* src = draw.pPixels;
    if (draw.iPixelType == PNG_PIXEL_GRAYSCALE && draw.iBpp == 8) {
      for (int x = 0; x < draw.iWidth; ++x) out[x] = gray[src[x]];
    } else if (draw.iPixelType == PNG_PIXEL_GRAYSCALE && draw.iBpp == 1) {
      for (int x = 0; x < draw.iWidth; ++x) out[x] = (src[x >> 3] & (128 >> (x & 7))) ? 255 : 0;
    } else if (draw.iPixelType == PNG_PIXEL_TRUECOLOR && draw.iBpp == 8) {
      for (int x = 0; x < draw.iWidth; ++x, src += 3) out[x] = rgb(src[0], src[1], src[2]);
    } else if (draw.iPixelType == PNG_PIXEL_INDEXED && !draw.iHasAlpha &&
               (draw.iBpp == 1 || draw.iBpp == 2 || draw.iBpp == 4 || draw.iBpp == 8)) {
      if (!palette_ready) {
        for (int i = 0; i < (1 << draw.iBpp); ++i)
          palette[i] = draw.pFastPalette ? rgb565(draw.pFastPalette[i])
              : rgb(draw.pPalette[i * 3], draw.pPalette[i * 3 + 1], draw.pPalette[i * 3 + 2]);
        palette_ready = true;
      }
      const unsigned mask = (1U << draw.iBpp) - 1;
      for (int x = 0; x < draw.iWidth; ++x) {
        const unsigned bit = (unsigned)x * draw.iBpp;
        out[x] = palette[(src[bit >> 3] >> (8 - draw.iBpp - (bit & 7))) & mask];
      }
    } else return false;
    return true;
  }
};
