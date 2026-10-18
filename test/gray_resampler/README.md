Image rendering regression checks
=================================

Run from the repository root with Python and g++ on PATH, after PlatformIO has
installed PNGdec:

```
python -X utf8 test/gray_resampler/run_tests.py
```

Optional arguments `resize`, `pixels`, `state`, and `memory` select individual suites.
Executables and generated hardware stubs are created in a temporary directory.

- `reference.h` freezes the pre-optimization resampler. Tests require exact
  equality as well as the original independent floating-point quality check.
  Large cases include 2560x1331 -> 2760x1434 and the 32-bit overflow boundaries.
- The exact reciprocal divider is compared with integer division at quotient
  boundaries and across the uint32_t range for every narrow-path denominator
  (over 10 million comparisons). The 8-byte weight map preserves all weights.
- Pixel tests compare FS errors and output, all 16 image/panel rotation pairs,
  odd rectangle boundaries, tiled/fallback writers, and fused PNG conversion
  against the installed PNGdec implementation. Alpha conversion stays on the
  original library path.
- State tests compile the actual loading UI and deferred queue/packing code
  with display/allocator/disk mocks. They exercise immediate loading feedback
  under memory pressure, nested thumbnail loads, preservation of a partly drawn
  page during polls, LED suppression, timer wrap, power servicing, cache
  snapshots and write failure.
- Memory tests use the production allocator/setup/cleanup and PNG callback.
  They cover glyph-cache reclamation, FS-row SRAM priority, fragmentation,
  allocation failures, optional tile failure and lazy RGB565 fallback allocation
  during real PNG decoding. SRAM/PSRAM paths must produce identical pixels.

Device validation
-----------------

The optimization deliberately retains cache version 11 because rendered pixels
are unchanged. Clear only the test image's cache to measure a cold load.

Compare `decode` / `render` with the previous device log. Physical loading-overlay
time is reported separately as `loading`; `pixels` is the decoder callback's
color conversion/MCU assembly, resize, FS and native-buffer output time (PNG/JPG).
Cold pages/images show the overlay before composition, without an extra full-frame
snapshot. Cache hits do not request an overlay. Gallery/settings/bookshelf show
it once in the outer page, so their per-image `loading` remains zero.
`total` remains the time
inside the image cache function, not the final physical refresh.

For display batches, `deferred=1` and `cache queued snapshot=...` mean the cache
payload was copied before display. `cache queued borrowed=...` means the
single-image reader lends its unchanged framebuffer until the refresh and disk
write finish; there is no full-frame snapshot. Actual SD time follows in
`deferred cache write=... status=ok`. The snapshot queue (including records) is
limited to 512 KiB; allocation failure or budget overflow writes synchronously.
Tests compare borrowed/owned payloads, odd crop edges, nesting, OOM, failed
writes, the budget limit and a full 2760x2070 frame.
Off-screen/pre-render callers retain synchronous caching. Measure end-to-end
button-to-image latency on hardware; desktop test duration is not a device
performance measurement.

Cold decodes proactively release rebuildable glyph bitmaps/LRU nodes, retaining
font indices and handles. Cache hits retain glyphs. `reclaimed glyph cache`
reports the released memory; `in PSRAM` identifies hot allocations that could
not fit above the 64 KB internal reserve. `resize path=exact32` uses exact fast
division; `wide64` is the unchanged large-dimension/allocation fallback. Neither
JPEG decode scaling nor FS scan order/weights/gray calibration is changed.
