#include "img.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <JPEGDEC.h>
#include <PNGdec.h>
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "FastEPD.h"
#include "sysmode.h"
#include "utf8font.h"
#include "loading_ui.h"


// ── 图片渲染旋转接口（见 img.h�?──
static int g_img_rotation = 0;
static bool g_force_linear_gray = false;
static bool g_floyd_steinberg = false;
// Small images use the same aspect-fit policy as large images by default.
static bool g_force_fullscreen = true;
static int g_max_upscale = 0;
static bool g_target_rect_enabled = false;
static int g_target_x = 0, g_target_y = 0;
static int g_target_w = 0, g_target_h = 0;
static char g_cache_variant[32] = {};

void img_set_rotation(int rot) {
    rot = ((rot % 360) + 360) % 360;
    g_img_rotation = rot;
}
int img_get_rotation() { return g_img_rotation; }
void img_set_force_linear_gray(bool enabled) {
    g_force_linear_gray = enabled;
}
void img_set_floyd_steinberg(bool enabled) {
    g_floyd_steinberg = enabled;
}
void img_set_force_fullscreen(bool enabled) {
    g_force_fullscreen = enabled;
}
void img_set_max_upscale(int factor) {
    g_max_upscale = max(0, factor);
}
void img_set_target_rect(int x, int y, int width, int height) {
    g_target_rect_enabled = width > 0 && height > 0;
    g_target_x = x;
    g_target_y = y;
    g_target_w = width;
    g_target_h = height;
}
void img_clear_target_rect() {
    g_target_rect_enabled = false;
}

void img_set_cache_variant(const char* variant) {
    if (!variant) variant = "";
    strncpy(g_cache_variant, variant, sizeof(g_cache_variant) - 1);
    g_cache_variant[sizeof(g_cache_variant) - 1] = 0;
}

namespace {

int g_last_image_error = 0;
// Keep glyphs hot for the common cache-hit path. Only return their PSRAM when
// an image allocation actually fails, then retry once.
static void* image_ps_malloc(size_t bytes, const char* tag) {
  void* p = ps_malloc(bytes);
  if (p) return p;
  Serial.printf("img: %s needs %u bytes; trimming glyph cache and retrying\n",
                tag, (unsigned)bytes);
  utf8font_trim_glyph_cache();
  return ps_malloc(bytes);
}

struct RenderGeometry {
  int scr_w, scr_h;
  int rotation, img_rot;
  int iw, ih;
  int rw, rh;
  int dst_w, dst_h;
  int dst_x, dst_y;
};

struct NativeRect {
  int x, y, w, h;
  bool valid;
};

static NativeRect g_last_render_rect = {0, 0, 0, 0, false};

struct JpegDrawContext {
  uint8_t* buffer;
  const uint8_t* gray_lut;
  int scr_w;        // 逻辑屏宽 = disp.width()
  int scr_h;        // 逻辑屏高 = disp.height()
  int rotation;     // 面板旋转�?/90/180/270�?
  int img_rot;      // 图片额外旋转�?/90/180/270�?
  int iw, ih;       // 图片原始尺寸
  int dst_x, dst_y; // 目标居中偏移（逻辑坐标�?
  int16_t* map_rx;  // rotated source x -> destination x, -1 means skip
  int16_t* map_ry;  // rotated source y -> destination y, -1 means skip
  // 快速通道：rot=0 且无缩放时跳�?switch/mod/div
  bool fast_1x;     // img_rot==0 and both maps are identity
  int  native_pitch;// native 缓冲�?pitch（预计算�?
  int32_t* src_rx;  // destination x -> rotated source x
  int32_t* src_ry;  // destination y -> rotated source y
  int dst_w, dst_h;
  const int16_t* gray_level_fp;
  const int16_t* fs_output_level_fp;
  int16_t* fs_curr;
  int16_t* fs_next;
  int fs_line_len;
  uint8_t* fs_stripe;
  int fs_stripe_y;
  int fs_stripe_h;
};

// Aggressive white-biased nonlinear curve. These boundaries are deliberately
// below the linear 15,31,...,239 boundaries, lifting shadows and midtones while
// retaining black=0 and white=15.
static const uint8_t kGrayTo4bppThresholds[16] = {
   2,  4,  9, 16, 25, 36, 49, 64,
  81, 100, 121, 144, 169, 196, 225, 254
};

// ── 灰度映射模式�?──
// 定义 IMG_GRAY_LINEAR  �?线性均匀映射（gray >> 4�?-255 均分 16 级）
// 不定义（默认�?       �?阈值映射（kGrayTo4bppThresholds，视觉对比更好）
#ifndef IMG_GRAY_NONLINEAR
#define IMG_GRAY_NONLINEAR 1 // 1=nonlinear threshold LUT, 0=linear gray >> 4
#endif

// 256-entry LUT：避免每像素 16 次比�?
static uint8_t kGrayLUT[256];
static uint8_t kLinearGrayLUT[256];
// Desired gray level in 8.8 fixed point. Floyd-Steinberg consumes this
// continuous value directly from the original 8-bit gray input; it must not
// consume kLinearGrayLUT/kGrayLUT because those have already discarded the
// fractional level. Only the final per-pixel result is quantized to 4bpp.
static int16_t kGrayLevelFP[256];
static int16_t kLinearGrayLevelFP[256];
// ED115OC1 physical output brightness measured from the two opposing 300-DPI
// scans made on 2026-08-27. Values are normalized into the same 0..15*256
// domain used by the error diffuser. In particular, the 7->8 jump is
// 618->1839 rather than one nominal 256-unit step.
static const int16_t kED115OC1OutputLevelFP[16] = {
     0,   29,  103,  206,  265,  397,  515,  618,
  1839, 2016, 2192, 2545, 2987, 3560, 3663, 3840
};
static constexpr bool kUseED115OC1ScanCalibration =
    READER_DISPLAY_PANEL == BBEP_DISPLAY_ED1150C1;
static uint8_t kR5Lum[32], kG6Lum[64], kB5Lum[32];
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
        kLinearGrayLUT[i] = (uint8_t)(i >> 4);
        kLinearGrayLevelFP[i] = (int16_t)((i * 15 * 256 + 127) / 255);
    }
    // Interpolate between the centers of the nonlinear quantizer's bins.
    // This retains its tone curve, but lets neighboring pixels share the
    // fractional part instead of forcing every pixel to one hard level.
    int centers_x2[16];
    int lo = 0;
    for (int level = 0; level < 16; ++level) {
        const int hi = kGrayTo4bppThresholds[level];
        centers_x2[level] = lo + hi;
        lo = hi + 1;
    }
    for (int gray = 0; gray < 256; ++gray) {
        const int gx2 = gray * 2;
        if (gx2 <= centers_x2[0]) {
            kGrayLevelFP[gray] = 0;
            continue;
        }
        if (gx2 >= centers_x2[15]) {
            kGrayLevelFP[gray] = 15 * 256;
            continue;
        }
        int level = 0;
        while (level < 15 && gx2 > centers_x2[level + 1]) ++level;
        const int span = centers_x2[level + 1] - centers_x2[level];
        const int frac = ((gx2 - centers_x2[level]) * 256 + span / 2) / span;
        kGrayLevelFP[gray] = (int16_t)(level * 256 + frac);
    }
    // 77/150/28 sum to 255. Splitting RGB565 luminance into three tiny LUTs
    // avoids six integer divisions for every PNG pixel.
    for (int i = 0; i < 32; ++i) {
        kR5Lum[i] = (uint8_t)((i * 77 + 15) / 31);
        kB5Lum[i] = (uint8_t)((i * 28 + 15) / 31);
    }
    for (int i = 0; i < 64; ++i) {
        kG6Lum[i] = (uint8_t)((i * 150 + 31) / 63);
    }
    kGrayLUT_done = true;
}

static bool img_path_uses_linear_gray(const char* path) {
    if (g_force_linear_gray) return true;
#if IMG_GRAY_NONLINEAR
    static const char raw_root[] = "/sdcard/img_raw";
    if (!path) return false;
    const size_t n = sizeof(raw_root) - 1;
    return strncasecmp(path, raw_root, n) == 0 &&
           (path[n] == '/' || path[n] == 0);
#else
    (void)path;
    return true;
#endif
}

static const uint8_t* gray_lut_for_path(const char* path) {
    return img_path_uses_linear_gray(path) ? kLinearGrayLUT : kGrayLUT;
}

static bool img_path_uses_fs_dither(const char* path) {
    if (!g_floyd_steinberg || !path) return false;
    const char* ext = strrchr(path, '.');
    return ext && (strcasecmp(ext, ".png") == 0 ||
                   strcasecmp(ext, ".jpg") == 0 ||
                   strcasecmp(ext, ".jpeg") == 0);
}

struct PngDrawContext {
  PNG* png;          // 用于 getLineAsRGB565
  uint8_t* buffer;
  const uint8_t* gray_lut;
  int scr_w;        // 逻辑屏宽
  int scr_h;        // 逻辑屏高
  int rotation;     // 面板旋转
  int img_rot;      // 图片等效旋转（逻辑屏坐标系�?
  int iw, ih;       // 图片原始尺寸
  int dst_x, dst_y; // 居中偏移
  int16_t* map_rx;
  int16_t* map_ry;
  int32_t* src_rx;  // destination x -> rotated source x
  int32_t* src_ry;  // destination y -> rotated source y
  int dst_w, dst_h;
  uint16_t* line;   // RGB565 行缓�?
  const int16_t* gray_level_fp;
  const int16_t* fs_output_level_fp;
  int16_t* fs_curr;
  int16_t* fs_next;
  int fs_line_len;
};

