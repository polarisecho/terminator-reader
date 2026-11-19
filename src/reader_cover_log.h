#pragma once
#include <stdio.h>
#include <string.h>
struct ReaderCoverLog {
    // The largest log page takes 21 rows. Leave room for events emitted
    // together before the settings screen can redraw.
    static constexpr unsigned capacity = 26;
    char lines[capacity][160] = {};
    unsigned count = 0;
    void clear() { count = 0; }
    void append(const char* text) {
        if (!text || !*text || (count && !strcmp(lines[count - 1], text))) return;
        if (count == capacity) clear();
        snprintf(lines[count++], sizeof(lines[0]), "%s", text);
    }

    template <typename Measure>
    void retain_page(unsigned available_rows, Measure measure) {
        if (!available_rows) return;
        unsigned start = 0, used = 0;
        for (unsigned i = 0; i < count; ++i) {
            const unsigned measured = measure(lines[i]);
            const unsigned rows = measured > available_rows ? available_rows : measured;
            if (used + rows > available_rows) {
                start = i;
                used = 0;
            }
            used += rows;
        }
        if (start) {
            count -= start;
            memmove(lines, lines + start, count * sizeof(lines[0]));
        }
    }
};
