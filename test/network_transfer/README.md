# Network transfer regressions

Run `python test/network_transfer/run_tests.py` with g++ and Node.js installed.

The C++ harness uses the production raw-body reader and extracts the actual
firmware upload handlers. It replaces Arduino display/network services with
mocks, writes temporary files on the host, and injects storage failures.
It covers short tails, bulk reads, exact HTTP body boundaries, fragmented reads,
timeout/disconnect, upload ownership (including multipart fallback), duplicate
chunks, partial rollback/resume, lost final responses, expiry and timer wrap.

The browser harness runs the shipped JavaScript against a simulated HTTP
device, including lost requests/responses, partial transfer, busy sessions and
bounded automatic retries. These checks do not measure radio or SD throughput.

The screenshot scanner harness enumerates 2200 PNGs plus unrelated files using
the production directory browser. It checks folder modification-time order,
repair of missing folder dates from the newest PNG (or current RTC for empty
folders), descending screenshot dates, native timestamp writes after saving,
explicit allocation failure, page/time budgets, legacy files, stale cursors,
expiry, disconnect cleanup and millis wrap. On Windows only, directory utime
is adapted to SetFileTime because the MinGW CRT rejects directory handles.
Actual ESP32/FAT32 storage behavior still needs device confirmation.

The requested directory's names and native mtimes are collected in PSRAM over
250 ms scan slices, sorted once, then sent in batches of up to 256 entries with
a 64 KiB PSRAM send buffer (8 KiB fallback). The browser fetches successive
batches automatically while expanded. A maximum of four scan/catalogue cursors
is retained for 120 seconds; completion/expiry/disconnect releases the catalogue.
There is no silent 512-entry cutoff. Date headings appear once per day, including
across batch boundaries; invalid file dates are shown as unknown. The JavaScript
harness verifies automatic paging, lazy defaults, date grouping, reload and
collapse/resume behavior.

Firmware behavior: uncompleted sessions expire after 120 seconds without upload
progress. Resume is in RAM while the transfer page remains open; it does not
survive a device reboot. Up to eight completed upload receipts are retained for 120 seconds or until
the browser acknowledges success; unconfirmed receipts are never evicted by
another upload. The webpage retries
three times and retains pending file identities for re-selection on that page.