static uint8_t fs_quantize(const int16_t* gray_level_fp,
                           const int16_t* output_level_fp,
                           int16_t* fs_curr, int16_t* fs_next,
                           int pos, uint8_t gray) {
  int value = (int)gray_level_fp[gray] + fs_curr[pos + 1];
  value = max(0, min(15 * 256, value));
  int level;
  int quantized;
  if (output_level_fp) {
    // Quantize in measured brightness space. This lets FS represent any point
    // inside a large physical gap by changing the spatial ratio of its two
    // neighboring output levels, while diffusing the actual brightness error.
    level = 0;
    while (level < 15 &&
           value > ((int)output_level_fp[level] +
                    (int)output_level_fp[level + 1]) / 2) {
      ++level;
    }
    quantized = output_level_fp[level];
  } else {
    level = max(0, min(15, (value + 128) >> 8));
    quantized = level * 256;
  }
  const int error = value - quantized;
  fs_curr[pos + 2] += (int16_t)((error * 7) / 16);
  fs_next[pos]     += (int16_t)((error * 3) / 16);
  fs_next[pos + 1] += (int16_t)((error * 5) / 16);
  fs_next[pos + 2] += (int16_t)(error / 16);
  return (uint8_t)level;
}

static void fs_finish_line(int16_t** fs_curr, int16_t** fs_next,
                           int fs_line_len) {
  int16_t* old = *fs_curr;
  *fs_curr = *fs_next;
  *fs_next = old;
  memset(*fs_next, 0, (size_t)(fs_line_len + 2) * sizeof(int16_t));
}

static bool compute_geometry(int iw, int ih, int scr_w, int scr_h,
                             int rotation, RenderGeometry* out) {
  if (!out || iw <= 0 || ih <= 0 || scr_w <= 0 || scr_h <= 0) return false;
  RenderGeometry g = {};
  g.scr_w = scr_w;
  g.scr_h = scr_h;
  g.rotation = rotation;
  g.img_rot = (g_img_rotation - rotation + 360) % 360;
  g.iw = iw;
  g.ih = ih;
  if (g.img_rot == 90 || g.img_rot == 270) {
    g.rw = ih;
    g.rh = iw;
  } else {
    g.rw = iw;
    g.rh = ih;
  }

  int box_x = 0, box_y = 0, box_w = scr_w, box_h = scr_h;
  if (g_target_rect_enabled) {
    box_x = g_target_x;
    box_y = g_target_y;
    box_w = g_target_w;
    box_h = g_target_h;
    if (box_x < 0) { box_w += box_x; box_x = 0; }
    if (box_y < 0) { box_h += box_y; box_y = 0; }
    if (box_x + box_w > scr_w) box_w = scr_w - box_x;
    if (box_y + box_h > scr_h) box_h = scr_h - box_y;
    if (box_w <= 0 || box_h <= 0) return false;
  }

  if (!g_force_fullscreen && g.rw <= box_w && g.rh <= box_h) {
    g.dst_w = g.rw;
    g.dst_h = g.rh;
  } else if ((int64_t)box_w * g.rh <= (int64_t)box_h * g.rw) {
    g.dst_w = box_w;
    g.dst_h = (int)((int64_t)g.rh * box_w / g.rw);
  } else {
    g.dst_h = box_h;
    g.dst_w = (int)((int64_t)g.rw * box_h / g.rh);
  }
  // The streaming decoders currently map one destination sample per source
  // sample. Keep tiny images renderable until a dedicated upscale path is
  // available; normal EPUB covers and plates are larger than the panel.
  if (g.dst_w > g.rw || g.dst_h > g.rh) {
    g.dst_w = g.rw;
    g.dst_h = g.rh;
  }
  if (g.dst_w < 1) g.dst_w = 1;
  if (g.dst_h < 1) g.dst_h = 1;
  g.dst_x = box_x + (box_w - g.dst_w) / 2;
  g.dst_y = box_y + (box_h - g.dst_h) / 2;
  *out = g;
  return true;
}

static NativeRect logical_to_native_rect(const RenderGeometry& g) {
  NativeRect r = {};
  switch (g.rotation) {
    case 90:
      r.x = g.dst_y;
      r.y = g.scr_w - g.dst_x - g.dst_w;
      r.w = g.dst_h;
      r.h = g.dst_w;
      break;
    case 180:
      r.x = g.scr_w - g.dst_x - g.dst_w;
      r.y = g.scr_h - g.dst_y - g.dst_h;
      r.w = g.dst_w;
      r.h = g.dst_h;
      break;
    case 270:
      r.x = g.scr_h - g.dst_y - g.dst_h;
      r.y = g.dst_x;
      r.w = g.dst_h;
      r.h = g.dst_w;
      break;
    default:
      r.x = g.dst_x;
      r.y = g.dst_y;
      r.w = g.dst_w;
      r.h = g.dst_h;
      break;
  }
  r.valid = r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0;
  return r;
}

// Inverse nearest-neighbour map. This removes modulo/division from the hot
// callbacks and handles non-integer resize ratios without cropping.
static int16_t* build_axis_map(int src_len, int dst_len) {
  if (src_len <= 0 || dst_len <= 0 || dst_len > src_len || dst_len > INT16_MAX)
    return nullptr;
  int16_t* map = (int16_t*)image_ps_malloc((size_t)src_len * sizeof(int16_t),
                                           "axis map");
  if (!map) return nullptr;
  memset(map, 0xFF, (size_t)src_len * sizeof(int16_t));
  for (int d = 0; d < dst_len; ++d) {
    int s = (int)(((int64_t)(2 * d + 1) * src_len) / (2 * dst_len));
    if (s >= src_len) s = src_len - 1;
    map[s] = (int16_t)d;
  }
  return map;
}

static int32_t* build_dest_map(int src_len, int dst_len) {
  if (src_len <= 0 || dst_len <= 0 || dst_len > src_len) return nullptr;
  int32_t* map = (int32_t*)image_ps_malloc((size_t)dst_len * sizeof(int32_t),
                                           "destination map");
  if (!map) return nullptr;
  for (int d = 0; d < dst_len; ++d) {
    int s = (int)(((int64_t)(2 * d + 1) * src_len) / (2 * dst_len));
    map[d] = (s < src_len) ? s : (src_len - 1);
  }
  return map;
}

