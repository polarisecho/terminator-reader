#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include "gray_resampler.h"
#include "document_image_contrast.h"
#include "image_pixels.h"
#include "png_gray.h"
#include "table_image_enhancement.h"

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
static uint8_t kDocumentGrayLUT[256];
static int16_t kDocumentGrayLevelFP[256];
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
  for (int i = 0; i < 256; ++i) {
    kDocumentGrayLevelFP[i] = kLinearGrayLevelFP[DocumentImageContrast::ink_gray(i)];
    kDocumentGrayLUT[i] = kFSQuantizer[kDocumentGrayLevelFP[i]];
  }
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

static std::vector<uint8_t> render_table(const std::vector<uint8_t>& pixels,
                                        int sw, int sh, int dw, int dh,
                                        bool enhance, bool fail_table = false,
                                        bool already_enhanced = false) {
  reset();
  if (fail_table) fail_after = 1; // The ordinary quantized row succeeds.
  ResizeDrawContext ctx{};
  std::vector<uint8_t> screen(96 * 96 / 2, 0xff);
  auto applied = enhance || already_enhanced ? ImageEnhancement::ThinLines : ImageEnhancement::None;
  assert(resize_init(&ctx, geometry(dw, dh), sw, sh, screen.data(), "table.png", &applied));
  assert((applied == ImageEnhancement::ThinLines) == ((enhance || already_enhanced) && !fail_table));
  if (already_enhanced) {
    assert(dw == sw && dh == sh);
    for (int y = 0; y < dh; ++y) quantize_row(&ctx, y, pixels.data() + y * dw);
  } else {
    for (int y = 0; y < sh; ++y) push_decoded_row(ctx, y, pixels.data() + y * sw);
    assert(ctx.resize.next_y == dh);
#ifdef IMG_LOG_SOURCE_HISTOGRAM
    uint32_t expected[256] = {};
    for (uint8_t gray : pixels) ++expected[gray];
    assert(!memcmp(expected, ctx.source_histogram, sizeof(expected)));
#endif
  }
  resize_free(&ctx);
  assert(allocations.empty());
  return screen;
}

