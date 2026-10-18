#pragma once
#include <stddef.h>
#include <stdint.h>

// Byte-mode capacities at ECC_LOW. QRCode 0.0.1 does not reliably reject an
// over-capacity payload, so choose a safe version BEFORE invoking its encoder.
inline uint8_t reader_cloud_qr_version(size_t bytes) {
    static const uint16_t capacity[] = {
        17, 32, 53, 78, 106, 134, 154, 192, 230, 271, 321, 367, 425, 458, 520
    };
    for (uint8_t i = 0; i < 15; ++i)
        if (bytes <= capacity[i]) return i + 1;
    return 0;
}

// Fixed-size on-card titles may end mid-codepoint after strncpy. Upload only
// a complete UTF-8 prefix: the server deliberately rejects malformed UTF-8.
inline size_t reader_cloud_utf8_prefix(const char* text, size_t length) {
    size_t pos = 0;
    while (pos < length) {
        const uint8_t lead = static_cast<uint8_t>(text[pos]);
        const size_t count = lead < 0x80 ? 1 :
            (lead >= 0xc2 && lead <= 0xdf ? 2 :
             (lead >= 0xe0 && lead <= 0xef ? 3 :
              (lead >= 0xf0 && lead <= 0xf4 ? 4 : 0)));
        if (!count || pos + count > length) break;
        for (size_t i = 1; i < count; ++i)
            if ((static_cast<uint8_t>(text[pos + i]) & 0xc0) != 0x80) return pos;
        if (count >= 3) {
            const uint8_t next = static_cast<uint8_t>(text[pos + 1]);
            if ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next >= 0xa0) ||
                (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next >= 0x90)) break;
        }
        pos += count;
    }
    return pos;
}