static inline uint8_t rgb565_to_gray(uint16_t rgb565) {
  return (uint8_t)(kR5Lum[(rgb565 >> 11) & 0x1F] +
                   kG6Lum[(rgb565 >> 5) & 0x3F] +
                   kB5Lum[rgb565 & 0x1F]);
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

static void jpeg_flush_fs_stripe(JpegDrawContext* ctx) {
  if (!ctx || !ctx->fs_stripe || ctx->fs_stripe_y < 0 ||
      ctx->fs_stripe_h <= 0) return;

  for (int row = 0; row < ctx->fs_stripe_h; ++row) {
    const int sy = ctx->fs_stripe_y + row;
    if (sy < 0 || sy >= ctx->ih) continue;
    const uint8_t* source_row = ctx->fs_stripe + (size_t)row * ctx->iw;
    int fixed_dst;
    if (ctx->img_rot == 90)
      fixed_dst = ctx->map_rx[sy];
    else if (ctx->img_rot == 180)
      fixed_dst = ctx->map_ry[ctx->ih - 1 - sy];
    else if (ctx->img_rot == 270)
      fixed_dst = ctx->map_rx[ctx->ih - 1 - sy];
    else
      fixed_dst = ctx->map_ry[sy];
    if (fixed_dst < 0) continue;

    if (ctx->img_rot == 90 || ctx->img_rot == 270) {
      const int dx = fixed_dst;
      for (int dy = 0; dy < ctx->dst_h; ++dy) {
        const int ry = ctx->src_ry[dy];
        const int sx = (ctx->img_rot == 90) ? (ctx->iw - 1 - ry) : ry;
        const uint8_t pix = fs_quantize(
            ctx->gray_level_fp, ctx->fs_output_level_fp,
            ctx->fs_curr, ctx->fs_next,
            dy, source_row[sx]);
        put_pixel_native(ctx->buffer, ctx->scr_w, ctx->scr_h, ctx->rotation,
                         ctx->dst_x + dx, ctx->dst_y + dy, pix);
      }
    } else {
      const int dy = fixed_dst;
      for (int dx = 0; dx < ctx->dst_w; ++dx) {
        const int rx = ctx->src_rx[dx];
        const int sx = (ctx->img_rot == 180) ? (ctx->iw - 1 - rx) : rx;
        const uint8_t pix = fs_quantize(
            ctx->gray_level_fp, ctx->fs_output_level_fp,
            ctx->fs_curr, ctx->fs_next,
            dx, source_row[sx]);
        put_pixel_native(ctx->buffer, ctx->scr_w, ctx->scr_h, ctx->rotation,
                         ctx->dst_x + dx, ctx->dst_y + dy, pix);
      }
    }
    fs_finish_line(&ctx->fs_curr, &ctx->fs_next, ctx->fs_line_len);
  }
  ctx->fs_stripe_y = -1;
  ctx->fs_stripe_h = 0;
}

static int jpeg_draw(JPEGDRAW* pDraw) {
  loading_ui_poll();
  JpegDrawContext* ctx = static_cast<JpegDrawContext*>(pDraw->pUser);
  if (!ctx || !ctx->buffer) return 0;
  int start_x = pDraw->x, start_y = pDraw->y;
  int src_pitch = pDraw->iWidth;
  int w = pDraw->iWidthUsed, h = pDraw->iHeight;
  if (w <= 0 || h <= 0) return 1;
  const uint8_t* src = reinterpret_cast<const uint8_t*>(pDraw->pPixels);

  // JPEGDEC emits one MCU-height strip as one or more left-to-right blocks.
  // Collect the blocks, then diffuse errors over complete image scanlines so
  // no artificial seam is introduced at a decoder block boundary.
  if (ctx->fs_stripe) {
    if (ctx->fs_stripe_y >= 0 && start_y != ctx->fs_stripe_y)
      jpeg_flush_fs_stripe(ctx);
    if (ctx->fs_stripe_y < 0) {
      ctx->fs_stripe_y = start_y;
      ctx->fs_stripe_h = min(h, ctx->ih - start_y);
    }
    const int copy_x = max(0, start_x);
    const int source_skip = copy_x - start_x;
    const int copy_w = min(w - source_skip, ctx->iw - copy_x);
    if (copy_w > 0) {
      const int rows = min(h, ctx->fs_stripe_h);
      for (int row = 0; row < rows; ++row) {
        memcpy(ctx->fs_stripe + (size_t)row * ctx->iw + copy_x,
               src + (size_t)row * src_pitch + source_skip,
               (size_t)copy_w);
      }
    }
    if (start_x + w >= ctx->iw) jpeg_flush_fs_stripe(ctx);
    return 1;
  }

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
      const uint8_t* s = src + row * src_pitch;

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
          uint8_t pix = ctx->gray_lut[s[col]];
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
          uint8_t pix = ctx->gray_lut[s[col]];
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
          uint8_t pix = ctx->gray_lut[s[col]];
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
          uint8_t pix = ctx->gray_lut[s[col]];
          uint8_t cur = buf[idx];
          if (nx & 1) cur = (cur & 0xF0) | pix;
          else        cur = (cur & 0x0F) | (pix << 4);
          buf[idx] = cur;
        }
      }
    }
    return 1;
  }

  // General mapped path. One source pixel is selected for each destination
  // pixel, so large images are fitted exactly instead of being cropped.
  for (int row = 0; row < h; row++) {
    int sy = start_y + row;
    if (sy < 0 || sy >= ctx->ih) continue;
    const uint8_t* s = src + row * src_pitch;

    int fixed_dst;
    if (ctx->img_rot == 90)
      fixed_dst = ctx->map_rx[sy];
    else if (ctx->img_rot == 180)
      fixed_dst = ctx->map_ry[ctx->ih - 1 - sy];
    else if (ctx->img_rot == 270)
      fixed_dst = ctx->map_rx[ctx->ih - 1 - sy];
    else
      fixed_dst = ctx->map_ry[sy];
    if (fixed_dst < 0) continue;

    for (int col = 0; col < w; col++) {
      int sx = start_x + col;
      if (sx < 0 || sx >= ctx->iw) continue;
      int dx, dy;
      switch (ctx->img_rot) {
        case 90:
          dx = fixed_dst;
          dy = ctx->map_ry[ctx->iw - 1 - sx];
          break;
        case 180:
          dx = ctx->map_rx[ctx->iw - 1 - sx];
          dy = fixed_dst;
          break;
        case 270:
          dx = fixed_dst;
          dy = ctx->map_ry[sx];
          break;
        default:
          dx = ctx->map_rx[sx];
          dy = fixed_dst;
          break;
      }
      if (dx < 0 || dy < 0) continue;
      put_pixel_native(ctx->buffer, ctx->scr_w, ctx->scr_h, ctx->rotation,
                       ctx->dst_x + dx, ctx->dst_y + dy,
                       ctx->gray_lut[s[col]]);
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
  loading_ui_poll();
  PngDrawContext* ctx = static_cast<PngDrawContext*>(pDraw->pUser);
  if (!ctx || !ctx->png || !ctx->buffer || !ctx->line) return 0;
  int sy = pDraw->y;
  if (sy < 0 || sy >= ctx->ih) return 1;
  int w = pDraw->iWidth;
  if (w <= 0) return 1;

  int fixed_dst;
  if (ctx->img_rot == 90)
    fixed_dst = ctx->map_rx[sy];
  else if (ctx->img_rot == 180)
    fixed_dst = ctx->map_ry[ctx->ih - 1 - sy];
  else if (ctx->img_rot == 270)
    fixed_dst = ctx->map_rx[ctx->ih - 1 - sy];
  else
    fixed_dst = ctx->map_ry[sy];
  if (fixed_dst < 0) return 1; // Skip conversion for unused source rows.

  ctx->png->getLineAsRGB565(pDraw, ctx->line, PNG_RGB565_LITTLE_ENDIAN,
                            0xFFFFFFFF);

  // PNG callbacks contain a complete source scanline. Walk only destination
  // pixels and index the selected source samples directly; wide source rows no
  // longer pay a branch/lookup for every discarded pixel.
  if (ctx->img_rot == 90 || ctx->img_rot == 270) {
    int dx = fixed_dst;
    for (int dy = 0; dy < ctx->dst_h; ++dy) {
      int ry = ctx->src_ry[dy];
      int sx = (ctx->img_rot == 90) ? (ctx->iw - 1 - ry) : ry;
      const uint8_t gray = rgb565_to_gray(ctx->line[sx]);
      uint8_t pix = ctx->gray_level_fp
          ? fs_quantize(ctx->gray_level_fp, ctx->fs_output_level_fp,
                        ctx->fs_curr, ctx->fs_next,
                        dy, gray)
          : ctx->gray_lut[gray];
      put_pixel_native(ctx->buffer, ctx->scr_w, ctx->scr_h, ctx->rotation,
                       ctx->dst_x + dx, ctx->dst_y + dy, pix);
    }
    if (ctx->gray_level_fp)
      fs_finish_line(&ctx->fs_curr, &ctx->fs_next, ctx->fs_line_len);
  } else {
    int dy = fixed_dst;
    for (int dx = 0; dx < ctx->dst_w; ++dx) {
      int rx = ctx->src_rx[dx];
      int sx = (ctx->img_rot == 180) ? (ctx->iw - 1 - rx) : rx;
      const uint8_t gray = rgb565_to_gray(ctx->line[sx]);
      uint8_t pix = ctx->gray_level_fp
          ? fs_quantize(ctx->gray_level_fp, ctx->fs_output_level_fp,
                        ctx->fs_curr, ctx->fs_next,
                        dx, gray)
          : ctx->gray_lut[gray];
      put_pixel_native(ctx->buffer, ctx->scr_w, ctx->scr_h, ctx->rotation,
                       ctx->dst_x + dx, ctx->dst_y + dy, pix);
    }
    if (ctx->gray_level_fp)
      fs_finish_line(&ctx->fs_curr, &ctx->fs_next, ctx->fs_line_len);
  }
  return 1;
}
} // namespace

