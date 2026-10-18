# Project-local WebServer

Vendored from Arduino-ESP32 2.0.17 (installed framework package
3.20017.241212+sha.dcc1105b), retaining the upstream LGPL notices.
PlatformIO selects this project library ahead of the framework copy.

Reader changes: raw HTTP bodies use bounded bulk `WiFiClient::read` calls
instead of byte-wise `Stream::readBytes`. The last read never exceeds the
remaining Content-Length. A 5-second inactivity timeout and cooperative wait
remain in place. The multipart parser and other HTTP behavior are unchanged.

Host regression: `python test/network_transfer/run_tests.py`.
