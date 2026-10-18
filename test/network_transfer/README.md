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

Firmware behavior: uncompleted sessions expire after 120 seconds without upload
progress. Resume is in RAM while the transfer page remains open; it does not
survive a device reboot. Up to eight completed upload receipts are retained for 120 seconds or until
the browser acknowledges success; unconfirmed receipts are never evicted by
another upload. The webpage retries
three times and retains pending file identities for re-selection on that page.
