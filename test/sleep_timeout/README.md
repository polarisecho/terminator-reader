# Sleep timeout host regressions

Run `python test/sleep_timeout/run_tests.py` with Python and g++ available. Only
the shared source extractor is loaded; Pillow is not required.

The tests compile the production power manager, RTC register functions and shutdown-screen functions against simulated register and wake events. They cover the saved timeout, disabled settings, millis rollover, early timer interrupts, unrelated PCA interrupts, button priority, reading-time pause, register failures, stale boot timer cleanup, AF/AIE preservation, screen failures, cancellation/redraw, power-down timeout and compile-time disabling of sleep. Screen checks also exercise the body bitmap, Flash ASCII and built-in font fallback paths.

These are control-flow tests. They do not measure INT pull-ups, battery current, real wake behavior, SD persistence or panel rail timing. Device checks and the unimplemented scheduled-wake design are documented in `tool/scheduled-wake-design.md`.
