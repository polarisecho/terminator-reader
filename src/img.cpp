#include "img.h"

#include <stdio.h>
#include <stdlib.h>

#include <JPEGDEC.h>
#include <PNGdec.h>
#include <Arduino.h>
#include "FastEPD.h"

namespace {
struct JpegDrawContext {
  uint8_t* buffer;
  int buf_w;
  int buf_h;
  bool dither;
};

// 8-bit gray to 4bpp mapping thresholds (0-255). Adjust for contrast.
static const uint8_t kGrayTo4bppThresholds[16] = {
  24, 52, 80, 108, 132, 152, 172, 190,
  206, 220, 232, 242, 248, 251, 253, 254
};

static uint8_t map_gray_to_4bpp(uint8_t gray) {
  for (uint8_t i = 0; i < 16; i++) {
    if (gray <= kGrayTo4bppThresholds[i]) return i;
  }
  return 15;
}

struct PngDrawContext {
  PNG* png;
  uint8_t* buffer;
  int buf_w;
  int buf_h;
  uint16_t* line;
  int x;
  int y;
};

static uint8_t rgb565_to_gray(uint16_t rgb565) {
  uint8_t r5 = (rgb565 >> 11) & 0x1F;
  uint8_t g6 = (rgb565 >> 5) & 0x3F;
  uint8_t b5 = rgb565 & 0x1F;
  uint8_t r8 = (uint8_t)((r5 * 255 + 15) / 31);
  uint8_t g8 = (uint8_t)((g6 * 255 + 31) / 63);
  uint8_t b8 = (uint8_t)((b5 * 255 + 15) / 31);
  return (uint8_t)((r8 * 30 + g8 * 59 + b8 * 11) / 100);
}

static void set_4bpp_pixel(uint8_t* buf, int buf_w, int x, int y, uint8_t val) {
  int pitch = (buf_w + 1) / 2;
  int idx = (y * pitch) + (x >> 1);
  uint8_t cur = buf[idx];
  if (x & 1) {
    cur = (cur & 0xF0) | (val & 0x0F);
  } else {
    cur = (cur & 0x0F) | ((val & 0x0F) << 4);
  }
  buf[idx] = cur;
}

static int jpeg_draw(JPEGDRAW* pDraw) {
  JpegDrawContext* ctx = static_cast<JpegDrawContext*>(pDraw->pUser);
  if (!ctx || !ctx->buffer) return 0;

  int start_x = pDraw->x;
  int start_y = pDraw->y;
  int w = pDraw->iWidth;
  int h = pDraw->iHeight;
  if (w <= 0 || h <= 0) return 1;

  const uint8_t* src = reinterpret_cast<const uint8_t*>(pDraw->pPixels);
  if (ctx->dither) {
    int src_pitch = (w + 1) / 2;
    for (int row = 0; row < h; row++) {
      int dy = start_y + row;
      if (dy < 0 || dy >= ctx->buf_h) continue;
      const uint8_t* s = src + (row * src_pitch);
      for (int col = 0; col < w; col++) {
        int dx = start_x + col;
        if (dx < 0 || dx >= ctx->buf_w) continue;
        uint8_t v = s[col >> 1];
        uint8_t pix = (col & 1) ? (v & 0x0F) : (v >> 4);
        set_4bpp_pixel(ctx->buffer, ctx->buf_w, dx, dy, pix);
      }
    }
    return 1;
  }

  for (int row = 0; row < h; row++) {
    int dy = start_y + row;
    if (dy < 0 || dy >= ctx->buf_h) continue;
    const uint8_t* s = src + (row * w);
    for (int col = 0; col < w; col++) {
      int dx = start_x + col;
      if (dx < 0 || dx >= ctx->buf_w) continue;
      uint8_t gray = s[col];
      uint8_t pix = map_gray_to_4bpp(gray);
      set_4bpp_pixel(ctx->buffer, ctx->buf_w, dx, dy, pix);
    }
  }
  return 1;
}

static int32_t jpeg_read(JPEGFILE* pFile, uint8_t* pBuf, int32_t iLen) {
  FILE* f = static_cast<FILE*>(pFile->fHandle);
  return (int32_t)fread(pBuf, 1, (size_t)iLen, f);
}

static int32_t jpeg_seek(JPEGFILE* pFile, int32_t iPosition) {
  FILE* f = static_cast<FILE*>(pFile->fHandle);
  return fseek(f, iPosition, SEEK_SET);
}

static void jpeg_close(void* pHandle) {
  FILE* f = static_cast<FILE*>(pHandle);
  if (f) fclose(f);
}

static void* png_open(const char* path, int32_t* size) {
  if (!path || !path[0]) return nullptr;
  FILE* f = fopen(path, "rb");
  if (!f) return nullptr;
  fseek(f, 0, SEEK_END);
  long s = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (s <= 0) {
    fclose(f);
    return nullptr;
  }
  if (size) *size = (int32_t)s;
  return f;
}

static int32_t png_read(PNGFILE* pFile, uint8_t* pBuf, int32_t iLen) {
  FILE* f = static_cast<FILE*>(pFile->fHandle);
  return (int32_t)fread(pBuf, 1, (size_t)iLen, f);
}

static int32_t png_seek(PNGFILE* pFile, int32_t iPosition) {
  FILE* f = static_cast<FILE*>(pFile->fHandle);
  return fseek(f, iPosition, SEEK_SET);
}

static void png_close(void* pHandle) {
  FILE* f = static_cast<FILE*>(pHandle);
  if (f) fclose(f);
}

static int png_draw(PNGDRAW* pDraw) {
  PngDrawContext* ctx = static_cast<PngDrawContext*>(pDraw->pUser);
  if (!ctx || !ctx->png || !ctx->buffer || !ctx->line) return 0;
  int y = ctx->y + pDraw->y;
  if (y < 0 || y >= ctx->buf_h) return 1;

  ctx->png->getLineAsRGB565(pDraw, ctx->line, PNG_RGB565_LITTLE_ENDIAN, 0xFFFF);
  for (int x = 0; x < pDraw->iWidth; x++) {
    int dx = ctx->x + x;
    if (dx < 0 || dx >= ctx->buf_w) continue;
    uint8_t gray = rgb565_to_gray(ctx->line[x]);
    uint8_t pix = map_gray_to_4bpp(gray);
    set_4bpp_pixel(ctx->buffer, ctx->buf_w, dx, y, pix);
  }
  return 1;
}
} // namespace

