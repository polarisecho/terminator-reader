#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include "gray_resampler.h"
#include "image_pixels.h"
#include "png_gray.h"

using std::min;
using std::max;
enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4 };
struct Allocation { size_t bytes; bool internal; };
static std::map<void*, Allocation> allocations;
static std::vector<void*> glyphs;
static size_t internal_free = 256 * 1024, psram_free = 8 * 1024 * 1024;
static int fail_after = -1;
static bool fragmented = false;
static size_t heap_caps_get_free_size(uint32_t caps) {
  return caps & MALLOC_CAP_INTERNAL ? internal_free : psram_free;
}
static void* allocate(size_t size, bool internal) {
  if (fail_after == 0) return nullptr;
  if (fail_after > 0) --fail_after;
  if (internal && fragmented) return nullptr;
  size_t& available = internal ? internal_free : psram_free;
  if (size > available) return nullptr;
  void* p = std::malloc(size);
  assert(p); allocations[p] = {size, internal}; available -= size;
  return p;
}
static void* heap_caps_malloc(size_t size, uint32_t caps) {
  return allocate(size, caps & MALLOC_CAP_INTERNAL);
}
static void* ps_malloc(size_t size) { return allocate(size, false); }
static void test_free(void* p) {
  if (!p) return;
  auto it = allocations.find(p); assert(it != allocations.end());
  (it->second.internal ? internal_free : psram_free) += it->second.bytes;
  allocations.erase(it); std::free(p);
}
#define free test_free
static void utf8font_trim_glyph_cache() {
  for (void* p : glyphs) test_free(p);
  glyphs.clear();
}
struct SerialMock {
  template<typename... T> void printf(const char*, T...) {}
  void println(const char*) {}
} Serial;
static uint32_t micros() { static uint32_t tick; return ++tick; }
static void loading_ui_poll() {}
static uint32_t loading_ui_overlay_ms() { return 0; }
static uint8_t kGrayLUT[256], kFSQuantizer[3841];
static int16_t kLinearGrayLevelFP[256], kGrayLevelFP[256];
static const int16_t kED115OC1OutputLevelFP[] = {
  0,64,192,320,352,512,672,736,2048,2176,2304,2720,3040,3584,3776,3840
};
static const bool kUseED115OC1ScanCalibration = true;
static bool g_cover_exact = false;
static int g_cover_mask_paint = -2;
static bool fs_enabled = true;
static bool img_path_uses_fs_dither(const char*) { return fs_enabled; }
static bool img_path_uses_linear_gray(const char*) { return true; }
static const uint8_t* gray_lut_for_path(const char*) { return kGrayLUT; }
static void init_gray_lut() {
  for (int i = 0; i < 256; ++i) {
    kGrayLUT[i] = i >> 4;
    kLinearGrayLevelFP[i] = kGrayLevelFP[i] = (i * 3840 + 127) / 255;
  }
  image_build_quantizer(kED115OC1OutputLevelFP, kFSQuantizer);
}

// Actual allocation, resize setup/cleanup, pixel output and PNG callback.
// Hardware heaps and loading UI are the only mocked services.
#include "image_memory_under_test.inc"
#include "image_memory_fixtures.inc"