static void table_checks() {
  constexpr int size = 13;
  const auto render = [](const std::vector<uint8_t>& pixels, bool enabled) {
    return render_table(pixels, size, size, size, size, enabled, false, !enabled);
  };
  for (bool use_fs : {false, true}) {
    fs_enabled = use_fs;
    for (bool vertical : {false, true}) {
      for (int thickness : {1, 2, 3, 4}) {
        std::vector<uint8_t> original(size * size, 250), expected = original;
        const int growth = thickness <= 2 ? 1 : 0;
        for (int offset = -growth; offset < thickness + growth; ++offset) {
          for (int along = 0; along < size; ++along) {
            const int across = 5 + offset;
            const int index = vertical ? along * size + across : across * size + along;
            const bool is_core = offset >= 0 && offset < thickness;
            expected[index] = is_core && growth ? 0 : 102;
            if (is_core) original[index] = 102;
          }
        }
        assert(render(original, true) == render(expected, false));
      }
    }
    // A crossing keeps its center and its arms grow symmetrically.
    std::vector<uint8_t> cross(size * size, 250), expected = cross;
    for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
      if (std::abs(x - 6) <= 1 || std::abs(y - 6) <= 1) expected[y * size + x] = 74;
      if (x == 6 || y == 6) {
        cross[y * size + x] = 74;
        if (x != 6 || y != 6) expected[y * size + x] = 0;
      }
    }
    assert(render(cross, true) == render(expected, false));
    // A two-source-row line shrinks to one output row, then grows to three.
    std::vector<uint8_t> source(size * 2 * size, 250);
    std::fill_n(source.begin() + 12 * size, 2 * size, 102);
    expected.assign(size * size, 250);
    std::fill_n(expected.begin() + 5 * size, 3 * size, 102);
    std::fill_n(expected.begin() + 6 * size, size, 0);
    assert(render_table(source, size, 2 * size, size, size, true) == render(expected, false));
  }
  fs_enabled = false;
  std::vector<uint8_t> dot(size * size, 246), expected = dot;
  const int center = 6 * size + 6;
  dot[center] = 198; // Exactly 48 levels of local contrast.
  for (int index : {center, center - 1, center + 1, center - size, center + size})
    expected[index] = dot[center];
  expected[center] = 0;
  assert(render(dot, true) == render(expected, false));
  assert(render_table(dot, size, size, size, size, true, true) == render(dot, false));
  dot[center] = 199;
  assert(render(dot, true) == render(dot, false));

  std::vector<uint8_t> diagonal(size * size, 250);
  expected = diagonal;
  for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
    if (std::abs(x - y) <= 1) expected[y * size + x] = 86;
    if (x == y) {
      diagonal[y * size + x] = 86;
      if (x > 0 && x + 1 < size) expected[y * size + x] = 0;
    }
  }
  assert(render(diagonal, true) == render(expected, false));

  std::vector<uint8_t> arc(size * size, 250);
  for (int x = 1; x < size - 1; ++x) {
    const int distance = x - 6;
    const int y = 3 + distance * distance / 8;
    arc[y * size + x] = 86;
  }
  const auto arc_output = render(arc, true);
  const auto gray_at = [&](int x, int y) {
    const uint8_t packed = arc_output[y * 48 + x / 2];
    return (packed >> (x % 2 ? 0 : 4)) & 0x0f;
  };
  assert(gray_at(6, 2) == 5 && gray_at(6, 4) == 5);
  assert(gray_at(1, 6) == 0 && gray_at(2, 6) == 5);
  assert(gray_at(6, 1) == 15 && gray_at(6, 5) == 15);

  // Small images still flush every pending scanline, including the last one.
  const std::vector<uint8_t> tiny = {240, 80, 240};
  const std::vector<uint8_t> thick = {80, 0, 80};
  assert(render_table(tiny, 1, 3, 1, 3, true) == render_table(thick, 1, 3, 1, 3, false));
  fs_enabled = true;
}

static void fs_black_core_check() {
  const uint8_t gray[] = {255, 0, 255};
  for (bool enhance : {false, true}) {
    reset();
    ResizeDrawContext ctx{};
    std::vector<uint8_t> screen(96 * 96 / 2, 0xff);
    auto mode = enhance ? ImageEnhancement::ThinLines : ImageEnhancement::None;
    assert(resize_init(&ctx, geometry(3, 1), 3, 1, screen.data(), "table.png", &mode));
    ctx.fs_curr[2] = 120; // Incoming error from light pixels can lift a black sample.
    quantize_row(&ctx, 0, gray);
    assert(((screen[0] & 0x0f) == 0) == enhance);
    if (enhance) assert(ctx.fs_curr[1] == 0 && ctx.fs_curr[2] == 0 && ctx.fs_curr[3] == 0);
    resize_free(&ctx);
  }
}

