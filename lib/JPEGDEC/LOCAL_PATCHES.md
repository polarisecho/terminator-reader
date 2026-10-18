# JPEGDEC local patch

Source: Larry Bank's JPEGDEC 1.8.4, copied from the installed PlatformIO
dependency. Upstream: https://github.com/bitbank2/JPEGDEC. The Apache-2.0 license
and upstream source notices are retained. `library.json` selects this project
copy; `platformio.ini` no longer requests a separate registry copy.

Only `src/jpeg.inl` has algorithm changes:

- Progressive grayscale decoding passes `MCU_SKIP` (-8) for chroma blocks.
  The original `iMCU & 0xffffff` turns that into index 0xfffff8 and writes a
  16-bit DC sample almost 32 MB beyond the coefficient buffer. Skip markers
  now select no destination, while DC predictor and bitstream updates remain
  intact. They must not be redirected to the luminance block.
- Preserve the existing first-scan, 1/8-size progressive preview. Reject scan
  layouts this decoder cannot process (AC/refinement-first or non-interleaved
  color DC scans) before decoding them as interleaved initial DC data.
- Baseline JPEG decoding, scale selection and grayscale output are unchanged.

The reported firmware ELF SHA-256 began `36fd754dc7bec4cb`. Its PC `0x420296b6`
was the `pMCU[0]` store in `JPEGDecodeMCU_P`, called from the skipped-chroma
branch at `jpeg.inl:5225`. `0x41cc3990 - 2 * 0xfffff8 = 0x3fcc39a0`, matching
the internal-SRAM coefficient buffer location. This was an invalid address,
not the delayed-loading-overlay allocation failure in the preceding log.

Regression: `python -X utf8 test/jpeg_decode/run_tests.py`.
The test's `--original --expect-skip-crash` option reverses only these local
changes in a temporary copy and reproduces the original invalid-access fault.
