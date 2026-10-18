#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include "loading_ui.h"
using std::min;
using std::max;
static uint32_t clock_ms;
static bool led;
static int fail_after = -1;
static std::set<void*> allocations;
static uint32_t millis() { return clock_ms; }
static void* ps_malloc(size_t size) {
  if (fail_after == 0) return nullptr;
  if (fail_after > 0) --fail_after;
  void* p = std::malloc(size); if (p) allocations.insert(p); return p;
}
static void test_free(void* p) { allocations.erase(p); std::free(p); }
#define free test_free
#define LED_ON (led = true)
#define LED_OFF (led = false)
struct SerialMock {
  template<typename... T> void printf(const char*, T...) {}
  void println(const char*) {}
} Serial;
enum { BB_MODE_1BPP, BB_MODE_4BPP, BBEP_BLACK, BBEP_WHITE, UTF8FONT_HEADING, UTF8FONT_BODY };
struct FASTEPD {
  std::vector<uint8_t> pixels = std::vector<uint8_t>(80 * 64 / 2, 0x5a);
  int mode = BB_MODE_4BPP, updates = 0;
  bool power_pending = false;
  int power_services = 0;
  bool powerTransitionPending() { return power_pending; }
  void servicePower() { ++power_services; power_pending = false; }
  int width() { return 80; } int height() { return 64; }
  int getRotation() { return 0; } int getMode() { return mode; }
  void setMode(int m) { mode = m; }
  bool enableVisibleTracking() { return true; }
  uint8_t* currentBuffer() { return pixels.data(); }
  void begin1bppOverlay(int, int) { mode = BB_MODE_1BPP; std::fill(pixels.begin(), pixels.end(), 0xee); }
  void fillScreen(int v) { std::fill(pixels.begin(), pixels.end(), v); }
  void fillCircle(int,int,int,int) {}
  void apply1bppContrastMask() {}
  void partialUpdate(bool,int,int) { ++updates; clock_ms += 25; }
};
struct FontIndexHeader { int glyph_height = 8; } font;
static const FontIndexHeader* utf8font_header() { return &font; }
static uint8_t selected_font = UTF8FONT_HEADING;
static void utf8font_select_font(int id) { selected_font = id; }
static uint8_t utf8font_current_font() { return selected_font; }
static int utf8font_measure_text(const char*) { return 16; }
template<typename... T> static void utf8font_drawSingleLine_buf(T...) {}
template<typename... T> static void ui_draw_wrapped_text(T...) {}
struct UiLayout { int px(int v) const { return v / 20; } };
static UiLayout ui_layout(int,int) { return {}; }
static float radians(float degrees) { return degrees * 0.01745329252f; }
struct NativeRect { int x, y, w, h; bool valid; };

// Generated from the production source, without its hardware-only includes.
// Also includes the production queue, packer and drain; only disk IO is mocked.
#include "image_state_under_test.inc"