bool img_draw_jpeg_4bpp_from_sd(FASTEPD& disp, const char* path, int x, int y) {
  if (!path || !path[0]) {
    Serial.println("img: invalid path");
    return false;
  }

  FILE* f = fopen(path, "rb");
  if (!f) {
    Serial.printf("img: open failed %s\n", path);
    return false;
  }
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (size <= 0) {
    Serial.println("img: file size invalid");
    fclose(f);
    return false;
  }

  JPEGDEC* jpg = new JPEGDEC();
  if (!jpg) {
    Serial.println("img: jpeg alloc failed");
    fclose(f);
    return false;
  }
  if (!jpg->open(f, (int)size, jpeg_close, jpeg_read, jpeg_seek, jpeg_draw)) {
    Serial.printf("img: jpeg open failed err=%d\n", jpg->getLastError());
    delete jpg;
    fclose(f);
    return false;
  }

  // Dithering toggle: set false to disable and use plain 8-bit grayscale.
  const bool enable_dither = false;

  JpegDrawContext ctx;
  ctx.buffer = disp.currentBuffer();
  ctx.buf_w = disp.width();
  ctx.buf_h = disp.height();
  ctx.dither = enable_dither;
  jpg->setUserPointer(&ctx);

  if (enable_dither) {
    jpg->setPixelType(FOUR_BIT_DITHERED);
    uint8_t* dither = (uint8_t*)malloc((size_t)jpg->getWidth() * 16);
    if (!dither) {
      Serial.println("img: dither alloc failed");
      jpg->close();
      delete jpg;
      return false;
    }
    int rc = jpg->decodeDither(x, y, dither, JPEG_LUMA_ONLY);
    if (rc != JPEG_SUCCESS) {
      Serial.printf("img: decode dither error %d\n", jpg->getLastError());
    }
    free(dither);
  } else {
    jpg->setPixelType(EIGHT_BIT_GRAYSCALE);
    int rc = jpg->decode(x, y, JPEG_LUMA_ONLY);
    if (rc != JPEG_SUCCESS) {
      Serial.printf("img: decode error %d\n", jpg->getLastError());
    }
  }

  jpg->close();
  delete jpg;
  return true;
}

bool img_draw_png_4bpp_from_sd(FASTEPD& disp, const char* path, int x, int y) {
  if (!path || !path[0]) {
    Serial.println("img: invalid path");
    return false;
  }

  PNG* png = new PNG();
  if (!png) {
    Serial.println("img: png alloc failed");
    return false;
  }

  if (!png->open(path, png_open, png_close, png_read, png_seek, png_draw)) {
    Serial.printf("img: png open failed err=%d\n", png->getLastError());
    delete png;
    return false;
  }

  int w = png->getWidth();
  int h = png->getHeight();
  if (w <= 0) {
    Serial.println("img: png width invalid");
    png->close();
    delete png;
    return false;
  }
  if (h <= 0) {
    Serial.println("img: png height invalid");
    png->close();
    delete png;
    return false;
  }

  int png_buf_size = png->getBufferSize();
  if (png_buf_size <= 0) {
    int bpp = png->getBpp();
    int pixel_type = png->getPixelType();
    int channels = 1;
    if (pixel_type == PNG_PIXEL_TRUECOLOR) channels = 3;
    else if (pixel_type == PNG_PIXEL_TRUECOLOR_ALPHA) channels = 4;
    else if (pixel_type == PNG_PIXEL_GRAY_ALPHA) channels = 2;
    int bytes_per_channel = (bpp + 7) / 8;
    if (bytes_per_channel < 1) bytes_per_channel = 1;
    int line_bytes = (w * channels * bytes_per_channel) + 1;
    png_buf_size = line_bytes * 2;
  }
  
  uint8_t* png_buf = (uint8_t*)malloc((size_t)png_buf_size);
  Serial.printf("size of pngbuf: %u\n", png_buf_size);
  if (!png_buf) {
    Serial.println("img: png buffer alloc failed");
    png->close();
    delete png;
    return false;
  }
  png->setBuffer(png_buf);

  uint16_t* line = (uint16_t*)malloc((size_t)w * sizeof(uint16_t));
  if (!line) {
    Serial.println("img: png line alloc failed");
    free(png_buf);
    png->close();
    delete png;
    return false;
  }

  PngDrawContext ctx;
  ctx.png = png;
  ctx.buffer = disp.currentBuffer();
  ctx.buf_w = disp.width();
  ctx.buf_h = disp.height();
  ctx.line = line;
  ctx.x = x;
  ctx.y = y;

  int rc = png->decode(&ctx, PNG_CHECK_CRC);
  if (rc != PNG_SUCCESS) {
    Serial.printf("img: png decode error %d\n", png->getLastError());
  }

  free(line);
  free(png_buf);
  png->close();
  delete png;
  return rc == PNG_SUCCESS;
}
