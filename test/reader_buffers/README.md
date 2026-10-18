# Reader page buffer regressions

Run `python test/reader_buffers/run_tests.py` with Python and g++ available.
Generated files stay in the OS temporary directory. The real font fixtures in
`tool/SD_MIN/font` are read only.

The tests compile the production retained-page buffer, page-turn and return
paths, screenshot action, menu entry, PNG pixel accessor and footer indicators.
Display/SD/button handling is mocked. Coverage includes:

- One additional 4bpp allocation at both panel sizes, reuse and release;
  allocation failure, invalidation, page/rotation mismatch and immutable pixels.
- A displayed page surviving future-page composition, SHIFT/saving overlays
  and MID settings; return to that page performs no content render.
- SHIFT+MID exporting that page without current/next-page rendering; OOM keeps
  the existing screenshot fallback, without an unnecessary future render.
- Page jumps requiring fresh rendering, failed updates not committing a page,
  and pre-render hits being captured before their work arena is reused.
- Explicit screenshot pixels in all four rotations, independent of work mode.
- SHIFT -> saving -> blank cleanup at 2070x2760 and 1404x1872 with actual
  40/60/80/100px glyph bitmaps, including the lowercase g descender. Tests cover
  both a retained 1bpp overlay and rebuilding the overlay after screenshot OOM.

This does not measure on-device PSRAM fragmentation, PNG duration or panel
ghosting. The extra frame is reserved only while a book is open; menus use the
existing next-page work arena. Only a successful physical page update is copied
to the retained frame, before any pre-render or temporary indicator can replace it.