bool img_draw_jpeg_4bpp_from_sd(FASTEPD& disp, const char* path) {
  g_last_render_rect.valid = false;
  g_last_image_error = JPEG_SUCCESS;
  if (!path || !path[0]) {
    g_last_image_error = JPEG_INVALID_FILE;
    Serial.println("img: invalid path");
    return false;
  }

  FILE* f = fopen(path, "rb");
  if (!f) {
    g_last_image_error = JPEG_INVALID_FILE;
    Serial.printf("img: open failed %s\n", path);
    return false;
  }
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (size <= 0) {
    g_last_image_error = JPEG_INVALID_FILE;
    Serial.println("img: file size invalid");
    fclose(f);
    return false;
  }

  JPEGDEC* jpg = new JPEGDEC();
  if (!jpg) {
    utf8font_trim_glyph_cache();
    jpg = new JPEGDEC();
    if (!jpg) {
      g_last_image_error = JPEG_ERROR_MEMORY;
      Serial.println("img: jpeg alloc failed");
      fclose(f);
      return false;
    }
  }
  if (!jpg->open(f, (int)size, jpeg_close, jpeg_read, jpeg_seek, jpeg_draw)) {
    g_last_image_error = jpg->getLastError();
    Serial.printf("img: jpeg open failed err=%d\n", g_last_image_error);
    delete jpg;
    fclose(f);
    return false;
  }

  int iw = jpg->getWidth();
  int ih = jpg->getHeight();
  if (iw <= 0 || ih <= 0) {
    g_last_image_error = JPEG_INVALID_FILE;
    Serial.println("img: jpeg size invalid");
    jpg->close();
    delete jpg;
    return false;
  }

  RenderGeometry g;
  if (!compute_geometry(iw, ih, disp.width(), disp.height(),
                        disp.getRotation(), &g)) {
    g_last_image_error = JPEG_INVALID_PARAMETER;
    jpg->close();
    delete jpg;
    return false;
  }

  // JPEGDEC can discard high-frequency DCT coefficients at 1/2, 1/4 or 1/8
  // size. Pick the largest factor that still covers the exact target. This is
  // substantially faster than decoding every source pixel and dropping it.
  int decode_scale = 1;
  int decode_option = 0;
  if (jpg->getJPEGType() == JPEG_MODE_PROGRESSIVE) {
    decode_scale = 8; // JPEGDEC always emits progressive JPEGs at 1/8.
    decode_option = JPEG_SCALE_EIGHTH;
  } else {
    const int factors[] = {8, 4, 2};
    const int options[] = {JPEG_SCALE_EIGHTH, JPEG_SCALE_QUARTER, JPEG_SCALE_HALF};
    for (int i = 0; i < 3; ++i) {
      int sw = (iw + factors[i] - 1) / factors[i];
      int sh = (ih + factors[i] - 1) / factors[i];
      int srw = (g.img_rot == 90 || g.img_rot == 270) ? sh : sw;
      int srh = (g.img_rot == 90 || g.img_rot == 270) ? sw : sh;
      if (srw >= g.dst_w && srh >= g.dst_h) {
        decode_scale = factors[i];
        decode_option = options[i];
        break;
      }
    }
  }
  int diw = (iw + decode_scale - 1) / decode_scale;
  int dih = (ih + decode_scale - 1) / decode_scale;
  int drw = (g.img_rot == 90 || g.img_rot == 270) ? dih : diw;
  int drh = (g.img_rot == 90 || g.img_rot == 270) ? diw : dih;
  // Progressive images can be smaller than the desired target because the
  // library exposes only their DC preview. Do not invent pixels by enlarging.
  if (g.dst_w > drw || g.dst_h > drh) {
    g.dst_w = drw;
    g.dst_h = drh;
    if (g_target_rect_enabled) {
      g.dst_x = g_target_x + (g_target_w - g.dst_w) / 2;
      g.dst_y = g_target_y + (g_target_h - g.dst_h) / 2;
    } else {
      g.dst_x = (g.scr_w - g.dst_w) / 2;
      g.dst_y = (g.scr_h - g.dst_h) / 2;
    }
  }

  int16_t* map_rx = build_axis_map(drw, g.dst_w);
  int16_t* map_ry = build_axis_map(drh, g.dst_h);
  if (!map_rx || !map_ry) {
    g_last_image_error = JPEG_ERROR_MEMORY;
    Serial.println("img: jpeg scale-map alloc failed");
    free(map_rx);
    free(map_ry);
    jpg->close();
    delete jpg;
    return false;
  }

  init_gray_lut();
  JpegDrawContext ctx = {};
  ctx.buffer  = disp.currentBuffer();
  ctx.gray_lut = gray_lut_for_path(path);
  ctx.scr_w   = g.scr_w;
  ctx.scr_h   = g.scr_h;
  ctx.rotation = g.rotation;
  ctx.img_rot = g.img_rot;
  ctx.iw = diw; ctx.ih = dih;
  ctx.map_rx = map_rx; ctx.map_ry = map_ry;
  ctx.dst_w = g.dst_w; ctx.dst_h = g.dst_h;
  ctx.dst_x = g.dst_x; ctx.dst_y = g.dst_y;
  ctx.fast_1x = (decode_scale == 1 && g.img_rot == 0 &&
                 g.dst_w == iw && g.dst_h == ih);
  int native_w = (g.rotation == 90 || g.rotation == 270) ? g.scr_h : g.scr_w;
  ctx.native_pitch = (native_w + 1) / 2;

  const bool fs_enabled = img_path_uses_fs_dither(path);
  if (fs_enabled) {
    ctx.src_rx = build_dest_map(drw, g.dst_w);
    ctx.src_ry = build_dest_map(drh, g.dst_h);
    ctx.fs_line_len = (g.img_rot == 90 || g.img_rot == 270)
        ? g.dst_h : g.dst_w;
    ctx.fs_curr = (int16_t*)image_ps_malloc(
        (size_t)(ctx.fs_line_len + 2) * sizeof(int16_t),
        "JPEG FS current row");
    ctx.fs_next = (int16_t*)image_ps_malloc(
        (size_t)(ctx.fs_line_len + 2) * sizeof(int16_t),
        "JPEG FS next row");
    // JPEG MCU height is at most 16 output rows. A complete strip is small
    // enough to retain while JPEGDEC emits its horizontal callback chunks.
    ctx.fs_stripe = (uint8_t*)image_ps_malloc((size_t)diw * 16,
                                              "JPEG MCU strip");
    if (!ctx.src_rx || !ctx.src_ry || !ctx.fs_curr || !ctx.fs_next ||
        !ctx.fs_stripe) {
      g_last_image_error = JPEG_ERROR_MEMORY;
      Serial.println("img: JPEG FS strip alloc failed");
      free(ctx.src_rx); free(ctx.src_ry);
      free(ctx.fs_curr); free(ctx.fs_next); free(ctx.fs_stripe);
      free(map_rx); free(map_ry);
      jpg->close();
      delete jpg;
      return false;
    }
    memset(ctx.fs_curr, 0,
           (size_t)(ctx.fs_line_len + 2) * sizeof(int16_t));
    memset(ctx.fs_next, 0,
           (size_t)(ctx.fs_line_len + 2) * sizeof(int16_t));
    ctx.gray_level_fp = img_path_uses_linear_gray(path)
        ? kLinearGrayLevelFP : kGrayLevelFP;
    ctx.fs_output_level_fp = kUseED115OC1ScanCalibration
        ? kED115OC1OutputLevelFP : nullptr;
    ctx.fs_stripe_y = -1;
  }
  jpg->setUserPointer(&ctx);

  jpg->setPixelType(EIGHT_BIT_GRAYSCALE);
  uint32_t decode_t0 = millis();
  int rc = jpg->decode(0, 0, decode_option);
  jpeg_flush_fs_stripe(&ctx);
  uint32_t decode_ms = millis() - decode_t0;
  free(map_rx);
  free(map_ry);
  free(ctx.src_rx);
  free(ctx.src_ry);
  free(ctx.fs_curr);
  free(ctx.fs_next);
  free(ctx.fs_stripe);
  if (rc == 0) {
    g_last_image_error = jpg->getLastError();
    Serial.printf("img: decode fail rc=%d err=%d w=%d h=%d bpp=%d\n",
                  rc, g_last_image_error, iw, ih, jpg->getBpp());
    jpg->close();
    delete jpg;
    return false;
  }

  g_last_render_rect = logical_to_native_rect(g);
  Serial.printf("img: jpeg %dx%d scale=1/%d dst=%dx%d decode=%ums\n",
                iw, ih, decode_scale, g.dst_w, g.dst_h,
                (unsigned)decode_ms);
  jpg->close();
  delete jpg;
  return true;
}

bool img_draw_png_4bpp_from_sd(FASTEPD& disp, const char* path) {
  g_last_render_rect.valid = false;
  g_last_image_error = PNG_SUCCESS;
  if (!path || !path[0]) {
    g_last_image_error = PNG_INVALID_FILE;
    Serial.println("img: invalid path");
    return false;
  }

  init_gray_lut();

  // PNGIMAGE 结构体很大（�?24KB ucPixels + 33KB ucZLIB），�?PSRAM 分配
  void* png_mem = image_ps_malloc(sizeof(PNG), "PNG decoder");
  if (!png_mem) {
    g_last_image_error = PNG_MEM_ERROR;
    Serial.println("img: png alloc failed");
    return false;
  }
  PNG* png = new (png_mem) PNG();

  int open_rc = png->open(path, png_open, png_close, png_read, png_seek, png_draw);
  if (open_rc != PNG_SUCCESS) {
    g_last_image_error = png->getLastError();
    Serial.printf("img: png open failed rc=%d err=%d\n", open_rc, png->getLastError());
    png->~PNG();
    free(png);
    return false;
  }

  int iw = png->getWidth();
  int ih = png->getHeight();
  if (iw <= 0 || ih <= 0) {
    g_last_image_error = png->getLastError();
    if (g_last_image_error == PNG_SUCCESS) g_last_image_error = PNG_INVALID_FILE;
    Serial.printf("img: png size invalid %dx%d err=%d\n", iw, ih, png->getLastError());
    png->close();
    png->~PNG();
    free(png);
    return false;
  }
  // PNG_TOO_BIG 检查（iPitch >= PNG_MAX_BUFFERED_PIXELS�?
  if (png->getLastError() == PNG_TOO_BIG) {
    g_last_image_error = PNG_TOO_BIG;
    Serial.printf("img: png TOO_BIG %dx%d bpp=%d (increase PNG_MAX_BUFFERED_PIXELS)\n",
                  iw, ih, png->getBpp());
    png->close();
    png->~PNG();
    free(png);
    return false;
  }

  RenderGeometry g;
  if (!compute_geometry(iw, ih, disp.width(), disp.height(),
                        disp.getRotation(), &g)) {
    g_last_image_error = PNG_INVALID_PARAMETER;
    png->close();
    png->~PNG();
    free(png);
    return false;
  }

  int16_t* map_rx = build_axis_map(g.rw, g.dst_w);
  int16_t* map_ry = build_axis_map(g.rh, g.dst_h);
  int32_t* src_rx = build_dest_map(g.rw, g.dst_w);
  int32_t* src_ry = build_dest_map(g.rh, g.dst_h);
  if (!map_rx || !map_ry || !src_rx || !src_ry) {
    g_last_image_error = PNG_MEM_ERROR;
    Serial.println("img: png scale-map alloc failed");
    free(map_rx);
    free(map_ry);
    free(src_rx);
    free(src_ry);
    png->close();
    png->~PNG();
    free(png);
    return false;
  }

  // PNG 需要一个整图缓冲区（pImage）或 draw 回调。我们用回调模式�?
  // 但库仍要�?pImage �?NULL �?pfnDraw �?NULL——我们设�?pfnDraw�?
  // 所�?pImage 可以�?NULL。但某些代码路径会检�?pImage，给�?dummy�?
  // 实际�?setBuffer(NULL) 即可，回调模式不需要整图缓冲�?
  png->setBuffer(nullptr);

  // RGB565 行缓�?
  uint16_t* line = (uint16_t*)image_ps_malloc((size_t)iw * sizeof(uint16_t),
                                              "PNG scanline");
  if (!line) {
    g_last_image_error = PNG_MEM_ERROR;
    Serial.println("img: png line alloc failed");
    free(map_rx);
    free(map_ry);
    free(src_rx);
    free(src_ry);
    png->close();
    png->~PNG();
    free(png);
    return false;
  }

  PngDrawContext ctx = {};
  ctx.png = png;
  ctx.buffer = disp.currentBuffer();
  ctx.gray_lut = gray_lut_for_path(path);
  ctx.scr_w = g.scr_w;
  ctx.scr_h = g.scr_h;
  ctx.rotation = g.rotation;
  ctx.img_rot = g.img_rot;
  ctx.iw = iw; ctx.ih = ih;
  ctx.map_rx = map_rx; ctx.map_ry = map_ry;
  ctx.src_rx = src_rx; ctx.src_ry = src_ry;
  ctx.dst_w = g.dst_w; ctx.dst_h = g.dst_h;
  ctx.dst_x = g.dst_x; ctx.dst_y = g.dst_y;
  ctx.line = line;
  const bool fs_enabled = img_path_uses_fs_dither(path);
  const int fs_line_len = (g.img_rot == 90 || g.img_rot == 270)
      ? g.dst_h : g.dst_w;
  if (fs_enabled) {
    ctx.fs_curr = (int16_t*)image_ps_malloc(
        (size_t)(fs_line_len + 2) * sizeof(int16_t), "PNG FS current row");
    ctx.fs_next = (int16_t*)image_ps_malloc(
        (size_t)(fs_line_len + 2) * sizeof(int16_t), "PNG FS next row");
    if (!ctx.fs_curr || !ctx.fs_next) {
      Serial.println("img: PNG FS buffers unavailable; using direct gray");
      free(ctx.fs_curr);
      free(ctx.fs_next);
      ctx.fs_curr = ctx.fs_next = nullptr;
    } else {
      memset(ctx.fs_curr, 0, (size_t)(fs_line_len + 2) * sizeof(int16_t));
      memset(ctx.fs_next, 0, (size_t)(fs_line_len + 2) * sizeof(int16_t));
      ctx.fs_line_len = fs_line_len;
      ctx.gray_level_fp = img_path_uses_linear_gray(path)
          ? kLinearGrayLevelFP : kGrayLevelFP;
      ctx.fs_output_level_fp = kUseED115OC1ScanCalibration
          ? kED115OC1OutputLevelFP : nullptr;
    }
  }

  uint32_t decode_t0 = millis();
  int rc = png->decode(&ctx, PNG_FAST_PALETTE); // no CRC; fast RGB565 palette
  uint32_t decode_ms = millis() - decode_t0;
  if (rc != PNG_SUCCESS) {
    g_last_image_error = png->getLastError();
    if (g_last_image_error == PNG_SUCCESS) g_last_image_error = rc;
    Serial.printf("img: png decode error %d err=%d\n", rc, png->getLastError());
  }

  free(line);
  free(ctx.fs_curr);
  free(ctx.fs_next);
  free(map_rx);
  free(map_ry);
  free(src_rx);
  free(src_ry);
  png->close();
  png->~PNG();
  free(png);
  if (rc == PNG_SUCCESS) {
    g_last_render_rect = logical_to_native_rect(g);
    Serial.printf("img: png %dx%d dst=%dx%d decode=%ums\n",
                  iw, ih, g.dst_w, g.dst_h, (unsigned)decode_ms);
  }
  return rc == PNG_SUCCESS;
}

