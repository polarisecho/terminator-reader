# Reduced FreeType for runtime outline text

Pinned upstream: FreeType **2.14.3**, tag `VER-2-14-3`, commit
`0a0221a1347e2f1e07c395263540026e9a0aa7c7`.

Source archive: https://codeload.github.com/freetype/freetype/zip/refs/tags/VER-2-14-3

Archive SHA-256: `3f624983444f9e9149707853a792dc5a897f3afc9f23a9b8669c03ac564779d1`.

This software uses the FreeType License (FTL). Original notices and both upstream
license texts are retained in `upstream/LICENSE.TXT` and `upstream/docs/`.
FreeType is copyright David Turner, Robert Wilhelm, and Werner Lemberg.
Original font files remain external SD assets; they are not embedded in firmware.

`library.json` explicitly builds 11 translation units, using the original
single-object compilation files. Retained source directories are base, CFF,
TrueType, SFNT, PS auxiliary/names/hinter, and smooth. The public/internal headers
are retained so upgrading the pinned source does not require guessing at header
dependencies. Other driver source directories are omitted.

Changes to upstream files:

- `include/freetype/config/ftmodule.h`: register only TrueType, CFF, SFNT,
  psaux, psnames, pshinter and grayscale smooth rendering.
- `include/freetype/config/ftoption.h`: disable environment properties, LZW/zlib,
  Mac resource fonts, incremental loading, SVG, embedded bitmaps, color layers,
  TrueType bytecode/subpixel hinting, variable fonts and BDF tables. Limit the
  module list to eight slots. No PNG, Brotli or HarfBuzz dependencies are enabled.

The runtime uses `FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT | FT_LOAD_NO_BITMAP`.
The PostScript hinter remains as a CFF driver dependency; autofit, cache, SDF,
monochrome raster and other format drivers are not registered or compiled.
Output can still be thresholded into the display's 1bpp mode.

The application provides its own SD stream and memory allocator. There is one
open face at a time and a fixed 4 KiB read cache. FreeType may retain font
tables and subroutines. Its allocations share a 2 MiB PSRAM limit on ESP32
with the small reader glyph cache and the text outline cache. Large text
uses direct gray spans in the existing display surface. See
`docs/vector-fonts.md` and `test/vectorfont/run_tests.py`.