static void reset(size_t sram = 256 * 1024) {
  assert(allocations.empty()); assert(glyphs.empty());
  internal_free = sram; psram_free = 8 * 1024 * 1024;
  fail_after = -1; fragmented = false;
}
static RenderGeometry geometry(int w, int h) {
  RenderGeometry g{}; g.scr_w = g.scr_h = 96; g.dst_w = w; g.dst_h = h;
  return g;
}
static bool render(std::vector<uint8_t>& screen, bool expect_fs_internal) {
  ResizeDrawContext ctx{};
  bool ok = resize_init(&ctx, geometry(33, 29), 65, 63, screen.data(), "test.png");
  if (ok) {
    assert(allocations.at(ctx.fs_curr).internal == expect_fs_internal);
    assert(allocations.at(ctx.fs_next).internal == expect_fs_internal);
    uint8_t row[65];
    for (int y = 0; y < 63; ++y) {
      for (int x = 0; x < 65; ++x) row[x] = uint8_t(x * 73 + y * 19);
      ctx.resize.push(y, row);
    }
    assert(ctx.resize.next_y == 29);
  }
  resize_free(&ctx); assert(allocations.empty());
  return ok;
}
static void allocation_checks() {
  reset();
  glyphs.push_back(heap_caps_malloc(4096, MALLOC_CAP_INTERNAL));
  glyphs.push_back(ps_malloc(512 * 1024));
  image_release_rebuildable_cache();
  assert(allocations.empty() && internal_free == 256 * 1024 && psram_free == 8 * 1024 * 1024);
  std::vector<uint8_t> expected(96 * 96 / 2, 0xff);
  assert(render(expected, true));
  // Enough spare SRAM for exactly the two FS rows, but not the weight table.
  reset(64 * 1024 + 2 * (33 + 2) * sizeof(int16_t) + 1);
  auto actual = std::vector<uint8_t>(expected.size(), 0xff);
  assert(render(actual, true)); assert(actual == expected);
  reset(); fragmented = true;
  std::fill(actual.begin(), actual.end(), 0xff);
  assert(render(actual, false)); assert(actual == expected);
  for (int failure = 0; failure < 16; ++failure) {
    reset(); fail_after = failure;
    std::fill(actual.begin(), actual.end(), 0xff);
    if (render(actual, true)) assert(actual == expected);
  }
  // Optional rotation tile may be unavailable without breaking rendering.
  reset(64 * 1024); fail_after = 8; ResizeDrawContext ctx{};
  auto g = geometry(33, 29); g.rotation = 90;
  assert(resize_init(&ctx, g, 65, 63, actual.data(), "test.png"));
  assert(!ctx.tile);
  uint8_t row[65]; memset(row, 117, sizeof(row));
  for (int y = 0; y < 63; ++y) ctx.resize.push(y, row);
  assert(ctx.resize.next_y == 29);
  resize_free(&ctx); assert(allocations.empty());
}
static void png_checks(uint8_t* bytes, int size, bool fallback, bool fail) {
  reset();
  PNG png{};
  assert(png.openRAM(bytes, size, png_draw) == PNG_SUCCESS);
  PngDrawContext ctx{}; ctx.png = &png; ctx.gray.init();
  std::vector<uint8_t> screen(96 * 96 / 2, 0xff);
  assert(resize_init(&ctx.draw, geometry(17, 3), 17, 3, screen.data(), "test.png"));
  ctx.gray_line = (uint8_t*)image_hot_malloc(17, "PNG gray row");
  assert(!ctx.line);
  const size_t before = allocations.size();
  if (fail) fail_after = 0;
  const int rc = png.decode(&ctx, PNG_FAST_PALETTE);
  if (fail && fallback) {
    assert(rc == PNG_QUIT_EARLY && ctx.allocation_failed && !ctx.line);
    assert(ctx.draw.resize.next_y == 0);
  } else {
    assert(rc == PNG_SUCCESS && !ctx.allocation_failed && ctx.draw.resize.next_y == 3);
    assert((ctx.line != nullptr) == fallback);
    assert(allocations.size() == before + (fallback ? 1 : 0));
  }
  resize_free(&ctx.draw); test_free(ctx.gray_line); test_free(ctx.line);
  png.close(); assert(allocations.empty());
}
int main() {
  allocation_checks();
  for (bool fail : {false, true}) {
    png_checks(rgb_png, sizeof(rgb_png), false, fail);
    png_checks(rgba_png, sizeof(rgba_png), true, fail);
  }
  puts("memory: glyph reclamation, FS SRAM priority, fragmented/OOM heaps, identical fallback pixels and lazy PNG RGB allocation passed");
}