// ══════════════════════════════════════════════════�?
//  JPG 缓存显示（temp 目录，防重名双层路径�?
// ══════════════════════════════════════════════════�?

#include <errno.h>
#include <dirent.h>

// Versioned cache header. Payload is a compact native-orientation 4bpp rect,
// not a full framebuffer. Small images therefore use their original pixel
// dimensions; oversized images use only their screen-fitted dimensions.
#pragma pack(push, 1)
struct TmpHdr {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint16_t canvas_w;
    uint16_t canvas_h;
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
    uint16_t row_bytes;
    uint16_t bpp;
    uint16_t img_rot;
    uint16_t panel_rot;
    uint64_t source_size;
    int64_t  source_mtime;
    uint32_t payload_size;
    uint32_t data_offset;
    uint32_t flags;
};
#pragma pack(pop)

static const uint32_t TMP_MAGIC = 0x32433449U; // "I4C2" little-endian
// Keep caches from different gray mappings separate. Version 9 adds the
// ED115OC1 scanner-measured output curve to Floyd-Steinberg quantization.
static const uint16_t TMP_VERSION = 9;
static const uint32_t TMP_FLAG_NATIVE_RECT = 1U;
static const uint32_t TMP_FLAG_LINEAR_GRAY = 2U;
static const uint32_t TMP_FLAG_FULLSCREEN = 4U;
static const uint32_t TMP_FLAG_FS_DITHER = 8U;
static const uint32_t TMP_FLAG_KNOWN = TMP_FLAG_NATIVE_RECT | TMP_FLAG_LINEAR_GRAY |
                                       TMP_FLAG_FULLSCREEN | TMP_FLAG_FS_DITHER;
static const uint32_t TMP_DATA_OFFSET = 512U;
static_assert(sizeof(TmpHdr) <= TMP_DATA_OFFSET, "cache header exceeds aligned block");

static bool current_target_native_rect(int scr_w, int scr_h, int rotation,
                                       NativeRect* out) {
    if (!out || !g_target_rect_enabled) return false;
    int x = g_target_x, y = g_target_y;
    int w = g_target_w, h = g_target_h;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > scr_w) w = scr_w - x;
    if (y + h > scr_h) h = scr_h - y;
    if (w <= 0 || h <= 0) return false;
    NativeRect target = {};
    switch (rotation) {
      case 90:
        target = {y, scr_w - x - w, h, w, true};
        break;
      case 180:
        target = {scr_w - x - w, scr_h - y - h, w, h, true};
        break;
      case 270:
        target = {scr_h - y - h, x, h, w, true};
        break;
      default:
        target = {x, y, w, h, true};
        break;
    }
    *out = target;
    return true;
}

static bool cache_rect_matches_target(const TmpHdr& hdr, int scr_w,
                                      int scr_h, int rotation) {
    if (!g_target_rect_enabled) return true;
    NativeRect target = {};
    if (!current_target_native_rect(scr_w, scr_h, rotation, &target))
        return false;
    // Thumbnail payloads are position-independent. They can be centered in a
    // gallery card or the image-settings preview at read time.
    const bool fills_one_axis =
        (abs((int)hdr.w - target.w) <= 2 && hdr.h <= target.h) ||
        (abs((int)hdr.h - target.h) <= 2 && hdr.w <= target.w);
    return fills_one_axis && hdr.w > 0 && hdr.h > 0 &&
           hdr.w <= target.w && hdr.h <= target.h;
}

static inline uint8_t packed4_get(const uint8_t* row, int x) {
    uint8_t v = row[x >> 1];
    return (x & 1) ? (v & 0x0F) : (v >> 4);
}

static inline void packed4_set(uint8_t* row, int x, uint8_t value) {
    uint8_t& cell = row[x >> 1];
    if (x & 1) cell = (uint8_t)((cell & 0xF0) | (value & 0x0F));
    else cell = (uint8_t)((cell & 0x0F) | ((value & 0x0F) << 4));
}

static uint8_t* alloc_cache_io_buffer(size_t minimum, size_t* actual_size) {
    static const size_t sizes[] = {64U * 1024U, 32U * 1024U, 16U * 1024U,
                                   8U * 1024U, 4U * 1024U};
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    for (size_t candidate : sizes) {
        if (candidate < minimum) continue;
        uint8_t* p = (uint8_t*)heap_caps_malloc(candidate, caps);
        if (p) {
            *actual_size = candidate;
            return p;
        }
    }
    // Glyph bitmaps live in PSRAM, but their LRU nodes occupy a little internal
    // heap. Releasing them can still recover a fragmented allocation edge case.
    Serial.println("img: internal DMA buffer unavailable; trimming glyph cache");
    utf8font_trim_glyph_cache();
    for (size_t candidate : sizes) {
        if (candidate < minimum) continue;
        uint8_t* p = (uint8_t*)heap_caps_malloc(candidate, caps);
        if (p) {
            *actual_size = candidate;
            return p;
        }
    }
    uint8_t* fallback = (uint8_t*)malloc(minimum);
    if (fallback) *actual_size = minimum;
    return fallback;
}

static void pack_native_row(uint8_t* out, const uint8_t* src,
                            int rect_x, int rect_w) {
    const int row_bytes = (rect_w + 1) / 2;
    if ((rect_x & 1) == 0) {
        memcpy(out, src + (rect_x >> 1), (size_t)row_bytes);
        if (rect_w & 1) out[row_bytes - 1] &= 0xF0;
        return;
    }
    for (int x = 0; x < rect_w; x += 2) {
        uint8_t a = packed4_get(src, rect_x + x);
        uint8_t b = (x + 1 < rect_w) ? packed4_get(src, rect_x + x + 1) : 0;
        out[x >> 1] = (uint8_t)((a << 4) | b);
    }
}

static void fill_native_white(uint8_t* canvas, int canvas_w,
                              const NativeRect& box) {
    const int pitch = (canvas_w + 1) / 2;
    for (int y = box.y; y < box.y + box.h; ++y) {
        uint8_t* row = canvas + (size_t)y * pitch;
        for (int x = box.x; x < box.x + box.w; ++x)
            packed4_set(row, x, 15);
    }
}

