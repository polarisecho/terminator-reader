#include <cassert>
#include <cstdio>
#include <vector>
#include <algorithm>
#include "image_pixels.h"
#include "png_gray.h"

static uint8_t old_fs(const int16_t* gray, const int16_t* levels,
                      int16_t* curr, int16_t* next, int x, uint8_t p) {
  int v = std::max(0, std::min(3840, int(gray[p]) + curr[x + 1]));
  int q = 0;
  if (levels) { while (q < 15 && v > (levels[q] + levels[q + 1]) / 2) ++q; }
  else q = std::max(0, std::min(15, (v + 128) >> 8));
  int e = v - (levels ? levels[q] : q * 256);
  curr[x + 2] += (int16_t)((e * 7) / 16);
  next[x] += (int16_t)((e * 3) / 16);
  next[x + 1] += (int16_t)((e * 5) / 16);
  next[x + 2] += (int16_t)(e / 16);
  return uint8_t(q);
}
static void dither() {
  int16_t levels[] = {0,64,192,320,352,512,672,736,2048,2176,2304,2720,3040,3584,3776,3840};
  uint8_t table[3841]; image_build_quantizer(levels, table);
  for (int v = 0; v <= 3840; ++v) {
    int q = 0; while (q < 15 && v > (levels[q] + levels[q + 1]) / 2) ++q;
    assert(table[v] == q);
  }
  for (int calibrated = 0; calibrated < 2; ++calibrated) for (int nonlinear = 0; nonlinear < 2; ++nonlinear) {
    int16_t gray[256];
    for (int i = 0; i < 256; ++i) gray[i] = nonlinear ? (i * i * 3840 / 65025) : (i * 3840 + 127) / 255;
    std::vector<int16_t> ca(2762), na(2762), cb(2762), nb(2762);
    for (int y = 0; y < 64; ++y) {
      for (int x = 0; x < 2760; ++x) {
        uint8_t pixel = uint8_t(x * 73 + y * 19);
        assert(old_fs(gray, calibrated ? levels : nullptr, ca.data(), na.data(), x, pixel) ==
          image_fs_quantize(gray, calibrated ? levels : nullptr, calibrated ? table : nullptr,
                            cb.data(), nb.data(), x, pixel));
      }
      assert(ca == cb && na == nb);
      ca.swap(na); cb.swap(nb); std::fill(na.begin(), na.end(), 0); std::fill(nb.begin(), nb.end(), 0);
    }
  }
}
static void transform(int panel, int image, int w, int h, int sx, int sy,
                       int& nx, int& ny) {
  const int sw = 101, sh = 99, ox = 3, oy = 5;
  int r = (image - panel + 360) % 360, x = sx, y = sy;
  if (r == 90) { x = sy; y = w - 1 - sx; }
  if (r == 180) { x = w - 1 - sx; y = h - 1 - sy; }
  if (r == 270) { x = h - 1 - sy; y = sx; }
  x += ox; y += oy;
  nx = x; ny = y;
  if (panel == 90) { nx = y; ny = sw - 1 - x; }
  if (panel == 180) { nx = sw - 1 - x; ny = sh - 1 - y; }
  if (panel == 270) { nx = sh - 1 - y; ny = x; }
}
static void writers() {
  for (int p = 0; p < 360; p += 90) for (int r = 0; r < 360; r += 90)
    for (int w = 1; w <= 35; ++w) for (int h = 1; h <= 35; ++h) {
      const int nw = p == 90 || p == 270 ? 99 : 101, nh = nw == 99 ? 101 : 99;
      const int pitch = (nw + 1) / 2;
      std::vector<uint8_t> expected(pitch * nh, 0xa5), actual = expected, pixels(w * h);
      for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        uint8_t v = pixels[y * w + x] = (x * 3 + y * 7) & 15;
        int nx, ny; transform(p, r, w, h, x, y, nx, ny);
        uint8_t& d = expected[ny * pitch + (nx >> 1)];
        d = nx & 1 ? uint8_t((d & 0xf0) | v) : uint8_t((d & 0x0f) | (v << 4));
      }
      ImageNativeWriter writer; writer.buffer = actual.data(); writer.pitch = pitch;
      transform(p, r, w, h, 0, 0, writer.x0, writer.y0);
      int x, y; transform(p, r, w, h, 1, 0, x, y);
      writer.dx = x - writer.x0; writer.dy = y - writer.y0;
      transform(p, r, w, h, 0, 1, x, y);
      writer.row_dx = x - writer.x0; writer.row_dy = y - writer.y0;
      for (int first = 0; first < h; first += 16)
        writer.write(first, pixels.data() + first * w, w, std::min(16, h - first));
      assert(actual == expected);
      std::fill(actual.begin(), actual.end(), 0xa5);
      for (int first = 0; first < h; ++first) writer.write(first, pixels.data() + first * w, w, 1);
      assert(actual == expected);
    }
}
static void clipped_writers(){
 for(int dx: {-1,1})for(int dy: {-1,1}){
  std::vector<uint8_t> actual(12,0xa5),expected=actual,source(49);for(int i=0;i<49;++i)source[i]=i%16;
  ImageNativeWriter w;w.buffer=actual.data();w.pitch=3;w.clip_width=5;w.clip_height=4;w.x0=dx>0?-2:6;w.y0=dy>0?-2:5;w.dx=dx;w.row_dy=dy;
  for(int y=0;y<7;++y)for(int x=0;x<7;++x){int nx=w.x0+x*dx,ny=w.y0+y*dy;if(nx<0||ny<0||nx>=5||ny>=4)continue;auto& b=expected[ny*3+nx/2];b=nx%2?(b&240)|source[y*7+x]:(b&15)|(source[y*7+x]<<4);}
  w.write(0,source.data(),7,7);assert(actual==expected);
 }
}
static uint8_t old_gray(uint16_t p) {
  return uint8_t((((p >> 11) & 31) * 77 + 15) / 31 +
    (((p >> 5) & 63) * 150 + 31) / 63 + ((p & 31) * 28 + 15) / 31);
}
static void png_rows() {
  PNG png;
  for (int type : {PNG_PIXEL_GRAYSCALE, PNG_PIXEL_TRUECOLOR, PNG_PIXEL_INDEXED,
                   PNG_PIXEL_GRAY_ALPHA, PNG_PIXEL_TRUECOLOR_ALPHA})
    for (int bpp : {1, 2, 4, 8}) for (int alpha = 0; alpha < 2; ++alpha) {
      if ((type == PNG_PIXEL_GRAYSCALE && bpp != 1 && bpp != 8) ||
          ((type == PNG_PIXEL_TRUECOLOR || type == PNG_PIXEL_GRAY_ALPHA || type == PNG_PIXEL_TRUECOLOR_ALPHA) && bpp != 8)) continue;
      for (int width = 1; width <= 257; ++width) {
        PngGrayConverter fast; fast.init();
        std::vector<uint8_t> pixels(width * 4 + 4), palette(1024), actual(width);
        std::vector<uint16_t> packed(width + 4), fast_palette(256);
        for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = uint8_t(i * 73 + width * 19);
        for (int i = 0; i < 1024; ++i) palette[i] = uint8_t(i * 113);
        for (int i = 0; i < 256; ++i) fast_palette[i] = uint16_t(((palette[i*3] >> 3) << 11) | ((palette[i*3+1] >> 2) << 5) | (palette[i*3+2] >> 3));
        PNGDRAW draw{}; draw.iWidth = width; draw.iPixelType = type; draw.iBpp = bpp;
        draw.iHasAlpha = alpha; draw.pPixels = pixels.data(); draw.pPalette = palette.data();
        draw.pFastPalette = fast_palette.data();
        png.getLineAsRGB565(&draw, packed.data(), PNG_RGB565_LITTLE_ENDIAN, 0xffffffff);
        const bool converted = fast.convert(draw, actual.data());
        if (converted) for (int x = 0; x < width; ++x) assert(actual[x] == old_gray(packed[x]));
        else assert(alpha || type == PNG_PIXEL_GRAY_ALPHA || type == PNG_PIXEL_TRUECOLOR_ALPHA);
      }
    }
}
int main() {
  dither(); writers(); clipped_writers(); png_rows();
  puts("pixels: exact FS, 19600 rotation/edge/tile cases and PNGdec format/alpha equivalence passed");
}
