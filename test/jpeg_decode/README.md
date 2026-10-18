# JPEG decode regression

Run from the project root with Python and g++:

```
python -X utf8 test/jpeg_decode/run_tests.py
```

The test compiles the real vendored decoder twice: with its 32-bit entropy
reader (ESP32 behavior) and its native 64-bit reader. All build artifacts and
temporary source copies are outside the source tree.

- Reproduce the progressive color-to-gray skip marker at the exact function
  in the device backtrace. Check both signs and several approximation shifts:
  predictors/bits must advance and every MCU sample must remain untouched.
- Reject unsupported first-scan layouts before accessing output storage.
- Decode the synthetic fixtures with RGB 4:4:4, 4:2:2, 4:2:0 and grayscale,
  odd dimensions, baseline and progressive encoding. All output pixels must
  be covered exactly once and stay within bounds.
- Check 64 baseline output hashes (eight files, four scales, two entropy
  readers) recorded from the original 1.8.4 algorithm. Progressive previews
  run at the library's existing 1/8 scale. There are 80 full decode cases.

For the negative control:

```
python -X utf8 test/jpeg_decode/run_tests.py --original --expect-skip-crash
```

It reconstructs the unpatched progressive code in a temporary copy and expects
an access violation. The original installed library was also tested directly
and crashed on both entropy readers before the local patch was applied.

The fixture files contain only programmatically generated color patterns.
Regenerate them with `generate_fixtures.py` using Python with Pillow installed.
Normal test runs do not require Pillow. `baseline_hashes.json` was generated
with `--original --record-baseline`; do not regenerate it to accept a failure.

These are host regressions. Reopening the affected gallery page on hardware
is still needed to confirm the exact user image and device behavior.
