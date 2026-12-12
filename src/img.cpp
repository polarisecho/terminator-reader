#include "img.h"
#include "gray_resampler.h"
#include "image_pixels.h"
#include "document_image_contrast.h"
#include "table_image_enhancement.h"

// #define IMG_LOG_SOURCE_HISTOGRAM

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <new>
#include <sys/stat.h>

#include <JPEGDEC.h>
#include <PNGdec.h>
#include "png_gray.h"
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
static bool g_cover_exact = false;
static int g_cover_mask_paint = -2;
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
// Called only when a decoder is needed. Glyph bitmaps and their LRU nodes are
// rebuildable; font indices/handles and all live page/display buffers stay put.
// Cache hits never enter here. Later text drawing repopulates the glyph cache.
static void image_release_rebuildable_cache() {
  const uint32_t internal_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  const size_t internal_before = heap_caps_get_free_size(internal_caps);
  const size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  utf8font_trim_glyph_cache();
  const size_t internal_after = heap_caps_get_free_size(internal_caps);
  const size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  Serial.printf("img: reclaimed glyph cache sram=%u psram=%u bytes\n",
                (unsigned)(internal_after > internal_before ? internal_after - internal_before : 0),
                (unsigned)(psram_after > psram_before ? psram_after - psram_before : 0));
}

static void* image_ps_malloc(size_t bytes, const char* tag) {
  void* p = ps_malloc(bytes);
  if (p) return p;
  Serial.printf("img: %s needs %u bytes; trimming glyph cache and retrying\n",
                tag, (unsigned)bytes);
  utf8font_trim_glyph_cache();
  return ps_malloc(bytes);
}

