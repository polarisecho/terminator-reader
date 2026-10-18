# Glyph cache regression tests

Run `python test/glyph_cache/run_tests.py` from the repository root (Python and
g++ required). All generated files and synthetic font data stay in a temporary
directory; SD files are not touched.

The runner compiles the actual font module, then repeats the same scenarios
with the previous allocate/read/copy drawing path. Framebuffer hashes must match
across two fonts, four rotations, clipped positions, 1bpp, 4bpp, blending and
inverted text. It also checks zero allocations on cache hits under simulated
OOM, one bitmap allocation per miss, failed cache-node allocation, short reads,
eviction, font switching and full cleanup. The arbitrary pixel-callback API
retains its private copy so reentrant callbacks cannot invalidate its bitmap.