static bool upscale_native_rect(uint8_t* canvas, int canvas_w, int canvas_h,
                                int rotation, int logical_w, int logical_h,
                                NativeRect* rect) {
    if (!g_force_fullscreen || !canvas || !rect || !rect->valid ||
        rect->w <= 0 || rect->h <= 0) return true;

    NativeRect box = {0, 0, canvas_w, canvas_h, true};
    if (g_target_rect_enabled) {
        int x = max(0, g_target_x), y = max(0, g_target_y);
        int w = min(g_target_w, logical_w - x);
        int h = min(g_target_h, logical_h - y);
        if (w <= 0 || h <= 0) return false;
        switch (rotation) {
            case 90:  box = {y, logical_w - x - w, h, w, true}; break;
            case 180: box = {logical_w - x - w, logical_h - y - h,
                             w, h, true}; break;
            case 270: box = {logical_h - y - h, x, h, w, true}; break;
            default:  box = {x, y, w, h, true}; break;
        }
    }

    int target_w, target_h;
    if ((int64_t)box.w * rect->h <= (int64_t)box.h * rect->w) {
        target_w = box.w;
        target_h = (int)((int64_t)rect->h * box.w / rect->w);
    } else {
        target_h = box.h;
        target_w = (int)((int64_t)rect->w * box.h / rect->h);
    }
    if (g_max_upscale > 0) {
        const int cap_w = rect->w > INT_MAX / g_max_upscale
            ? INT_MAX : rect->w * g_max_upscale;
        const int cap_h = rect->h > INT_MAX / g_max_upscale
            ? INT_MAX : rect->h * g_max_upscale;
        if (target_w > cap_w || target_h > cap_h) {
            if ((int64_t)target_w * cap_h <= (int64_t)target_h * cap_w) {
                target_h = cap_h;
                target_w = (int)((int64_t)rect->w * target_h / rect->h);
            } else {
                target_w = cap_w;
                target_h = (int)((int64_t)rect->h * target_w / rect->w);
            }
        }
    }
    if (target_w <= rect->w && target_h <= rect->h) return true;

    const int source_pitch = (rect->w + 1) / 2;
    const size_t source_size = (size_t)source_pitch * rect->h;
    uint8_t* source = (uint8_t*)image_ps_malloc(source_size,
                                                 "fullscreen source");
    uint16_t* xmap = (uint16_t*)image_ps_malloc(
        (size_t)target_w * sizeof(uint16_t), "fullscreen x map");
    if (!source || !xmap) {
        free(source);
        free(xmap);
        Serial.println("img: fullscreen upscale alloc failed; keeping native size");
        return false;
    }

    const int canvas_pitch = (canvas_w + 1) / 2;
    for (int y = 0; y < rect->h; ++y)
        pack_native_row(source + (size_t)y * source_pitch,
                        canvas + (size_t)(rect->y + y) * canvas_pitch,
                        rect->x, rect->w);
    for (int x = 0; x < target_w; ++x)
        xmap[x] = (uint16_t)((int64_t)x * rect->w / target_w);

    if (g_target_rect_enabled) fill_native_white(canvas, canvas_w, box);
    else memset(canvas, 0xFF, (size_t)canvas_pitch * canvas_h);
    const int target_x = box.x + (box.w - target_w) / 2;
    const int target_y = box.y + (box.h - target_h) / 2;
    for (int y = 0; y < target_h; ++y) {
        if ((y & 31) == 0) loading_ui_poll();
        const int sy = (int)((int64_t)y * rect->h / target_h);
        const uint8_t* source_row = source + (size_t)sy * source_pitch;
        uint8_t* target_row = canvas + (size_t)(target_y + y) * canvas_pitch;
        for (int x = 0; x < target_w; ++x)
            packed4_set(target_row, target_x + x,
                        packed4_get(source_row, xmap[x]));
    }
    free(source);
    free(xmap);
    Serial.printf("img: fullscreen upscale %dx%d -> %dx%d\n",
                  rect->w, rect->h, target_w, target_h);
    rect->x = target_x;
    rect->y = target_y;
    rect->w = target_w;
    rect->h = target_h;
    return true;
}

static void unpack_native_row(uint8_t* dst, const uint8_t* row,
                              int rect_x, int rect_w) {
    if ((rect_x & 1) == 0) {
        int full_bytes = rect_w >> 1;
        if (full_bytes) memcpy(dst + (rect_x >> 1), row, (size_t)full_bytes);
        if (rect_w & 1) {
            uint8_t* d = dst + (rect_x >> 1) + full_bytes;
            *d = (uint8_t)((*d & 0x0F) | (row[full_bytes] & 0xF0));
        }
        return;
    }
    uint8_t* first = dst + (rect_x >> 1);
    *first = (uint8_t)((*first & 0xF0) | packed4_get(row, 0));
    int x = 1;
    for (; x + 1 < rect_w; x += 2) {
        dst[(rect_x + x) >> 1] =
            (uint8_t)((packed4_get(row, x) << 4) | packed4_get(row, x + 1));
    }
    if (x < rect_w) {
        uint8_t* d = dst + ((rect_x + x) >> 1);
        *d = (uint8_t)((*d & 0x0F) | (packed4_get(row, x) << 4));
    }
}

static bool write_native_rect(FILE* f, const uint8_t* screen, int native_w,
                              const NativeRect& rect) {
    const int screen_pitch = (native_w + 1) / 2;
    const int row_bytes = (rect.w + 1) / 2;
    size_t io_size = 0;
    uint8_t* io = alloc_cache_io_buffer((size_t)row_bytes, &io_size);
    if (!io) return false;
    const bool contiguous = rect.x == 0 && rect.w == native_w;
    bool ok = true;
    if (contiguous) {
        const uint8_t* src = screen + rect.y * screen_pitch;
        size_t remaining = (size_t)row_bytes * rect.h;
        while (remaining && ok) {
            loading_ui_poll();
            size_t chunk = remaining < io_size ? remaining : io_size;
            memcpy(io, src, chunk);
            ok = fwrite(io, 1, chunk, f) == chunk;
            src += chunk;
            remaining -= chunk;
        }
    } else {
        size_t rows_per_chunk = io_size / (size_t)row_bytes;
        int y = 0;
        while (y < rect.h && ok) {
            loading_ui_poll();
            int rows = rect.h - y;
            if ((size_t)rows > rows_per_chunk) rows = (int)rows_per_chunk;
            for (int r = 0; r < rows; ++r) {
                const uint8_t* src = screen + (rect.y + y + r) * screen_pitch;
                pack_native_row(io + (size_t)r * row_bytes, src, rect.x, rect.w);
            }
            size_t bytes = (size_t)rows * row_bytes;
            ok = fwrite(io, 1, bytes, f) == bytes;
            y += rows;
        }
    }
    Serial.printf("img: cache write path=%s io=%uKB\n",
                  contiguous ? "contiguous" : "rect", (unsigned)(io_size / 1024));
    free(io);
    return ok;
}

static bool read_native_rect(FILE* f, uint8_t* screen, int native_w,
                             const NativeRect& rect) {
    const int screen_pitch = (native_w + 1) / 2;
    const int row_bytes = (rect.w + 1) / 2;
    size_t io_size = 0;
    uint8_t* io = alloc_cache_io_buffer((size_t)row_bytes, &io_size);
    if (!io) return false;
    const bool contiguous = rect.x == 0 && rect.w == native_w;
    bool ok = true;
    uint64_t read_us = 0;
    uint64_t copy_us = 0;
    const size_t payload_bytes = (size_t)row_bytes * rect.h;
    if (contiguous) {
        uint8_t* dst = screen + rect.y * screen_pitch;
        size_t remaining = payload_bytes;
        while (remaining && ok) {
            loading_ui_poll();
            size_t chunk = remaining < io_size ? remaining : io_size;
            uint32_t t = micros();
            ok = fread(io, 1, chunk, f) == chunk;
            read_us += (uint32_t)(micros() - t);
            if (ok) {
                t = micros();
                memcpy(dst, io, chunk);
                copy_us += (uint32_t)(micros() - t);
            }
            dst += chunk;
            remaining -= chunk;
        }
    } else {
        size_t rows_per_chunk = io_size / (size_t)row_bytes;
        int y = 0;
        while (y < rect.h && ok) {
            loading_ui_poll();
            int rows = rect.h - y;
            if ((size_t)rows > rows_per_chunk) rows = (int)rows_per_chunk;
            size_t bytes = (size_t)rows * row_bytes;
            uint32_t t = micros();
            if (fread(io, 1, bytes, f) != bytes) {
                read_us += (uint32_t)(micros() - t);
                ok = false;
                break;
            }
            read_us += (uint32_t)(micros() - t);
            t = micros();
            for (int r = 0; r < rows; ++r) {
                uint8_t* dst = screen + (rect.y + y + r) * screen_pitch;
                unpack_native_row(dst, io + (size_t)r * row_bytes, rect.x, rect.w);
            }
            copy_us += (uint32_t)(micros() - t);
            y += rows;
        }
    }
    uint32_t read_ms = (uint32_t)(read_us / 1000U);
    uint32_t copy_ms = (uint32_t)(copy_us / 1000U);
    uint32_t rate_kbps = read_ms ?
        (uint32_t)(((uint64_t)payload_bytes * 1000U) / read_ms / 1024U) : 0;
    Serial.printf("img: cache read path=%s io=%uKB sd=%ums copy=%ums rate=%uKB/s\n",
                  contiguous ? "contiguous" : "rect", (unsigned)(io_size / 1024),
                  (unsigned)read_ms, (unsigned)copy_ms, (unsigned)rate_kbps);
    free(io);
    return ok;
}