// Leave internal headroom for SD DMA, system tasks and the display driver.
static void* image_hot_malloc(size_t bytes, const char* tag) {
  const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  const size_t available = heap_caps_get_free_size(caps);
  if (available > bytes + 64U * 1024U) {
    void* p = heap_caps_malloc(bytes, caps);
    if (p) return p;
  }
  Serial.printf("img: %s in PSRAM (%u bytes)\n", tag, (unsigned)bytes);
  return image_ps_malloc(bytes, tag);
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

enum class ImageEnhancement { None, ThinLines, WhiteDocument };

struct ResizeDrawContext {
  GrayResampler resize;
  TableImageEnhancement table;
  DocumentImageContrast document;
  bool document_contrast = false;
#ifdef IMG_LOG_SOURCE_HISTOGRAM
  uint32_t source_histogram[256] = {};
#endif
  RenderGeometry geometry;
  ImageNativeWriter writer;
  uint8_t* quantized = nullptr;
  uint8_t* tile = nullptr;
  static const int tile_rows = 16;
  const uint8_t* gray_lut = nullptr;
  const int16_t* gray_level_fp = nullptr;
  const int16_t* fs_output_level_fp = nullptr;
  int16_t* fs_curr = nullptr;
  int16_t* fs_next = nullptr;
};

struct JpegDrawContext {
  ResizeDrawContext draw;
  uint8_t* stripe = nullptr;
  int stripe_y = -1;
  int stripe_h = 0;
  uint32_t callback_us = 0;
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
static uint8_t kDocumentGrayLUT[256];
// Desired gray level in 8.8 fixed point. Floyd-Steinberg consumes this
// continuous value directly from the original 8-bit gray input; it must not
// consume kLinearGrayLUT/kGrayLUT because those have already discarded the
// fractional level. Only the final per-pixel result is quantized to 4bpp.
static int16_t kGrayLevelFP[256];
static int16_t kLinearGrayLevelFP[256];
static int16_t kDocumentGrayLevelFP[256];
// ED115OC1 physical output brightness measured by the replacement scanner on
// 2026-09-18. Raw patch medians were
//   28,30,34,38,39,44,49,51,92,96,100,113,123,140,146,148.
// They are normalized from black=28 and white=148 into the same 0..15*256
// domain used by the error diffuser. The measured 7->8 jump remains dominant,
// while 14->15 is only 64 units and is intentionally kept nearly coincident.
static const int16_t kED115OC1OutputLevelFP[16] = {
     0,   64,  192,  320,  352,  512,  672,  736,
  2048, 2176, 2304, 2720, 3040, 3584, 3776, 3840
};
static constexpr bool kUseED115OC1ScanCalibration =
    READER_DISPLAY_PANEL == BBEP_DISPLAY_ED115OC1;
static uint8_t kFSQuantizer[15 * 256 + 1];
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
    image_build_quantizer(kED115OC1OutputLevelFP, kFSQuantizer);
    for (int gray = 0; gray < 256; ++gray) {
        const int16_t level = kLinearGrayLevelFP[DocumentImageContrast::ink_gray(gray)];
        kDocumentGrayLevelFP[gray] = level;
        kDocumentGrayLUT[gray] = kUseED115OC1ScanCalibration
            ? kFSQuantizer[level] : (level + 128) >> 8;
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
    if(g_cover_exact)return true;
    const char* ext = strrchr(path, '.');
    return ext && (strcasecmp(ext, ".png") == 0 ||
                   strcasecmp(ext, ".jpg") == 0 ||
                   strcasecmp(ext, ".jpeg") == 0);
}

struct PngDrawContext {
  ResizeDrawContext draw;
  PNG* png = nullptr;
  PngGrayConverter gray;
  uint32_t callback_us = 0;
  bool allocation_failed = false;
  uint16_t* line = nullptr;
  uint8_t* gray_line = nullptr;
};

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
  // Cover JSON coordinates already use the logical screen orientation.
  g.img_rot = g_cover_exact ? 0 : (g_img_rotation - rotation + 360) % 360;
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
    if(g_cover_exact){g.dst_x=box_x;g.dst_y=box_y;g.dst_w=box_w;g.dst_h=box_h;*out=g;return true;}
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
  if (g_max_upscale > 0 &&
      ((int64_t)g.dst_w > (int64_t)g.rw * g_max_upscale ||
       (int64_t)g.dst_h > (int64_t)g.rh * g_max_upscale)) {
    g.dst_w = (int)((int64_t)g.rw * g_max_upscale);
    g.dst_h = (int)((int64_t)g.rh * g_max_upscale);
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

static void native_point(const RenderGeometry& g, int sx, int sy,
                         int dw, int dh, int& nx, int& ny) {
  int x = sx, y = sy;
  switch (g.img_rot) {
    case 90: x = sy; y = dw - 1 - sx; break;
    case 180: x = dw - 1 - sx; y = dh - 1 - sy; break;
    case 270: x = dh - 1 - sy; y = sx; break;
  }
  x += g.dst_x; y += g.dst_y;
  switch (g.rotation) {
    case 90: nx = y; ny = g.scr_w - 1 - x; break;
    case 180: nx = g.scr_w - 1 - x; ny = g.scr_h - 1 - y; break;
    case 270: nx = g.scr_h - 1 - y; ny = x; break;
    default: nx = x; ny = y; break;
  }
}

static void quantize_row(ResizeDrawContext* ctx, int sy, const uint8_t* row) {
  const int width = ctx->resize.dw;
  uint8_t* out = ctx->tile ? ctx->tile + (sy % ctx->tile_rows) * width : ctx->quantized;
  if (ctx->gray_level_fp) {
    const uint8_t* quantizer = ctx->fs_output_level_fp ? kFSQuantizer : nullptr;
    const int16_t* levels = ctx->document_contrast ? kDocumentGrayLevelFP : ctx->gray_level_fp;
    const bool preserve_black = ctx->document_contrast || ctx->table.storage;
    for (int x = 0; x < width; ++x) {
      // An enhanced stroke core is an exact black sample. Stop incoming error
      // there so it cannot lighten the core or spread along a thin rule.
      if (preserve_black && (ctx->document_contrast ? levels[row[x]] == 0 : row[x] == 0))
        out[x] = 0;
      else out[x] = image_fs_quantize(levels, ctx->fs_output_level_fp,
                                    quantizer, ctx->fs_curr, ctx->fs_next, x, row[x]);
    }
    fs_finish_line(&ctx->fs_curr, &ctx->fs_next, width);
  } else {
    const uint8_t* levels = ctx->document_contrast ? kDocumentGrayLUT : ctx->gray_lut;
    for (int x = 0; x < width; ++x) out[x] = levels[row[x]];
  }
  if (ctx->tile) {
    const int count = sy % ctx->tile_rows + 1;
    if (count == ctx->tile_rows || sy + 1 == ctx->resize.dh)
      ctx->writer.write(sy + 1 - count, ctx->tile, width, count);
  } else ctx->writer.write(sy, out, width, 1);
}

static void resize_emit(void* user, int sy, const uint8_t* row) {
  loading_ui_poll();
  auto* ctx = static_cast<ResizeDrawContext*>(user);
  if (!ctx->table.storage) {
    quantize_row(ctx, sy, row);
    return;
  }
  ctx->table.push(sy, ctx->resize.dw, ctx->resize.dh, row,
                  [ctx](int y, const uint8_t* pixels) { quantize_row(ctx, y, pixels); });
}

static void push_decoded_row(ResizeDrawContext& ctx, int y, const uint8_t* row) {
#ifdef IMG_LOG_SOURCE_HISTOGRAM
  for (int x = 0; x < ctx.resize.sw; ++x) ++ctx.source_histogram[row[x]];
#endif
  if (!ctx.document.source) {
    ctx.resize.push(y, row);
    return;
  }
  if (y != ctx.document.rows || y >= ctx.resize.sh) return;
  uint8_t* saved = ctx.document.source + (size_t)y * ctx.resize.sw;
  const uint8_t* above = y > 0 ? saved - ctx.resize.sw : row;
  memcpy(saved, row, ctx.resize.sw);
  ctx.document.count_row(row, above, ctx.resize.sw);
  ++ctx.document.rows;
}

static uint32_t finish_document_image(ResizeDrawContext& ctx) {
  if (!ctx.document.source || ctx.document.rows != ctx.resize.sh) return 0;
  const uint32_t started = micros();
  const uint32_t overlay_before = loading_ui_overlay_ms();
  const uint32_t pixels = (uint32_t)ctx.resize.sw * ctx.resize.sh;
  ctx.document_contrast = ctx.document.white_document(pixels);
  Serial.printf("img: white document=%d paper=%u ink=%u edges=%u pixels=%u\n",
                ctx.document_contrast, (unsigned)ctx.document.paper, (unsigned)ctx.document.ink,
                (unsigned)ctx.document.ink_edges, (unsigned)pixels);
  for (int y = 0; y < ctx.resize.sh; ++y) {
    loading_ui_poll();
    ctx.resize.push(y, ctx.document.source + (size_t)y * ctx.resize.sw);
  }
  const uint32_t elapsed = micros() - started;
  const uint32_t overlay = (loading_ui_overlay_ms() - overlay_before) * 1000U;
  return elapsed > overlay ? elapsed - overlay : 0;
}

#ifdef IMG_LOG_SOURCE_HISTOGRAM
static void log_source_histogram(const ResizeDrawContext& ctx, int iw, int ih, const char* path) {
  char buckets[176] = {};
  size_t used = 0;
  int peak = 0;
  uint32_t near_white = 0;
  for (int bin = 0; bin < 16; ++bin) {
    uint32_t count = 0;
    for (int gray = bin * 16; gray < (bin + 1) * 16; ++gray) {
      const uint32_t samples = ctx.source_histogram[gray];
      count += samples;
      if (gray < 240 && samples > ctx.source_histogram[peak]) peak = gray;
    }
    if (bin == 15) near_white = count;
    used += snprintf(buckets + used, sizeof(buckets) - used, "%s%lu",
                     bin ? "," : "", (unsigned long)count);
  }
  const uint32_t peak_count = ctx.source_histogram[peak];
  Serial.printf("img: source histogram src=%dx%d sampled=%dx%d near_white_240_255=%lu "
                "peak_below_240=%d peak_count=%lu bins=%s path=%s\n",
                iw, ih, ctx.resize.sw, ctx.resize.sh, (unsigned long)near_white,
                peak_count ? peak : -1, (unsigned long)peak_count, buckets, path);
}
#endif

static void resize_free(ResizeDrawContext* ctx) {
  free(ctx->resize.rows[0]); free(ctx->resize.rows[1]);
  free(ctx->resize.sums); free(ctx->resize.sums32);
  free(ctx->resize.xmap); free(ctx->resize.output);
  free(ctx->quantized); free(ctx->tile);
  free(ctx->fs_curr); free(ctx->fs_next);
  free(ctx->table.storage);
  free(ctx->document.source);
}

static bool resize_init(ResizeDrawContext* ctx, const RenderGeometry& g,
                        int sw, int sh, uint8_t* buffer, const char* path,
                        ImageEnhancement* enhancement = nullptr, bool full_source = false) {
  init_gray_lut();
  ctx->geometry = g;
  ctx->writer.buffer = buffer;
  ctx->gray_lut = gray_lut_for_path(path);
  GrayResampler& r = ctx->resize;
  r.sw = sw; r.sh = sh;
  const bool sideways = g.img_rot == 90 || g.img_rot == 270;
  r.dw = sideways ? g.dst_h : g.dst_w;
  r.dh = sideways ? g.dst_w : g.dst_h;
  r.emit = resize_emit; r.user = ctx;
  const int native_w = (g.rotation == 90 || g.rotation == 270) ? g.scr_h : g.scr_w;
  ctx->writer.pitch = (native_w + 1) / 2;
  if(g_cover_exact){ctx->writer.clip_width=native_w;ctx->writer.clip_height=(g.rotation==90||g.rotation==270)?g.scr_w:g.scr_h;
    ctx->writer.mask_paint = g_cover_mask_paint;}
  native_point(g, 0, 0, r.dw, r.dh, ctx->writer.x0, ctx->writer.y0);
  int nx, ny;
  native_point(g, 1, 0, r.dw, r.dh, nx, ny);
  ctx->writer.dx = nx - ctx->writer.x0; ctx->writer.dy = ny - ctx->writer.y0;
  native_point(g, 0, 1, r.dw, r.dh, nx, ny);
  ctx->writer.row_dx = nx - ctx->writer.x0; ctx->writer.row_dy = ny - ctx->writer.y0;
  // Error diffusion repeatedly reads/writes both rows for every output pixel.
  // Allocate these before the larger resampling maps and optional output tile.
  if (img_path_uses_fs_dither(path)) {
    ctx->fs_curr = (int16_t*)image_hot_malloc((size_t)(r.dw + 2) * sizeof(int16_t), "FS row");
    ctx->fs_next = (int16_t*)image_hot_malloc((size_t)(r.dw + 2) * sizeof(int16_t), "FS row");
    if (!ctx->fs_curr || !ctx->fs_next) return false;
    memset(ctx->fs_curr, 0, (size_t)(r.dw + 2) * sizeof(int16_t));
    memset(ctx->fs_next, 0, (size_t)(r.dw + 2) * sizeof(int16_t));
    ctx->gray_level_fp = img_path_uses_linear_gray(path) ? kLinearGrayLevelFP : kGrayLevelFP;
    ctx->fs_output_level_fp = kUseED115OC1ScanCalibration ? kED115OC1OutputLevelFP : nullptr;
  }
  ctx->quantized = (uint8_t*)image_hot_malloc(r.dw, "quantized row");
  if (!ctx->quantized) return false;
  if (r.dw != sw || r.dh != sh) {
    r.rows[0] = (uint32_t*)image_hot_malloc((size_t)r.dw * sizeof(uint32_t), "resize row");
    r.rows[1] = (uint32_t*)image_hot_malloc((size_t)r.dw * sizeof(uint32_t), "resize row");
    r.output = (uint8_t*)image_hot_malloc(r.dw, "resize output");
    if (!r.rows[0] || !r.rows[1] || !r.output) return false;
    if (r.can_use_narrow()) {
      if (r.dh < sh) {
        r.sums32 = (uint32_t*)image_hot_malloc((size_t)r.dw * sizeof(uint32_t), "resize sums");
        if (r.sums32) memset(r.sums32, 0, (size_t)r.dw * sizeof(uint32_t));
      }
      if (r.dw != sw)
        r.xmap = (GrayResampler::Axis*)image_hot_malloc((size_t)r.dw * sizeof(GrayResampler::Axis), "resize weights");
      r.prepare();
    }
    if (!r.narrow && r.dh < sh) {
      r.sums = (uint64_t*)image_hot_malloc((size_t)r.dw * sizeof(uint64_t), "wide resize sums");
      if (!r.sums) return false;
      memset(r.sums, 0, (size_t)r.dw * sizeof(uint64_t));
    }
  }
  if (ctx->writer.dy) {
    // Optional: low-memory rendering can still write one column at a time.
    // Keep the tile in PSRAM so required decoder input rows retain SRAM priority.
    ctx->tile = (uint8_t*)ps_malloc((size_t)r.dw * ctx->tile_rows);
  }
  if (enhancement && *enhancement == ImageEnhancement::ThinLines) {
    ctx->table.storage = (uint8_t*)image_hot_malloc(
        TableImageEnhancement::storage_size(r.dw), "table enhancement rows");
    ctx->table.smooth_x = r.dw > r.sw;
    ctx->table.smooth_y = r.dh > r.sh;
    if (!ctx->table.storage) {
      *enhancement = ImageEnhancement::None;
      Serial.println("img: table enhancement skipped (out of memory)");
    }
  } else if (enhancement && *enhancement == ImageEnhancement::WhiteDocument &&
             full_source && DocumentImageContrast::fits(sw, sh)) {
    ctx->document.source = (uint8_t*)image_ps_malloc((size_t)sw * sh, "document gray source");
    // Keep the ordinary image visible and retry document detection on the next
    // decode if staging failed for lack of memory.
    if (!ctx->document.source) *enhancement = ImageEnhancement::None;
  }
  Serial.printf("img: resize path=%s weights=%u bytes\n",
                r.dw == sw && r.dh == sh ? "identity" : (r.narrow ? "exact32" : "wide64"),
                (unsigned)(r.xmap ? (size_t)r.dw * sizeof(GrayResampler::Axis) : 0));
  return true;
}

static void jpeg_flush_stripe(JpegDrawContext* ctx) {
  if (ctx->stripe_y < 0) return;
  for (int row = 0; row < ctx->stripe_h; ++row) {
    loading_ui_poll();
    push_decoded_row(ctx->draw, ctx->stripe_y + row,
                     ctx->stripe + (size_t)row * ctx->draw.resize.sw);
  }
  ctx->stripe_y = -1;
}

static int jpeg_draw(JPEGDRAW* pDraw) {
  loading_ui_poll();
  JpegDrawContext* ctx = static_cast<JpegDrawContext*>(pDraw->pUser);
  if (!ctx || !ctx->stripe) return 0;
  const uint32_t started = micros();
  const uint32_t overlay_before = loading_ui_overlay_ms();
  if (ctx->stripe_y >= 0 && ctx->stripe_y != pDraw->y) jpeg_flush_stripe(ctx);
  if (ctx->stripe_y < 0) {
    ctx->stripe_y = pDraw->y;
    ctx->stripe_h = min(pDraw->iHeight, ctx->draw.resize.sh - pDraw->y);
  }
  const int width = min(pDraw->iWidthUsed, ctx->draw.resize.sw - pDraw->x);
  const uint8_t* pixels = reinterpret_cast<const uint8_t*>(pDraw->pPixels);
  if (width > 0) {
    for (int row = 0; row < ctx->stripe_h; ++row)
      memcpy(ctx->stripe + (size_t)row * ctx->draw.resize.sw + pDraw->x,
             pixels + (size_t)row * pDraw->iWidth, (size_t)width);
  }
  if (pDraw->x + pDraw->iWidthUsed >= ctx->draw.resize.sw) jpeg_flush_stripe(ctx);
  const uint32_t elapsed = (uint32_t)(micros() - started);
  const uint32_t overlay_us = (loading_ui_overlay_ms() - overlay_before) * 1000U;
  ctx->callback_us += elapsed > overlay_us ? elapsed - overlay_us : 0;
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
  if (!ctx || !ctx->gray_line) return 0;
  const uint32_t started = micros();
  const uint32_t overlay_before = loading_ui_overlay_ms();
  if (!ctx->gray.convert(*pDraw, ctx->gray_line)) {
    // Alpha/format metadata can be completed during decode, after open().
    // Allocate the RGB565 fallback only when a row actually requires it.
    if (!ctx->line)
      ctx->line = (uint16_t*)image_hot_malloc(((size_t)pDraw->iWidth + 4) * sizeof(uint16_t), "PNG RGB row");
    if (!ctx->line) { ctx->allocation_failed = true; return 0; }
    ctx->png->getLineAsRGB565(pDraw, ctx->line, PNG_RGB565_LITTLE_ENDIAN, 0xFFFFFFFF);
    for (int x = 0; x < ctx->draw.resize.sw; ++x)
      ctx->gray_line[x] = ctx->gray.rgb565(ctx->line[x]);
  }
  push_decoded_row(ctx->draw, pDraw->y, ctx->gray_line);
  const uint32_t callback_us = (uint32_t)(micros() - started);
  const uint32_t overlay_us = (loading_ui_overlay_ms() - overlay_before) * 1000U;
  ctx->callback_us += callback_us > overlay_us ? callback_us - overlay_us : 0;
  return 1;
}
} // namespace

bool img_get_dimensions(const char* path, int* width, int* height) {
  if (width) *width = 0;
  if (height) *height = 0;
  if (!path || !path[0] || !width || !height) return false;

  FILE* file = fopen(path, "rb");
  if (!file) return false;
  uint8_t header[24] = {};
  const size_t read = fread(header, 1, sizeof(header), file);
  if (read >= sizeof(header) &&
      memcmp(header, "\x89PNG\r\n\x1a\n", 8) == 0 &&
      memcmp(header + 12, "IHDR", 4) == 0) {
    const uint32_t w = ((uint32_t)header[16] << 24) |
                       ((uint32_t)header[17] << 16) |
                       ((uint32_t)header[18] << 8) | header[19];
    const uint32_t h = ((uint32_t)header[20] << 24) |
                       ((uint32_t)header[21] << 16) |
                       ((uint32_t)header[22] << 8) | header[23];
    fclose(file);
    if (!w || !h || w > INT_MAX || h > INT_MAX) return false;
    *width = (int)w;
    *height = (int)h;
    return true;
  }

  if (read < 2 || header[0] != 0xff || header[1] != 0xd8) {
    fclose(file);
    return false;
  }
  if (fseek(file, 2, SEEK_SET) != 0) {
    fclose(file);
    return false;
  }
  bool ok = false;
  while (!ok) {
    int marker_prefix = fgetc(file);
    if (marker_prefix == EOF) break;
    if (marker_prefix != 0xff) continue;
    int marker = fgetc(file);
    while (marker == 0xff) marker = fgetc(file);
    if (marker == EOF || marker == 0xd9 || marker == 0xda) break;
    if (marker == 0x00 || marker == 0x01 ||
        (marker >= 0xd0 && marker <= 0xd7)) continue;
    const int hi = fgetc(file);
    const int lo = fgetc(file);
    if (hi == EOF || lo == EOF) break;
    const int length = (hi << 8) | lo;
    if (length < 2) break;
    const bool sof = (marker >= 0xc0 && marker <= 0xcf) &&
                     marker != 0xc4 && marker != 0xc8 && marker != 0xcc;
    if (sof) {
      const int precision = fgetc(file);
      const int h_hi = fgetc(file), h_lo = fgetc(file);
      const int w_hi = fgetc(file), w_lo = fgetc(file);
      (void)precision;
      if (h_hi == EOF || h_lo == EOF || w_hi == EOF || w_lo == EOF) break;
      *height = (h_hi << 8) | h_lo;
      *width = (w_hi << 8) | w_lo;
      ok = *width > 0 && *height > 0;
      break;
    }
    if (fseek(file, length - 2, SEEK_CUR) != 0) break;
  }
  fclose(file);
  if (!ok) *width = *height = 0;
  return ok;
}

static bool draw_jpeg_4bpp(FASTEPD& disp, const char* path, ImageEnhancement& enhancement) {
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

  image_release_rebuildable_cache();
  void* jpg_mem = image_hot_malloc(sizeof(JPEGDEC), "JPEG decoder");
  if (!jpg_mem) {
    g_last_image_error = JPEG_ERROR_MEMORY;
    Serial.println("img: jpeg alloc failed");
    fclose(f);
    return false;
  }
  JPEGDEC* jpg = new (jpg_mem) JPEGDEC();
  if (!jpg->open(f, (int)size, jpeg_close, jpeg_read, jpeg_seek, jpeg_draw)) {
    g_last_image_error = jpg->getLastError();
    Serial.printf("img: jpeg open failed err=%d\n", g_last_image_error);
    jpg->~JPEGDEC(); free(jpg);
    fclose(f);
    return false;
  }

  int iw = jpg->getWidth();
  int ih = jpg->getHeight();
  if (iw <= 0 || ih <= 0) {
    g_last_image_error = JPEG_INVALID_FILE;
    Serial.println("img: jpeg size invalid");
    jpg->close();
    jpg->~JPEGDEC(); free(jpg);
    return false;
  }

  RenderGeometry g;
  if (!compute_geometry(iw, ih, disp.width(), disp.height(),
                        disp.getRotation(), &g)) {
    g_last_image_error = JPEG_INVALID_PARAMETER;
    jpg->close();
    jpg->~JPEGDEC(); free(jpg);
    return false;
  }

  // JPEGDEC can discard high-frequency DCT coefficients at 1/2, 1/4 or 1/8
  // size. Pick the largest factor that still covers the exact target. This is
  // substantially faster than filtering every full-resolution source pixel.
  int decode_scale = 1;
  int decode_option = 0;
  if (jpg->getJPEGType() == JPEG_MODE_PROGRESSIVE) {
    decode_scale = 8; // JPEGDEC always emits progressive JPEGs at 1/8.
    decode_option = JPEG_SCALE_EIGHTH;
#ifndef IMG_LOG_SOURCE_HISTOGRAM
  } else if ((g.dst_w != g.rw || g.dst_h != g.rh) &&
             (enhancement != ImageEnhancement::WhiteDocument || !DocumentImageContrast::fits(iw, ih))) {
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
#endif
  }
  int diw = (iw + decode_scale - 1) / decode_scale;
  int dih = (ih + decode_scale - 1) / decode_scale;
  JpegDrawContext ctx = {};
  const bool resize_ready = resize_init(&ctx.draw, g, diw, dih, disp.currentBuffer(),
                                        path, &enhancement, decode_scale == 1);
  if (resize_ready)
    ctx.stripe = (uint8_t*)image_hot_malloc((size_t)diw * 16, "JPEG MCU strip");
  if (!resize_ready || !ctx.stripe) {
    g_last_image_error = JPEG_ERROR_MEMORY;
    resize_free(&ctx.draw); free(ctx.stripe);
    jpg->close(); jpg->~JPEGDEC(); free(jpg);
    return false;
  }
  jpg->setUserPointer(&ctx);

  jpg->setPixelType(EIGHT_BIT_GRAYSCALE);
  Serial.printf("img: jpeg start %dx%d type=%s scale=1/%d path=%s\n",
                iw, ih, jpg->getJPEGType() == JPEG_MODE_PROGRESSIVE ? "progressive" : "baseline",
                decode_scale, path);
  uint32_t decode_t0 = millis();
  const uint32_t decode_overlay_t0 = loading_ui_overlay_ms();
  int rc = jpg->decode(0, 0, decode_option);
  jpeg_flush_stripe(&ctx);
  if (rc != 0) ctx.callback_us += finish_document_image(ctx.draw);
  uint32_t decode_ms = millis() - decode_t0 - (loading_ui_overlay_ms() - decode_overlay_t0);
#ifdef IMG_LOG_SOURCE_HISTOGRAM
  if (rc != 0 && ctx.draw.resize.next_y == ctx.draw.resize.dh)
    log_source_histogram(ctx.draw, iw, ih, path);
#endif
  resize_free(&ctx.draw);
  free(ctx.stripe);
  if (rc == 0 || ctx.draw.resize.next_y != ctx.draw.resize.dh) {
    g_last_image_error = jpg->getLastError();
    if (g_last_image_error == JPEG_SUCCESS) g_last_image_error = JPEG_INVALID_FILE;
    Serial.printf("img: decode fail rc=%d err=%d w=%d h=%d bpp=%d\n",
                  rc, g_last_image_error, iw, ih, jpg->getBpp());
    jpg->close();
    jpg->~JPEGDEC(); free(jpg);
    return false;
  }

  g_last_render_rect = logical_to_native_rect(g);
  Serial.printf("img: jpeg %dx%d scale=1/%d dst=%dx%d decode=%ums pixels=%ums\n",
                iw, ih, decode_scale, g.dst_w, g.dst_h,
                (unsigned)decode_ms, (unsigned)(ctx.callback_us / 1000));
  jpg->close();
  jpg->~JPEGDEC(); free(jpg);
  return true;
}

static bool draw_png_4bpp(FASTEPD& disp, const char* path, ImageEnhancement& enhancement) {
  g_last_render_rect.valid = false;
  g_last_image_error = PNG_SUCCESS;
  if (!path || !path[0]) {
    g_last_image_error = PNG_INVALID_FILE;
    Serial.println("img: invalid path");
    return false;
  }

  init_gray_lut();

  // Prefer internal RAM for the hot inflate dictionary when headroom permits.
  image_release_rebuildable_cache();
  void* png_mem = image_hot_malloc(sizeof(PNG), "PNG decoder");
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

  png->setBuffer(nullptr);
  PngDrawContext ctx = {};
  ctx.png = png;
  ctx.gray.init();
  const bool resize_ready = resize_init(&ctx.draw, g, iw, ih, disp.currentBuffer(),
                                        path, &enhancement, true);
  if (resize_ready)
    ctx.gray_line = (uint8_t*)image_hot_malloc((size_t)iw, "PNG gray row");
  if (!resize_ready || !ctx.gray_line) {
    g_last_image_error = PNG_MEM_ERROR;
    resize_free(&ctx.draw); free(ctx.line); free(ctx.gray_line);
    png->close(); png->~PNG(); free(png);
    return false;
  }

  uint32_t decode_t0 = millis();
  const uint32_t decode_overlay_t0 = loading_ui_overlay_ms();
  int rc = png->decode(&ctx, PNG_FAST_PALETTE); // no CRC; fast RGB565 palette
  if (ctx.allocation_failed) rc = PNG_MEM_ERROR;
  if (rc == PNG_SUCCESS) ctx.callback_us += finish_document_image(ctx.draw);
  if (rc == PNG_SUCCESS && ctx.draw.resize.next_y != ctx.draw.resize.dh)
    rc = PNG_INVALID_FILE;
  uint32_t decode_ms = millis() - decode_t0 - (loading_ui_overlay_ms() - decode_overlay_t0);
  if (rc != PNG_SUCCESS) {
    g_last_image_error = ctx.allocation_failed ? PNG_MEM_ERROR : png->getLastError();
    if (g_last_image_error == PNG_SUCCESS) g_last_image_error = rc;
    Serial.printf("img: png decode error %d err=%d\n", rc, png->getLastError());
  }
#ifdef IMG_LOG_SOURCE_HISTOGRAM
  else log_source_histogram(ctx.draw, iw, ih, path);
#endif

  resize_free(&ctx.draw); free(ctx.line); free(ctx.gray_line);
  png->close();
  png->~PNG();
  free(png);
  if (rc == PNG_SUCCESS) {
    g_last_render_rect = logical_to_native_rect(g);
    Serial.printf("img: png %dx%d dst=%dx%d decode=%ums pixels=%ums\n",
                  iw, ih, g.dst_w, g.dst_h, (unsigned)decode_ms,
                  (unsigned)(ctx.callback_us / 1000));
  }
  return rc == PNG_SUCCESS;
}

bool img_draw_jpeg_4bpp_from_sd(FASTEPD& disp, const char* path) {
  auto enhancement = ImageEnhancement::None;
  return draw_jpeg_4bpp(disp, path, enhancement);
}

bool img_draw_png_4bpp_from_sd(FASTEPD& disp, const char* path) {
  auto enhancement = ImageEnhancement::None;
  return draw_png_4bpp(disp, path, enhancement);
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
// Version 11 resizes continuous gray before final quantization/dithering.
static const uint16_t TMP_VERSION = 11;
static const uint32_t TMP_FLAG_NATIVE_RECT = 1U;
static const uint32_t TMP_FLAG_LINEAR_GRAY = 2U;
static const uint32_t TMP_FLAG_FULLSCREEN = 4U;
static const uint32_t TMP_FLAG_FS_DITHER = 8U;
static const uint32_t TMP_FLAG_TABLE_ENHANCEMENT = 16U;
static const uint32_t TMP_FLAG_DOCUMENT_AUTO_ROWS = 32U;
static const uint32_t TMP_FLAG_DOCUMENT_AUTO_2D = 64U;
static const uint32_t TMP_FLAG_WHITE_DOCUMENT_ONLY = 128U;
static const uint32_t TMP_FLAG_KNOWN = TMP_FLAG_NATIVE_RECT | TMP_FLAG_LINEAR_GRAY |
    TMP_FLAG_FULLSCREEN | TMP_FLAG_FS_DITHER | TMP_FLAG_TABLE_ENHANCEMENT |
    TMP_FLAG_DOCUMENT_AUTO_ROWS | TMP_FLAG_DOCUMENT_AUTO_2D | TMP_FLAG_WHITE_DOCUMENT_ONLY;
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

// Composed pages own compact snapshots. The single-image reader may explicitly
// lend its stable framebuffer until batch_end, after the physical refresh.
struct PendingImageCache {
    PendingImageCache* next;
    TmpHdr header;
    char path[512];
    const uint8_t* pixels;
    int native_w;
    NativeRect rect;
    bool owns_pixels;
};
static constexpr size_t IMAGE_CACHE_QUEUE_LIMIT = 512 * 1024;
static unsigned g_cache_batch_depth = 0;
static PendingImageCache* g_pending_cache_head = nullptr;
static PendingImageCache* g_pending_cache_tail = nullptr;
static const uint8_t* g_cache_stable_framebuffer = nullptr;
static size_t g_pending_cache_bytes = 0;

static bool save_image_cache(const char* path, const TmpHdr& hdr,
                             const uint8_t* pixels, int native_w,
                             const NativeRect& rect) {
    char dir[512];
    strncpy(dir, path, sizeof(dir) - 1); dir[sizeof(dir) - 1] = 0;
    char* slash = strrchr(dir, '/');
    if (slash) { *slash = 0; if (!mkdir_p(dir)) return false; }
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    setvbuf(file, nullptr, _IONBF, 0);
    alignas(4) uint8_t block[TMP_DATA_OFFSET] = {};
    memcpy(block, &hdr, sizeof(hdr));
    bool ok = fwrite(block, 1, sizeof(block), file) == sizeof(block) &&
              write_native_rect(file, pixels, native_w, rect);
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        // Never leave a valid-looking header around a partial payload.
        remove(path);
        Serial.printf("img: cache write failed %s\n", path);
    }
    return ok;
}

static bool queue_image_cache(const char* path, const TmpHdr& hdr,
                              const uint8_t* screen, int native_w,
                              const NativeRect& rect) {
    if (!g_cache_batch_depth) return false;
    const bool borrow = g_cache_batch_depth == 1 &&
        screen == g_cache_stable_framebuffer && !g_pending_cache_head;
    const size_t cost = sizeof(PendingImageCache) + (borrow ? 0 : (size_t)hdr.payload_size);
    // Fall back to the existing synchronous writer before exceeding the
    // budget, rather than accumulating a whole gallery page in PSRAM.
    if (cost > IMAGE_CACHE_QUEUE_LIMIT - g_pending_cache_bytes) return false;
    PendingImageCache* item = (PendingImageCache*)ps_malloc(sizeof(PendingImageCache));
    if (!item) return false;
    uint8_t* snapshot = borrow ? nullptr : (uint8_t*)ps_malloc(hdr.payload_size);
    if (!borrow && !snapshot) { free(item); return false; }
    item->pixels = borrow ? screen : snapshot;
    item->owns_pixels = !borrow;
    item->native_w = borrow ? native_w : hdr.w;
    item->rect = borrow ? rect : NativeRect{0, 0, hdr.w, hdr.h, true};
    item->header = hdr;
    strncpy(item->path, path, sizeof(item->path) - 1);
    item->path[sizeof(item->path) - 1] = 0;
    item->next = nullptr;
    const size_t pitch = (native_w + 1) / 2;
    if (!borrow && rect.x == 0 && rect.w == native_w) {
        memcpy(snapshot, screen + rect.y * pitch, hdr.payload_size);
    } else if (!borrow) {
        for (int y = 0; y < rect.h; ++y)
            pack_native_row(snapshot + (size_t)y * hdr.row_bytes,
                            screen + (rect.y + y) * pitch, rect.x, rect.w);
    }
    if (g_pending_cache_tail) g_pending_cache_tail->next = item;
    else g_pending_cache_head = item;
    g_pending_cache_tail = item;
    g_pending_cache_bytes += cost;
    return true;
}

void img_cache_batch_begin(const uint8_t* stable_framebuffer) {
    if (!g_cache_batch_depth) g_cache_stable_framebuffer = stable_framebuffer;
    ++g_cache_batch_depth;
}

void img_cache_batch_end() {
    if (!g_cache_batch_depth || --g_cache_batch_depth) return;
    while (g_pending_cache_head) {
        PendingImageCache* item = g_pending_cache_head;
        g_pending_cache_head = item->next;
        if (!g_pending_cache_head) g_pending_cache_tail = nullptr;
        const uint32_t started = millis();
        const bool ok = save_image_cache(item->path, item->header, item->pixels,
                                          item->native_w, item->rect);
        Serial.printf("img: deferred cache write=%ums status=%s\n",
                      (unsigned)(millis() - started), ok ? "ok" : "failed");
        g_pending_cache_bytes -= sizeof(PendingImageCache) +
            (item->owns_pixels ? item->header.payload_size : 0);
        if (item->owns_pixels) free((void*)item->pixels);
        free(item);
    }
    g_cache_stable_framebuffer = nullptr;
}

// ── 通用缓存显示实现（JPG/PNG 共用�?──
// render_fn 返回 true=渲染成功
static bool show_cached_impl(FASTEPD& disp, const char* img_path,
                             bool (*render_fn)(FASTEPD&, const char*, ImageEnhancement&),
                             ImageEnhancement enhancement) {
    if (!img_path || !img_path[0]) return false;
#ifdef IMG_LOG_SOURCE_HISTOGRAM
    // Decode every debug sample without reusing or replacing a production raster.
    return render_fn(disp, img_path, enhancement);
#endif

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
        (img_path_uses_fs_dither(img_path) ? TMP_FLAG_FS_DITHER : 0U) |
        (enhancement == ImageEnhancement::WhiteDocument ? TMP_FLAG_WHITE_DOCUMENT_ONLY : 0U);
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
    uint32_t t1 = millis();
    const uint32_t render_overlay_t0 = loading_ui_overlay_ms();
    // Embedded thumbnails are part of a larger page already being composed;
    // their outer page shows its loading overlay BEFORE composing any pixels.
    // A full image can show it here, after a cache miss but before decoding.
    // This needs no extra framebuffer snapshot and works under memory pressure.
    if (!g_target_rect_enabled && have_source_stat)
        loading_ui_promote(LOADING_UI_IMAGE_CACHE, img_path);
    auto applied = enhancement;
    if (!render_fn(disp, img_path, applied)) {
        if (g_last_image_error <= 0) g_last_image_error = 1;
        if (have_source_stat)
            store_failure_marker(img_path, source_st, g_last_image_error);
        return false;
    }
    const uint32_t t_overlay = loading_ui_overlay_ms() - render_overlay_t0;
    uint32_t t_render = millis() - t1 - t_overlay;

    // ── 3. 写缓�?──
    uint32_t t2 = millis();
    const NativeRect rect = g_last_render_rect;
    bool rect_ok = rect.valid && rect.x >= 0 && rect.y >= 0 &&
                   rect.x + rect.w <= native_w && rect.y + rect.h <= native_h;
    bool deferred = false;
    if (rect_ok && have_source_stat && applied == enhancement) {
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
        deferred = queue_image_cache(cpath, hdr, scr, native_w, rect);
        if (!deferred) save_image_cache(cpath, hdr, scr, native_w, rect);
    }
    const uint32_t cache_ms = millis() - t2;
    const uint32_t t_write = deferred ? 0 : cache_ms;
    if (deferred) Serial.printf("img: cache queued %s=%ums bytes=%u queue=%u\n",
                               g_pending_cache_tail->owns_pixels ? "snapshot" : "borrowed",
                               (unsigned)cache_ms, (unsigned)((rect.w + 1) / 2 * rect.h),
                               (unsigned)g_pending_cache_bytes);

    Serial.printf("img: render=%ums write=%ums total=%ums cache=%dx%d rot=%d gray=%s dither=%s loading=%ums deferred=%d\n",
                  (unsigned)t_render, (unsigned)t_write,
                  (unsigned)(millis() - t0),
                  rect_ok ? rect.w : 0, rect_ok ? rect.h : 0, g_img_rotation,
                  linear_gray ? "linear" : "nonlinear",
                  img_path_uses_fs_dither(img_path) ? "FS" : "off",
                  (unsigned)t_overlay, deferred ? 1 : 0);
    return true;
}

bool img_show_jpg_cached(FASTEPD& disp, const char* jpg_path, bool auto_white_document) {
    loading_ui_begin();
    const bool ok = show_cached_impl(disp, jpg_path, draw_jpeg_4bpp,
        auto_white_document ? ImageEnhancement::WhiteDocument : ImageEnhancement::None);
    loading_ui_end();
    return ok;
}

bool img_show_png_cached(FASTEPD& disp, const char* png_path, bool auto_white_document) {
    loading_ui_begin();
    const bool ok = show_cached_impl(disp, png_path, draw_png_4bpp,
        auto_white_document ? ImageEnhancement::WhiteDocument : ImageEnhancement::None);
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

// Cover composition owns its geometry and restores every image-viewer option.
bool img_draw_cover(FASTEPD& disp,const char* path,bool png,int x,int y,int width,int height,bool fs,bool linear,int mask_paint,bool thin_lines){
 const int rotation=g_img_rotation,tx=g_target_x,ty=g_target_y,tw=g_target_w,th=g_target_h;
 const bool target=g_target_rect_enabled,exact=g_cover_exact,dither=g_floyd_steinberg,gray=g_force_linear_gray;
 const int previous_paint = g_cover_mask_paint;
 g_cover_exact=true;g_cover_mask_paint=mask_paint;g_img_rotation=0;g_floyd_steinberg=fs;g_force_linear_gray=linear;
 img_set_target_rect(x,y,width,height);
 const auto requested=thin_lines?ImageEnhancement::ThinLines:ImageEnhancement::None;
 auto applied=requested;
 const bool ok=png?draw_png_4bpp(disp,path,applied):draw_jpeg_4bpp(disp,path,applied);
 g_cover_exact=exact;g_cover_mask_paint=previous_paint;g_img_rotation=rotation;g_floyd_steinberg=dither;g_force_linear_gray=gray;
 g_target_rect_enabled=target;g_target_x=tx;g_target_y=ty;g_target_w=tw;g_target_h=th;
 return ok&&applied==requested;
}