static void document_checks() {
  constexpr int width = 40, height = 32;
  std::vector<uint8_t> text(width * height, 254), silhouette = text, diagram = text;
  for (int y : {8, 9, 22, 23}) std::fill_n(diagram.begin() + y * width + 5, 30, 110);
  for (int y = 0; y < height; ++y) {
    for (int x : {3, 12, 24, 37}) text[y * width + x] = 110;
    text[y * width + 5] = 176; // Pale ink adjacent to white paper.
    if (y >= 10 && y < 16) std::fill_n(silhouette.begin() + y * width + 10, 20, 110);
  }
  for (bool use_fs : {false, true}) {
    fs_enabled = use_fs;
    for (const auto* pixels : {&silhouette, &text, &diagram}) {
      reset();
      ResizeDrawContext ctx{};
      std::vector<uint8_t> screen(96 * 96 / 2, 0xff);
      auto mode = ImageEnhancement::WhiteDocument;
      assert(resize_init(&ctx, geometry(width, height), width, height, screen.data(),
                         "book.png", &mode, true));
      assert(ctx.document.source && mode == ImageEnhancement::WhiteDocument);
      for (int y = 0; y < height; ++y) push_decoded_row(ctx, y, pixels->data() + y * width);
      assert(ctx.resize.next_y == 0);
      finish_document_image(ctx);
      const bool paper = pixels != &silhouette;
      assert(ctx.resize.next_y == height && ctx.document_contrast == paper);
      assert(!ctx.table.storage);
      if (pixels == &text) {
        const uint8_t two = screen[(width - 1) / 2];
        assert(two == 0xff);
        assert((screen[1] & 15) == 0); // The original ink is pinned to black.
        assert((screen[1] >> 4) == 15); // No geometric growth into the adjacent paper.
        assert((screen[2] & 15) < 10); // The lighter stroke is deepened continuously.
      }
      resize_free(&ctx);
      if (!paper) {
        const auto baseline = render_table(*pixels, width, height, width, height, false);
        assert(screen == baseline);
      }
    }
  }
  reset();
  ResizeDrawContext fallback{};
  std::vector<uint8_t> screen(96 * 96 / 2, 0xff);
  auto mode = ImageEnhancement::WhiteDocument;
  fail_after = 3; // FS rows and the quantized row succeed.
  assert(resize_init(&fallback, geometry(width, height), width, height, screen.data(),
                     "book.png", &mode, true));
  assert(mode == ImageEnhancement::None && !fallback.table.storage && !fallback.document.source);
  resize_free(&fallback);
  assert(allocations.empty());
}

static void shoulder_checks() {
  const auto check = [](const std::vector<uint8_t>& profile,
                        const std::vector<uint8_t>& expected, bool smooth,
                        bool require_continuity = false) {
    for (bool vertical : {false, true}) {
      const int size = int(profile.size());
      std::vector<uint8_t> input(size * size);
      for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x)
        input[y * size + x] = profile[vertical ? y : x];
      TableImageEnhancement effect;
      std::vector<uint8_t> storage(effect.storage_size(size));
      effect.storage = storage.data();
      effect.smooth_x = smooth && !vertical;
      effect.smooth_y = smooth && vertical;
      int next_row = 0;
      for (int y = 0; y < size; ++y)
        effect.push(y, size, size, input.data() + y * size, [&](int line, const uint8_t* pixels) {
          assert(line == next_row++);
          for (int x = 0; x < size; ++x) {
            const int across = vertical ? line : x;
            const int along = vertical ? x : line;
            const bool edge = along == 0 || along + 1 == size;
            assert(pixels[x] == (require_continuity && edge ? profile : expected)[across]);
          }
        });
      assert(next_row == size);
    }
  };
  // Profile measured on the enlarged center divider of the EPUB table.
  const std::vector<uint8_t> divider = {241, 205, 125, 45, 86, 167, 242};
  check(divider, divider, false);
  check(divider, {241, 205, 45, 0, 45, 167, 242}, true);
  check({210, 105, 60, 61, 102, 213}, {210, 60, 0, 0, 61, 213}, true);
  const std::vector<uint8_t> wide = {255, 105, 60, 60, 60, 102, 255};
  check(wide, {255, 105, 60, 0, 60, 102, 255}, true, true);
  const std::vector<uint8_t> low_contrast = {150, 121, 80, 121, 150};
  check(low_contrast, low_contrast, true);
  const std::vector<uint8_t> soft = {242, 182, 87, 60, 89, 190, 244};
  check(soft, soft, false);
  check(soft, {242, 182, 87, 0, 89, 190, 244}, true, true);
}

int main() {
  allocation_checks();
  for (bool fail : {false, true}) {
    png_checks(rgb_png, sizeof(rgb_png), false, fail);
    png_checks(rgba_png, sizeof(rgba_png), true, fail);
  }
  table_checks();
  fs_black_core_check();
  document_checks();
  shoulder_checks();
  puts("memory: heap fallbacks, PNG allocation and table enhancement with/without FS passed");
}