// /sdcard/a/b/c.jpg �?/sdcard/temp/a/b/c.jpg.tmp
static bool make_cache_path(const char* src, char* out, size_t out_sz) {
    const char* pre = "/sdcard/";
    size_t plen = strlen(pre);
    if (strncmp(src, pre, plen) != 0) return false;
    int n = g_cache_variant[0]
        ? snprintf(out, out_sz, "/sdcard/temp/%s/%s.tmp",
                   g_cache_variant, src + plen)
        : snprintf(out, out_sz, "/sdcard/temp/%s.tmp", src + plen);
    return n > 0 && (size_t)n < out_sz;
}

static bool remove_cache_file_for_variant(const char* source,
                                          const char* variant) {
    char saved[sizeof(g_cache_variant)];
    strncpy(saved, g_cache_variant, sizeof(saved));
    img_set_cache_variant(variant);
    char path[544];
    const bool made = make_cache_path(source, path, sizeof(path));
    img_set_cache_variant(saved);
    if (!made) return false;
    bool removed = remove(path) == 0;
    const size_t n = strlen(path);
    if (n + 7 < sizeof(path)) {
        memcpy(path + n, ".failed", 8);
        removed = remove(path) == 0 || removed;
    }
    return removed;
}

bool img_clear_gallery_thumbnail_caches(const char* img_path) {
    if (!img_path || !img_path[0]) return false;
    bool removed = remove_cache_file_for_variant(img_path, "gallery-small");
    removed = remove_cache_file_for_variant(img_path, "gallery-large") || removed;
    Serial.printf("img: clear gallery thumbnails status=%d %s\n",
                  removed ? 1 : 0, img_path);
    return removed;
}

bool img_clear_caches(const char* img_path,
                      bool include_gallery_thumbnails) {
    if (!img_path || !img_path[0]) return false;
    bool removed = remove_cache_file_for_variant(img_path, nullptr);
    removed = remove_cache_file_for_variant(img_path,
                                            "image-settings-preview") || removed;
    removed = remove_cache_file_for_variant(img_path, "epub-inline") ||
              removed;
    if (include_gallery_thumbnails)
        removed = img_clear_gallery_thumbnail_caches(img_path) || removed;
    Serial.printf("img: clear caches status=%d %s\n", removed ? 1 : 0,
                  img_path);
    return removed;
}

static bool remove_cache_tree(const char* path, const char* root) {
    const size_t root_len = strlen(root);
    if (strncmp(path, root, root_len) != 0 ||
        (path[root_len] != 0 && path[root_len] != '/') ||
        strcmp(path, root) == 0) return false;
    struct stat st = {};
    if (stat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0;
    DIR* dir = opendir(path);
    if (!dir) return false;
    bool ok = true;
    for (dirent* entry = readdir(dir); entry; entry = readdir(dir)) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) continue;
        char child[640];
        const int n = snprintf(child, sizeof(child), "%s/%s", path,
                               entry->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child) ||
            !remove_cache_tree(child, root)) ok = false;
    }
    closedir(dir);
    return rmdir(path) == 0 && ok;
}

bool img_clear_all_gallery_caches() {
    const bool small = remove_cache_tree("/sdcard/temp/gallery-small",
                                         "/sdcard/temp");
    const bool large = remove_cache_tree("/sdcard/temp/gallery-large",
                                         "/sdcard/temp");
    const bool full = remove_cache_tree("/sdcard/temp/img",
                                        "/sdcard/temp");
    Serial.printf("gallery: clear all caches small=%d large=%d full=%d\n",
                  small ? 1 : 0, large ? 1 : 0, full ? 1 : 0);
    return small || large || full;
}

static bool mkdir_p(const char* path);

#pragma pack(push, 1)
struct ImageFailureMarker {
    uint32_t magic;
    uint16_t version;
    uint16_t error;
    uint64_t source_size;
    int64_t source_mtime;
};
#pragma pack(pop)

static constexpr uint32_t IMAGE_FAILURE_MAGIC = 0x31465249U; // "IRF1"

static bool make_failure_path(const char* img_path, char* out,
                              size_t out_size) {
    char cache_path[512];
    if (!make_cache_path(img_path, cache_path, sizeof(cache_path))) return false;
    const int n = snprintf(out, out_size, "%s.failed", cache_path);
    return n > 0 && static_cast<size_t>(n) < out_size;
}

static bool load_failure_marker(const char* img_path, const struct stat& source,
                                int* error) {
    char path[544];
    if (!make_failure_path(img_path, path, sizeof(path))) return false;
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    ImageFailureMarker marker = {};
    const bool read_ok = fread(&marker, 1, sizeof(marker), file) == sizeof(marker);
    fclose(file);
    const bool valid = read_ok && marker.magic == IMAGE_FAILURE_MAGIC &&
        marker.version == 1 && marker.source_size == (uint64_t)source.st_size &&
        marker.source_mtime == (int64_t)source.st_mtime;
    if (!valid) {
        remove(path);
        return false;
    }
    if (error) *error = marker.error;
    Serial.printf("img: negative cache HIT err=%u %s\n",
                  (unsigned)marker.error, img_path);
    return true;
}

bool img_cache_ready(const char* img_path) {
    if (!img_path || !img_path[0]) return false;
    struct stat source = {};
    if (stat(img_path, &source) != 0 || !S_ISREG(source.st_mode)) return true;
    int error = 0;
    if (load_failure_marker(img_path, source, &error)) return true;
    char path[512];
    struct stat cached = {};
    if (!make_cache_path(img_path, path, sizeof(path)) ||
        stat(path, &cached) != 0 || !S_ISREG(cached.st_mode)) return false;
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    TmpHdr hdr = {};
    const bool read_ok = fread(&hdr, 1, sizeof(hdr), file) == sizeof(hdr);
    fclose(file);
    const bool linear_gray = img_path_uses_linear_gray(img_path);
    const uint32_t expected_flags = TMP_FLAG_NATIVE_RECT |
        (linear_gray ? TMP_FLAG_LINEAR_GRAY : 0U) |
        (g_force_fullscreen ? TMP_FLAG_FULLSCREEN : 0U) |
        (img_path_uses_fs_dither(img_path) ? TMP_FLAG_FS_DITHER : 0U);
    const bool valid_rotation = hdr.panel_rot == 0 || hdr.panel_rot == 90 ||
                                hdr.panel_rot == 180 || hdr.panel_rot == 270;
    const int logical_w = (hdr.panel_rot == 90 || hdr.panel_rot == 270)
        ? hdr.canvas_h : hdr.canvas_w;
    const int logical_h = (hdr.panel_rot == 90 || hdr.panel_rot == 270)
        ? hdr.canvas_w : hdr.canvas_h;
    return read_ok && hdr.magic == TMP_MAGIC && hdr.version == TMP_VERSION &&
           hdr.header_size == sizeof(TmpHdr) &&
           hdr.data_offset == TMP_DATA_OFFSET && hdr.bpp == 4 &&
           hdr.flags == expected_flags &&
           hdr.img_rot == (uint16_t)g_img_rotation && valid_rotation &&
           hdr.source_size == (uint64_t)source.st_size &&
           hdr.source_mtime == (int64_t)source.st_mtime &&
           hdr.payload_size > 0 &&
           (uint64_t)cached.st_size >= hdr.data_offset + hdr.payload_size &&
           cache_rect_matches_target(hdr, logical_w, logical_h,
                                     hdr.panel_rot);
}