static void loading_checks() {
  FASTEPD disp; loading_ui_init(disp);
  const auto original = disp.pixels;

  // A cache hit never promotes, even if reading it takes longer than 350 ms.
  clock_ms = 0; loading_ui_begin();
  clock_ms = 1000; loading_ui_poll();
  assert(disp.updates == 0 && disp.pixels == original);
  assert(!loading_ui_take_shown() && loading_ui_overlay_ms() == 0);
  loading_ui_end(); assert(!led);

  // Cold pages show before composition even when no snapshot can be allocated.
  // Exercise the gallery, settings, bookshelf and full-image loading kinds.
  for (LoadingUiKind kind : {LOADING_UI_GALLERY_INDEX, LOADING_UI_IMAGE_CACHE,
                             LOADING_UI_COVER_INDEX}) {
    const int previous_updates = disp.updates;
    loading_ui_begin(); fail_after = 0;
    loading_ui_promote(kind, "test.png");
    assert(disp.updates == previous_updates + 1 && loading_ui_was_shown());
    assert(loading_ui_overlay_ms() == 25 && disp.mode == BB_MODE_4BPP);
    assert(std::all_of(disp.pixels.begin(), disp.pixels.end(),
                       [](uint8_t p) { return p == 0x0f; }));

    // Later thumbnails/decoder polls cannot clear a partly composed page or
    // replace the outer gallery title with an individual image's message.
    std::fill(disp.pixels.begin(), disp.pixels.end(), 0xa5);
    const auto composed = disp.pixels;
    selected_font = UTF8FONT_HEADING;
    loading_ui_begin(); loading_ui_promote(LOADING_UI_IMAGE_CACHE, "nested.jpg");
    clock_ms += 1000; loading_ui_poll(); loading_ui_end();
    assert(disp.updates == previous_updates + 1 && disp.pixels == composed);
    assert(selected_font == UTF8FONT_HEADING && loading_ui_was_shown());
    assert(loading_ui_overlay_ms() == 25 && allocations.empty());
    assert(loading_ui_take_shown() && !loading_ui_take_shown());
    clock_ms += 1000; loading_ui_poll();
    assert(disp.updates == previous_updates + 1 && disp.pixels == composed);
    loading_ui_end(); fail_after = -1; assert(!led);
  }

  // Muting the LED must not mute a requested loading page. The previous screen
  // may still be in 1bpp selection mode; the renderer gets a clean 4bpp canvas.
  const int previous_updates = disp.updates;
  disp.mode = BB_MODE_1BPP;
  loading_ui_suppress_led(true); loading_ui_begin();
  loading_ui_promote(LOADING_UI_IMAGE_CACHE);
  assert(disp.updates == previous_updates + 1 && !led && disp.mode == BB_MODE_4BPP);
  loading_ui_end(); loading_ui_suppress_led(false);

  clock_ms = UINT32_MAX - 10; loading_ui_begin();
  loading_ui_promote(LOADING_UI_IMAGE_CACHE);
  assert(loading_ui_overlay_ms() == 25); // physical update crossed timer wrap
  clock_ms = 489; loading_ui_poll(); assert(!led);
  loading_ui_end(); assert(allocations.empty());
  disp.power_pending = true; clock_ms += 1000; loading_ui_poll();
  assert(disp.power_services == 1 && !disp.power_pending); // even with no loading operation
}
static void cache_checks() {
  for (int native_w : {16, 17}) for (int rx = 0; rx < 4; ++rx)
    for (int width = 1; width <= native_w - rx; ++width) {
      std::vector<uint8_t> screen(((native_w + 1) / 2) * 9);
      for (size_t i = 0; i < screen.size(); ++i) screen[i] = uint8_t(i * 17 + 9);
      TmpHdr hdr{}; hdr.x = rx; hdr.y = 2; hdr.w = width; hdr.h = 3;
      hdr.row_bytes = (width + 1) / 2; hdr.payload_size = hdr.row_bytes * hdr.h;
      const NativeRect rect = {rx, 2, width, 3, true};
      std::vector<uint8_t> expected(hdr.payload_size);
      for (int y = 0; y < 3; ++y) {
        const uint8_t* row = screen.data() + (y + 2) * ((native_w + 1) / 2);
        for (int x = 0; x < width; ++x) {
          uint8_t value = (rx + x) & 1 ? row[(rx + x) >> 1] & 15 : row[(rx + x) >> 1] >> 4;
          expected[y * hdr.row_bytes + (x >> 1)] |= x & 1 ? value : value << 4;
        }
        if (rx == 0 && width == native_w && (width & 1))
          expected[(y + 1) * hdr.row_bytes - 1] |= row[width >> 1] & 15;
      }
      disk_writes.clear();
      assert(!queue_image_cache("test", hdr, screen.data(), native_w, rect));
      img_cache_batch_begin();
      assert(queue_image_cache("test", hdr, screen.data(), native_w, rect));
      std::fill(screen.begin(), screen.end(), 0); // later controls/overlays must not contaminate cache
      img_cache_batch_begin(); img_cache_batch_end(); assert(disk_writes.empty());
      img_cache_batch_end(); assert(disk_writes.size() == 1 && disk_writes[0] == expected);
      assert(allocations.empty() && !g_pending_cache_head && !g_pending_cache_tail);
      assert(!g_pending_cache_bytes && !g_cache_stable_framebuffer);
      // Loan the same region without a pixel allocation; metadata fits even
      // when a second allocation is forbidden. Match compact snapshot bytes.
      for (size_t i = 0; i < screen.size(); ++i) screen[i] = uint8_t(i * 17 + 9);
      disk_writes.clear(); img_cache_batch_begin(screen.data()); fail_after = 1;
      assert(queue_image_cache("borrowed", hdr, screen.data(), native_w, rect));
      assert(g_pending_cache_head->pixels == screen.data());
      assert(g_pending_cache_bytes == sizeof(PendingImageCache));
      assert(allocations.size() == 1 && disk_writes.empty());
      fail_after = -1;
      img_cache_batch_begin(); img_cache_batch_end(); assert(disk_writes.empty());
      img_cache_batch_end();
      assert(disk_writes.size() == 1 && disk_writes[0] == expected);
      assert(allocations.empty() && !g_pending_cache_bytes && !g_cache_stable_framebuffer);
      for (int failure : {0, 1}) {
        img_cache_batch_begin(); fail_after = failure;
        assert(!queue_image_cache("test", hdr, screen.data(), native_w, rect));
        fail_after = -1; img_cache_batch_end(); assert(allocations.empty());
      }
    }
  std::vector<uint8_t> screen(8, 0x67);
  TmpHdr hdr{}; hdr.w = 4; hdr.h = 4; hdr.row_bytes = 2; hdr.payload_size = 8;
  NativeRect rect = {0,0,4,4,true};
  img_cache_batch_begin(); disk_ok = false;
  assert(queue_image_cache("one", hdr, screen.data(), 4, rect));
  assert(queue_image_cache("two", hdr, screen.data(), 4, rect));
  img_cache_batch_end(); disk_ok = true;
  assert(allocations.empty() && !g_pending_cache_head && !g_pending_cache_tail);
  // A nested borrower never changes the outer mutable-page contract.
  img_cache_batch_begin(); img_cache_batch_begin(screen.data());
  assert(queue_image_cache("nested", hdr, screen.data(), 4, rect));
  assert(g_pending_cache_head->owns_pixels);
  img_cache_batch_end(); img_cache_batch_end();
  // The queue is bounded including metadata, with no allocations on overflow.
  hdr.w = 1024; hdr.h = 128; hdr.row_bytes = 512; hdr.payload_size = 65536;
  rect = {0,0,1024,128,true}; screen.assign(hdr.payload_size, 0x69);
  img_cache_batch_begin();
  size_t count = 0;
  while (queue_image_cache("thumb", hdr, screen.data(), 1024, rect)) ++count;
  assert(count == IMAGE_CACHE_QUEUE_LIMIT / (sizeof(PendingImageCache) + hdr.payload_size));
  assert(allocations.size() == 2 * count && g_pending_cache_bytes <= IMAGE_CACHE_QUEUE_LIMIT);
  disk_ok = false; img_cache_batch_end(); disk_ok = true;
  assert(allocations.empty() && !g_pending_cache_bytes);
  // Real ED115 frame: the 2.72 MiB payload exceeds the queue budget, but an
  // explicit loan still needs only one small record and writes exact pixels.
  hdr.w = 2760; hdr.h = 2070; hdr.row_bytes = 1380;
  hdr.payload_size = hdr.row_bytes * hdr.h;
  rect = {0,0,hdr.w,hdr.h,true}; screen.assign(hdr.payload_size, 0xa6);
  img_cache_batch_begin();
  assert(!queue_image_cache("large", hdr, screen.data(), hdr.w, rect));
  assert(allocations.empty()); img_cache_batch_end();
  disk_writes.clear(); img_cache_batch_begin(screen.data());
  assert(queue_image_cache("large", hdr, screen.data(), hdr.w, rect));
  img_cache_batch_end(); assert(disk_writes[0] == screen && allocations.empty());
}
int main() {
  loading_checks(); cache_checks();
  puts("state: loading UI, cache snapshots/loans, bounded queue, nesting/OOM/write-failure passed");
}
