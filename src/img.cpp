#include "img.h"

#include <stdio.h>
#include <stdlib.h>

#include <JPEGDEC.h>
#include <PNGdec.h>
#include <Arduino.h>
#include "FastEPD.h"


// ── 图片渲染旋转接口（见 img.h�?──
static int g_img_rotation = 0;

void img_set_rotation(int rot) {
    rot = ((rot % 360) + 360) % 360;
    g_img_rotation = rot;
}
int img_get_rotation() { return g_img_rotation; }

namespace {
struct JpegDrawContext {
  uint8_t* buffer;
  int scr_w;        // 逻辑屏宽 = disp.width()
  int scr_h;        // 逻辑屏高 = disp.height()
  int rotation;     // 面板旋转�?/90/180/270�?
  int img_rot;      // 图片额外旋转�?/90/180/270�?
  int iw, ih;       // 图片原始尺寸
  int srx, sry;     // 旋转后坐标的采样步长�?=1，用于下采样缩放�?
  int dst_x, dst_y; // 目标居中偏移（逻辑坐标�?
  // 快速通道：rot=0 且无缩放时跳�?switch/mod/div
  bool fast_1x;     // img_rot==0 && srx==1 && sry==1
  int  native_pitch;// native 缓冲�?pitch（预计算�?
};

// 8-bit gray to 4bpp mapping thresholds (0-255). Adjust for contrast.
static const uint8_t kGrayTo4bppThresholds[16] = {
  24, 52, 80, 108, 132, 152, 172, 190,
  206, 220, 232, 242, 248, 251, 253, 254
};

// ── 灰度映射模式�?──
// 定义 IMG_GRAY_LINEAR  �?线性均匀映射（gray >> 4�?-255 均分 16 级）
// 不定义（默认�?       �?阈值映射（kGrayTo4bppThresholds，视觉对比更好）
#ifdef IMG_GRAY_LINEAR
#define GRAY_TO_4BPP(g) ((uint8_t)((g) >> 4))
#else
#define GRAY_TO_4BPP(g) (kGrayLUT[(g)])
#endif

// 256-entry LUT：避免每像素 16 次比�?
static uint8_t kGrayLUT[256];
static bool     kGrayLUT_done = false;
static void init_gray_lut() {
    if (kGrayLUT_done) return;
    for (int i = 0; i < 256; i++) {
        uint8_t g = (uint8_t)i;
        uint8_t v = 15;
        for (uint8_t t = 0; t < 16; t++) {
            if (g <= kGrayTo4bppThresholds[t]) { v = t; break; }
        }
        kGrayLUT[i] = v;
    }
    kGrayLUT_done = true;
}

static uint8_t map_gray_to_4bpp(uint8_t gray) {
    return GRAY_TO_4BPP(gray);
}

struct PngDrawContext {
  PNG* png;          // 用于 getLineAsRGB565
  uint8_t* buffer;
  int scr_w;        // 逻辑屏宽
  int scr_h;        // 逻辑屏高
  int rotation;     // 面板旋转
  int img_rot;      // 图片等效旋转（逻辑屏坐标系�?
  int iw, ih;       // 图片原始尺寸
  int srx, sry;     // 采样步长
  int dst_x, dst_y; // 居中偏移
  uint16_t* line;   // RGB565 行缓�?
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

// 旋转感知写入：把逻辑屏幕坐标 (lx,ly) 写入 native 缓冲区�?
// 会根据面�?rotation 做坐标变换，保证逻辑坐标"正立"地落到缓冲区�?
// （与 FastEPD 内部 bbepSetPixelFast16Clr 的旋转分支一致，参�?utf8font�?
static void put_pixel_native(uint8_t* buf, int scr_w, int scr_h, int rotation,
                             int lx, int ly, uint8_t val) {
  if (lx < 0 || lx >= scr_w || ly < 0 || ly >= scr_h) return;
  int native_w, nx, ny;
  switch (rotation) {
    case 90:  native_w = scr_h; nx = ly;              ny = scr_w - 1 - lx; break;
    case 180: native_w = scr_w; nx = scr_w - 1 - lx;  ny = scr_h - 1 - ly; break;
    case 270: native_w = scr_h; nx = scr_h - 1 - ly;  ny = lx;             break;
    default:  native_w = scr_w; nx = lx;              ny = ly;             break;
  }
  int pitch = (native_w + 1) / 2;
  int idx = ny * pitch + (nx >> 1);
  uint8_t cur = buf[idx];
  if (nx & 1) cur = (cur & 0xF0) | (val & 0x0F);
  else        cur = (cur & 0x0F) | ((val & 0x0F) << 4);
  buf[idx] = cur;
}

static int jpeg_draw(JPEGDRAW* pDraw) {
  JpegDrawContext* ctx = static_cast<JpegDrawContext*>(pDraw->pUser);
  if (!ctx || !ctx->buffer) return 0;
  int start_x = pDraw->x, start_y = pDraw->y;
  int w = pDraw->iWidth, h = pDraw->iHeight;
  if (w <= 0 || h <= 0) return 1;
  const uint8_t* src = reinterpret_cast<const uint8_t*>(pDraw->pPixels);

  // ── 快速通道：无旋转、无缩放 ──
  if (ctx->fast_1x) {
    uint8_t* buf  = ctx->buffer;
    int scr_w     = ctx->scr_w;
    int scr_h     = ctx->scr_h;
    int pitch     = ctx->native_pitch;
    int dx        = ctx->dst_x;
    int dy        = ctx->dst_y;
    int rot       = ctx->rotation;

    for (int row = 0; row < h; row++) {
      int sy = start_y + row;
      if (sy < 0 || sy >= ctx->ih) continue;
      int ly = dy + sy;
      const uint8_t* s = src + row * w;

      // rotation=90 的紧密内循环（最常用�?
      if (rot == 90) {
        int nx = ly;
        int nib_sh = (nx & 1) ? 0 : 4;  // 偶数→高半字�? 奇数→低半字�?
        int nx2 = nx >> 1;
        for (int col = 0; col < w; col++) {
          int sx = start_x + col;
          if (sx < 0 || sx >= ctx->iw) continue;
          int ny = scr_w - 1 - (dx + sx);
          int idx = ny * pitch + nx2;
          uint8_t pix = GRAY_TO_4BPP(s[col]);
          uint8_t cur = buf[idx];
          if (nib_sh) cur = (cur & 0x0F) | (pix << 4);
          else        cur = (cur & 0xF0) | pix;
          buf[idx] = cur;
        }
      } else if (rot == 0) {
        for (int col = 0; col < w; col++) {
          int sx = start_x + col;
          if (sx < 0 || sx >= ctx->iw) continue;
          int lx = dx + sx;
          int nx = lx, ny = ly;
          int idx = ny * pitch + (nx >> 1);
          uint8_t pix = GRAY_TO_4BPP(s[col]);
          uint8_t cur = buf[idx];
          if (nx & 1) cur = (cur & 0xF0) | pix;
          else        cur = (cur & 0x0F) | (pix << 4);
          buf[idx] = cur;
        }
      } else if (rot == 180) {
        for (int col = 0; col < w; col++) {
          int sx = start_x + col;
          if (sx < 0 || sx >= ctx->iw) continue;
          int nx = scr_w - 1 - (dx + sx);
          int ny = scr_h - 1 - ly;
          int idx = ny * pitch + (nx >> 1);
          uint8_t pix = GRAY_TO_4BPP(s[col]);
          uint8_t cur = buf[idx];
          if (nx & 1) cur = (cur & 0xF0) | pix;
          else        cur = (cur & 0x0F) | (pix << 4);
          buf[idx] = cur;
        }
      } else { // 270
        for (int col = 0; col < w; col++) {
          int sx = start_x + col;
          if (sx < 0 || sx >= ctx->iw) continue;
          int nx = scr_h - 1 - ly;
          int ny = dx + sx;
          int idx = ny * pitch + (nx >> 1);
          uint8_t pix = GRAY_TO_4BPP(s[col]);
          uint8_t cur = buf[idx];
          if (nx & 1) cur = (cur & 0xF0) | pix;
          else        cur = (cur & 0x0F) | (pix << 4);
          buf[idx] = cur;
        }
      }
    }
    return 1;
  }

  // ── 通用路径：旋�?/ 缩放 ──
  for (int row = 0; row < h; row++) {
    int sy = start_y + row;
    if (sy < 0 || sy >= ctx->ih) continue;
    const uint8_t* s = src + row * w;
    for (int col = 0; col < w; col++) {
      int sx = start_x + col;
      if (sx < 0 || sx >= ctx->iw) continue;
      int rx, ry;
      switch (ctx->img_rot) {
        case 90:  rx = sy;                ry = ctx->iw - 1 - sx; break;
        case 180: rx = ctx->iw - 1 - sx;  ry = ctx->ih - 1 - sy; break;
        case 270: rx = ctx->ih - 1 - sy;  ry = sx;               break;
        default:  rx = sx;                ry = sy;               break;
      }
      if (ctx->srx > 1 && (rx % ctx->srx)) continue;
      if (ctx->sry > 1 && (ry % ctx->sry)) continue;
      int lx = ctx->dst_x + rx / ctx->srx;
      int ly = ctx->dst_y + ry / ctx->sry;
      put_pixel_native(ctx->buffer, ctx->scr_w, ctx->scr_h,
                       ctx->rotation, lx, ly, GRAY_TO_4BPP(s[col]));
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
  int sy = pDraw->y;
  if (sy < 0 || sy >= ctx->ih) return 1;
  int w = pDraw->iWidth;
  if (w <= 0) return 1;

  // 取当前行�?RGB565
  ctx->png->getLineAsRGB565(pDraw, ctx->line, PNG_RGB565_LITTLE_ENDIAN, 0xFFFF);

  for (int sx = 0; sx < w; sx++) {
    // 图片旋转�?sx,sy) -> (rx,ry)
    int rx, ry;
    switch (ctx->img_rot) {
      case 90:  rx = sy;                ry = ctx->iw - 1 - sx; break;
      case 180: rx = ctx->iw - 1 - sx;  ry = ctx->ih - 1 - sy; break;
      case 270: rx = ctx->ih - 1 - sy;  ry = sx;               break;
      default:  rx = sx;                ry = sy;               break;
    }
    // 下采样缩�?
    if (ctx->srx > 1 && (rx % ctx->srx)) continue;
    if (ctx->sry > 1 && (ry % ctx->sry)) continue;
    int lx = ctx->dst_x + rx / ctx->srx;
    int ly = ctx->dst_y + ry / ctx->sry;

    uint8_t gray = rgb565_to_gray(ctx->line[sx]);
    uint8_t pix = GRAY_TO_4BPP(gray);
    put_pixel_native(ctx->buffer, ctx->scr_w, ctx->scr_h,
                     ctx->rotation, lx, ly, pix);
  }
  return 1;
}
} // namespace

bool img_draw_jpeg_4bpp_from_sd(FASTEPD& disp, const char* path) {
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

  int iw = jpg->getWidth();
  int ih = jpg->getHeight();
  if (iw <= 0 || ih <= 0) {
    Serial.println("img: jpeg size invalid");
    jpg->close();
    delete jpg;
    return false;
  }

  int scr_w   = disp.width();
  int scr_h   = disp.height();
  int rotation = disp.getRotation();
  // img_rot 语义 = 物理屏（native）坐标系旋转。换算为逻辑屏等效旋转�?
  int img_rot = (g_img_rotation - rotation + 360) % 360;

  // 旋转后尺�?
  int rw, rh;
  if (img_rot == 90 || img_rot == 270) { rw = ih; rh = iw; }
  else                                  { rw = iw; rh = ih; }

  // 缩放：小图原尺寸不放大；大图等比缩放到屏�?
  int dst_w, dst_h;
  if (rw <= scr_w && rh <= scr_h) {
    dst_w = rw;
    dst_h = rh;
  } else {
    // scale = min(scr_w/rw, scr_h/rh)，用整数交叉比较避免浮点
    if ((int64_t)scr_w * rh <= (int64_t)scr_h * rw) {
      dst_w = scr_w;
      dst_h = (int)((int64_t)rh * scr_w / rw);
    } else {
      dst_h = scr_h;
      dst_w = (int)((int64_t)rw * scr_h / rh);
    }
    if (dst_w < 1) dst_w = 1;
    if (dst_h < 1) dst_h = 1;
  }
  int dst_x = (scr_w - dst_w) / 2;
  int dst_y = (scr_h - dst_h) / 2;

  // 旋转后坐标的采样步长（下采样），使采样点�?�?dst 尺寸
  int srx = rw / dst_w; if (srx < 1) srx = 1;
  int sry = rh / dst_h; if (sry < 1) sry = 1;


  init_gray_lut();  // 确保 LUT 已初始化

  JpegDrawContext ctx;
  ctx.buffer  = disp.currentBuffer();
  ctx.scr_w   = scr_w;
  ctx.scr_h   = scr_h;
  ctx.rotation = rotation;
  ctx.img_rot = img_rot;
  ctx.iw = iw; ctx.ih = ih;
  ctx.srx = srx; ctx.sry = sry;
  ctx.dst_x = dst_x; ctx.dst_y = dst_y;
  // 快速通道：仅在真�?1:1 无缩放时启用（旋转后尺寸≤屏幕，目标=旋转后）
  ctx.fast_1x = (img_rot == 0 && srx == 1 && sry == 1
                  && rw <= scr_w && rh <= scr_h
                  && dst_w == rw && dst_h == rh);
  int native_w = (rotation == 90 || rotation == 270) ? scr_h : scr_w;
  ctx.native_pitch = (native_w + 1) / 2;
  jpg->setUserPointer(&ctx);

  jpg->setPixelType(EIGHT_BIT_GRAYSCALE);  // 输出 8bpp 灰度
  int rc = jpg->decode(0, 0, 0);           // 源坐标解码，变换在回调内完成
  if (rc == 0) {
    Serial.printf("img: decode fail rc=%d err=%d w=%d h=%d bpp=%d\n",
                  rc, jpg->getLastError(), iw, ih, jpg->getBpp());
    jpg->close();
    delete jpg;
    return false;
  }

  jpg->close();
  delete jpg;
  return true;
}

bool img_draw_png_4bpp_from_sd(FASTEPD& disp, const char* path) {
  if (!path || !path[0]) {
    Serial.println("img: invalid path");
    return false;
  }

  init_gray_lut();

  // PNGIMAGE 结构体很大（�?24KB ucPixels + 33KB ucZLIB），�?PSRAM 分配
  PNG* png = new (ps_malloc(sizeof(PNG))) PNG();
  if (!png) {
    Serial.println("img: png alloc failed");
    return false;
  }

  int open_rc = png->open(path, png_open, png_close, png_read, png_seek, png_draw);
  if (open_rc != PNG_SUCCESS) {
    Serial.printf("img: png open failed rc=%d err=%d\n", open_rc, png->getLastError());
    png->~PNG();
    free(png);
    return false;
  }

  int iw = png->getWidth();
  int ih = png->getHeight();
  if (iw <= 0 || ih <= 0) {
    Serial.printf("img: png size invalid %dx%d err=%d\n", iw, ih, png->getLastError());
    png->close();
    png->~PNG();
    free(png);
    return false;
  }
  // PNG_TOO_BIG 检查（iPitch >= PNG_MAX_BUFFERED_PIXELS�?
  if (png->getLastError() == PNG_TOO_BIG) {
    Serial.printf("img: png TOO_BIG %dx%d bpp=%d (increase PNG_MAX_BUFFERED_PIXELS)\n",
                  iw, ih, png->getBpp());
    png->close();
    png->~PNG();
    free(png);
    return false;
  }

  int scr_w   = disp.width();
  int scr_h   = disp.height();
  int rotation = disp.getRotation();
  int img_rot = (g_img_rotation - rotation + 360) % 360;

  // 旋转后尺�?
  int rw, rh;
  if (img_rot == 90 || img_rot == 270) { rw = ih; rh = iw; }
  else                                  { rw = iw; rh = ih; }

  // 缩放：小图原尺寸不放大；大图等比缩放到屏�?
  int dst_w, dst_h;
  if (rw <= scr_w && rh <= scr_h) {
    dst_w = rw; dst_h = rh;
  } else {
    if ((int64_t)scr_w * rh <= (int64_t)scr_h * rw) {
      dst_w = scr_w;
      dst_h = (int)((int64_t)rh * scr_w / rw);
    } else {
      dst_h = scr_h;
      dst_w = (int)((int64_t)rw * scr_h / rh);
    }
    if (dst_w < 1) dst_w = 1;
    if (dst_h < 1) dst_h = 1;
  }
  int dst_x = (scr_w - dst_w) / 2;
  int dst_y = (scr_h - dst_h) / 2;
  int srx = rw / dst_w; if (srx < 1) srx = 1;
  int sry = rh / dst_h; if (sry < 1) sry = 1;

  // PNG 需要一个整图缓冲区（pImage）或 draw 回调。我们用回调模式�?
  // 但库仍要�?pImage �?NULL �?pfnDraw �?NULL——我们设�?pfnDraw�?
  // 所�?pImage 可以�?NULL。但某些代码路径会检�?pImage，给�?dummy�?
  // 实际�?setBuffer(NULL) 即可，回调模式不需要整图缓冲�?
  png->setBuffer(nullptr);

  // RGB565 行缓�?
  uint16_t* line = (uint16_t*)ps_malloc((size_t)iw * sizeof(uint16_t));
  if (!line) {
    Serial.println("img: png line alloc failed");
    png->close();
    png->~PNG();
    free(png);
    return false;
  }

  PngDrawContext ctx;
  ctx.png = png;
  ctx.buffer = disp.currentBuffer();
  ctx.scr_w = scr_w;
  ctx.scr_h = scr_h;
  ctx.rotation = rotation;
  ctx.img_rot = img_rot;
  ctx.iw = iw; ctx.ih = ih;
  ctx.srx = srx; ctx.sry = sry;
  ctx.dst_x = dst_x; ctx.dst_y = dst_y;
  ctx.line = line;

  Serial.printf("img: png %dx%d rot=%d -> rw%d rh%d dst %dx%d @(%d,%d) step %d/%d\n",
                iw, ih, img_rot, rw, rh, dst_w, dst_h, dst_x, dst_y, srx, sry);

  int rc = png->decode(&ctx, 0);  // 不检�?CRC 以加�?
  if (rc != PNG_SUCCESS) {
    Serial.printf("img: png decode error %d err=%d\n", rc, png->getLastError());
  }

  free(line);
  png->close();
  png->~PNG();
  free(png);
  return rc == PNG_SUCCESS;
}

// ══════════════════════════════════════════════════�?
//  JPG 缓存显示（temp 目录，防重名双层路径�?
// ══════════════════════════════════════════════════�?

#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#include <SD_MMC.h>
#include "esp_heap_caps.h"

// 缓存文件头（12 字节�?
#pragma pack(push, 1)
struct TmpHdr {
    uint16_t w;          // native �?
    uint16_t h;          // native �?
    uint16_t bpp;        // 固定 4
    uint16_t img_rot;    // 图片旋转角度�?/90/180/270�?
    uint16_t panel_rot;  // 面板旋转角度
    uint16_t reserved;   // 预留
};
#pragma pack(pop)

// /sdcard/a/b/c.jpg �?/sdcard/temp/a/b/c.jpg.tmp
static bool make_cache_path(const char* src, char* out, size_t out_sz) {
    const char* pre = "/sdcard/";
    size_t plen = strlen(pre);
    if (strncmp(src, pre, plen) != 0) return false;
    int n = snprintf(out, out_sz, "/sdcard/temp/%s.tmp", src + plen);
    return n > 0 && (size_t)n < out_sz;
}

// 递归创建目录 (跳过 /sdcard 前缀)，用 POSIX mkdir 更可�?
static bool mkdir_p(const char* path) {
    char tmp[512];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    for (char* p = tmp + 8; *p; p++) {  // 跳过 "/sdcard/"
        if (*p == '/') {
            *p = 0;
            struct stat st;
            if (stat(tmp, &st) != 0) mkdir(tmp, 0755);
            *p = '/';
        }
    }
    struct stat st;
    if (stat(tmp, &st) != 0 && mkdir(tmp, 0755) != 0) {
        Serial.printf("img: cache mkdir FAIL %s (errno=%d)\n", tmp, errno);
        return false;
    }
    return true;
}

// ── 通用缓存显示实现（JPG/PNG 共用�?──
// render_fn 返回 true=渲染成功
static bool show_cached_impl(FASTEPD& disp, const char* img_path,
                             bool (*render_fn)(FASTEPD&, const char*)) {
    if (!img_path || !img_path[0]) return false;

    char cpath[512];
    if (!make_cache_path(img_path, cpath, sizeof(cpath))) return false;

    uint8_t* scr   = disp.currentBuffer();
    int      scr_w = disp.width();
    int      scr_h = disp.height();
    int      rotation = disp.getRotation();

    int native_w = (rotation == 90 || rotation == 270) ? scr_h : scr_w;
    int native_h = (rotation == 90 || rotation == 270) ? scr_w : scr_h;
    size_t native_size = (size_t)((native_w + 1) / 2) * native_h;

    // ── 1. 读缓�?──
    uint32_t t0 = millis();
    FILE* fc = fopen(cpath, "rb");
    if (fc) {
        TmpHdr hdr;
        bool ok = false;
        if (fread(&hdr, sizeof(hdr), 1, fc) == 1 &&
            hdr.bpp == 4 &&
            hdr.w == (uint16_t)native_w &&
            hdr.h == (uint16_t)native_h &&
            hdr.img_rot == (uint16_t)g_img_rotation &&
            hdr.panel_rot == (uint16_t)rotation) {
            ok = (fread(scr, 1, native_size, fc) == native_size);
        }
        fclose(fc);
        if (ok) {
            Serial.printf("img: cache HIT %dx%d rot=%d %ums\n",
                          native_w, native_h, g_img_rotation,
                          (unsigned)(millis() - t0));
            return true;
        }
        Serial.printf("img: cache STALE, re-render\n");
    }

    // ── 2. 渲染 ──
    uint32_t t1 = millis();
    if (!render_fn(disp, img_path)) return false;
    uint32_t t_render = millis() - t1;

    // ── 3. 写缓�?──
    uint32_t t2 = millis();
    char dir[512];
    strncpy(dir, cpath, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = 0;
    char* ls = strrchr(dir, '/');
    if (ls) {
        *ls = 0;
        if (!mkdir_p(dir)) {
            Serial.printf("img: cache mkdir FAIL %s\n", dir);
        }
    }

    fc = fopen(cpath, "wb");
    if (fc) {
        TmpHdr hdr = {(uint16_t)native_w, (uint16_t)native_h, 4,
                      (uint16_t)g_img_rotation, (uint16_t)rotation, 0};
        fwrite(&hdr, sizeof(hdr), 1, fc);
        fwrite(scr, 1, native_size, fc);
        fclose(fc);
    }
    uint32_t t_write = millis() - t2;

    Serial.printf("img: render=%ums write=%ums total=%ums %dx%d rot=%d\n",
                  (unsigned)t_render, (unsigned)t_write,
                  (unsigned)(millis() - t0),
                  native_w, native_h, g_img_rotation);
    return true;
}

bool img_show_jpg_cached(FASTEPD& disp, const char* jpg_path) {
    return show_cached_impl(disp, jpg_path, img_draw_jpeg_4bpp_from_sd);
}

bool img_show_png_cached(FASTEPD& disp, const char* png_path) {
    return show_cached_impl(disp, png_path, img_draw_png_4bpp_from_sd);
}