static bool store_failure_marker(const char* img_path,
                                 const struct stat& source, int error) {
    char path[544];
    if (!make_failure_path(img_path, path, sizeof(path))) return false;
    char dir[544];
    strncpy(dir, path, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = 0;
    char* slash = strrchr(dir, '/');
    if (!slash) return false;
    *slash = 0;
    if (!mkdir_p(dir)) return false;
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    const ImageFailureMarker marker = {
        IMAGE_FAILURE_MAGIC, 1,
        static_cast<uint16_t>(error > 0 ? error : 1),
        static_cast<uint64_t>(source.st_size),
        static_cast<int64_t>(source.st_mtime)};
    const bool ok = fwrite(&marker, 1, sizeof(marker), file) == sizeof(marker);
    fclose(file);
    Serial.printf("img: negative cache WRITE err=%u status=%s %s\n",
                  (unsigned)marker.error, ok ? "ok" : "fail", img_path);
    return ok;
}

bool img_restore_cached_rotation(FASTEPD& disp, const char* img_path) {
    if (!img_path || !img_path[0]) return false;

    char cpath[512];
    if (!make_cache_path(img_path, cpath, sizeof(cpath))) return false;

    FILE* f = fopen(cpath, "rb");
    if (!f) return false;
    TmpHdr hdr = {};
    const bool read_ok = fread(&hdr, 1, sizeof(hdr), f) == sizeof(hdr);
    fclose(f);

    const int panel_rot = disp.getRotation();
    const int canvas_w = (panel_rot == 90 || panel_rot == 270)
        ? disp.height() : disp.width();
    const int canvas_h = (panel_rot == 90 || panel_rot == 270)
        ? disp.width() : disp.height();
    const bool valid_rot = hdr.img_rot == 0 || hdr.img_rot == 90 ||
                           hdr.img_rot == 180 || hdr.img_rot == 270;

    // Versions 3..5 use this exact header. An old payload may miss validation,
    // but its orientation can still be retained while the payload is rebuilt.
    const bool valid = read_ok && hdr.magic == TMP_MAGIC &&
                       hdr.version >= 3 && hdr.version <= 8 &&
                       hdr.header_size == sizeof(TmpHdr) &&
                       hdr.data_offset == TMP_DATA_OFFSET &&
                       (hdr.flags & TMP_FLAG_NATIVE_RECT) != 0 &&
                       (hdr.flags & ~TMP_FLAG_KNOWN) == 0 && hdr.bpp == 4 &&
                       hdr.canvas_w == (uint16_t)canvas_w &&
                       hdr.canvas_h == (uint16_t)canvas_h &&
                       hdr.panel_rot == (uint16_t)panel_rot && valid_rot;
    if (!valid) return false;

    img_set_rotation((int)hdr.img_rot);
    Serial.printf("img: restore cached rot=%d\n", img_get_rotation());
    return true;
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

    g_last_image_error = 0;

    struct stat source_st = {};
    bool have_source_stat = stat(img_path, &source_st) == 0;
    int cached_error = 0;
    if (have_source_stat && load_failure_marker(img_path, source_st,
                                                &cached_error)) {
        g_last_image_error = cached_error;
        return false;
    }

    char cpath[512];
    if (!make_cache_path(img_path, cpath, sizeof(cpath))) return false;

    uint8_t* scr   = disp.currentBuffer();
    int      scr_w = disp.width();
    int      scr_h = disp.height();
    int      rotation = disp.getRotation();

    int native_w = (rotation == 90 || rotation == 270) ? scr_h : scr_w;
    int native_h = (rotation == 90 || rotation == 270) ? scr_w : scr_h;
    const bool linear_gray = img_path_uses_linear_gray(img_path);
    const uint32_t expected_flags = TMP_FLAG_NATIVE_RECT |
        (linear_gray ? TMP_FLAG_LINEAR_GRAY : 0U) |
        (g_force_fullscreen ? TMP_FLAG_FULLSCREEN : 0U) |
        (img_path_uses_fs_dither(img_path) ? TMP_FLAG_FS_DITHER : 0U);
    // ── 1. 读缓�?──
    uint32_t t0 = millis();
    FILE* fc = fopen(cpath, "rb");
    if (fc) {
        // Keep newlib/FatFS read buffering enabled. On this ESP32 framework,
        // _IONBF makes fread refill in tiny pieces and can turn a ~1 MB cache
        // hit into a 50-second operation even with a 64 KB destination buffer.
        alignas(4) uint8_t header_block[TMP_DATA_OFFSET];
        TmpHdr hdr = {};
        bool ok = false;
        if (fread(header_block, 1, sizeof(header_block), fc) == sizeof(header_block)) {
            memcpy(&hdr, header_block, sizeof(hdr));
        }
        if (hdr.magic == TMP_MAGIC && hdr.version == TMP_VERSION &&
            hdr.header_size == sizeof(TmpHdr) &&
            hdr.data_offset == TMP_DATA_OFFSET &&
            hdr.flags == expected_flags && hdr.bpp == 4 &&
            hdr.canvas_w == (uint16_t)native_w &&
            hdr.canvas_h == (uint16_t)native_h &&
            hdr.img_rot == (uint16_t)g_img_rotation &&
            hdr.panel_rot == (uint16_t)rotation &&
            have_source_stat &&
            hdr.source_size == (uint64_t)source_st.st_size &&
            hdr.source_mtime == (int64_t)source_st.st_mtime &&
            cache_rect_matches_target(hdr, scr_w, scr_h, rotation) &&
            hdr.w > 0 && hdr.h > 0 &&
            (uint32_t)hdr.x + hdr.w <= (uint32_t)native_w &&
            (uint32_t)hdr.y + hdr.h <= (uint32_t)native_h &&
            hdr.row_bytes == (uint16_t)((hdr.w + 1) / 2) &&
            hdr.payload_size == (uint32_t)hdr.row_bytes * hdr.h) {
            NativeRect rect = {(int)hdr.x, (int)hdr.y,
                               (int)hdr.w, (int)hdr.h, true};
            if (g_target_rect_enabled) {
                NativeRect target = {};
                if (current_target_native_rect(scr_w, scr_h, rotation,
                                               &target)) {
                    rect.x = target.x + (target.w - rect.w) / 2;
                    rect.y = target.y + (target.h - rect.h) / 2;
                }
            }
            ok = read_native_rect(fc, scr, native_w, rect);
        }
        fclose(fc);
        if (ok) {
            Serial.printf("img: cache HIT rect=%dx%d rot=%d gray=%s dither=%s %ums\n",
                          hdr.w, hdr.h, g_img_rotation,
                          linear_gray ? "linear" : "nonlinear",
                          img_path_uses_fs_dither(img_path) ? "FS" : "off",
                          (unsigned)(millis() - t0));
            return true;
        }
        Serial.printf("img: cache STALE, re-render\n");
    }

    // ── 2. 渲染 ──
    // Embedded thumbnails are part of a larger page already being composed;
    // a full loading page would discard the menu around them. Their outer
    // bookshelf batch owns the cover-index UI when applicable.
    if (!g_target_rect_enabled && have_source_stat)
        loading_ui_promote(LOADING_UI_IMAGE_CACHE, img_path);
    uint32_t t1 = millis();
    if (!render_fn(disp, img_path)) {
        if (g_last_image_error <= 0) g_last_image_error = 1;
        if (have_source_stat)
            store_failure_marker(img_path, source_st, g_last_image_error);
        return false;
    }
    upscale_native_rect(scr, native_w, native_h, rotation, scr_w, scr_h,
                        &g_last_render_rect);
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

    const NativeRect rect = g_last_render_rect;
    bool rect_ok = rect.valid && rect.x >= 0 && rect.y >= 0 &&
                   rect.x + rect.w <= native_w && rect.y + rect.h <= native_h;
    fc = (rect_ok && have_source_stat) ? fopen(cpath, "wb") : nullptr;
    if (fc) {
        setvbuf(fc, nullptr, _IONBF, 0);
        TmpHdr hdr = {};
        hdr.magic = TMP_MAGIC;
        hdr.version = TMP_VERSION;
        hdr.header_size = sizeof(TmpHdr);
        hdr.canvas_w = (uint16_t)native_w;
        hdr.canvas_h = (uint16_t)native_h;
        hdr.x = (uint16_t)rect.x;
        hdr.y = (uint16_t)rect.y;
        hdr.w = (uint16_t)rect.w;
        hdr.h = (uint16_t)rect.h;
        hdr.row_bytes = (uint16_t)((rect.w + 1) / 2);
        hdr.bpp = 4;
        hdr.img_rot = (uint16_t)g_img_rotation;
        hdr.panel_rot = (uint16_t)rotation;
        hdr.source_size = (uint64_t)source_st.st_size;
        hdr.source_mtime = (int64_t)source_st.st_mtime;
        hdr.payload_size = (uint32_t)hdr.row_bytes * hdr.h;
        hdr.data_offset = TMP_DATA_OFFSET;
        hdr.flags = expected_flags;
        alignas(4) uint8_t header_block[TMP_DATA_OFFSET] = {};
        memcpy(header_block, &hdr, sizeof(hdr));
        bool write_ok = fwrite(header_block, 1, sizeof(header_block), fc) ==
                            sizeof(header_block) &&
                        write_native_rect(fc, scr, native_w, rect);
        fclose(fc);
        if (!write_ok) Serial.printf("img: cache write failed %s\n", cpath);
    }
    uint32_t t_write = millis() - t2;

    Serial.printf("img: render=%ums write=%ums total=%ums cache=%dx%d rot=%d gray=%s dither=%s\n",
                  (unsigned)t_render, (unsigned)t_write,
                  (unsigned)(millis() - t0),
                  rect_ok ? rect.w : 0, rect_ok ? rect.h : 0, g_img_rotation,
                  linear_gray ? "linear" : "nonlinear",
                  img_path_uses_fs_dither(img_path) ? "FS" : "off");
    return true;
}

bool img_show_jpg_cached(FASTEPD& disp, const char* jpg_path) {
    loading_ui_begin();
    const bool ok = show_cached_impl(disp, jpg_path,
                                     img_draw_jpeg_4bpp_from_sd);
    loading_ui_end();
    return ok;
}

bool img_show_png_cached(FASTEPD& disp, const char* png_path) {
    loading_ui_begin();
    const bool ok = show_cached_impl(disp, png_path,
                                     img_draw_png_4bpp_from_sd);
    loading_ui_end();
    return ok;
}

int img_get_last_error() { return g_last_image_error; }

void img_draw_error_placeholder(FASTEPD& disp, const char* img_path,
                                int error) {
    disp.setMode(BB_MODE_4BPP);
    disp.fillScreen(0x0F);
    const int width = disp.width();
    const int height = disp.height();
    const FontIndexHeader* font = utf8font_header();
    const int line_h = font ? max(1, static_cast<int>(font->glyph_height)) : 80;
    char code[32];
    snprintf(code, sizeof(code), "ERR=%d", error > 0 ? error : 1);
    const int code_w = utf8font_measure_text(code);
    utf8font_drawSingleLine_buf(code, max(20, (width - code_w) / 2),
                                height / 2 - line_h * 2, width - 20, line_h,
                                disp.currentBuffer(), width, height);
    const char* name = img_path ? strrchr(img_path, '/') : nullptr;
    name = name ? name + 1 : (img_path && img_path[0] ? img_path : "IMAGE");
    utf8font_drawSentance_buf(name, 80, height / 2, width - 160, line_h,
                              disp.currentBuffer(), width, height);
}
