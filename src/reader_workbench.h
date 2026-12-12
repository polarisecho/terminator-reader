#pragma once

#include <stdint.h>

enum ReaderWorkbenchKind { VP_TODO, VP_RECOMMEND, VP_DAILY, VP_FLOW, VP_BLOCK_COUNT };
constexpr int READER_WORKBENCH_MAX_ROWS = 8;

inline const char* reader_workbench_key(ReaderWorkbenchKind kind) {
    static const char* const names[] = {"todo", "recommend", "daily", "flow"};
    return names[kind];
}

inline bool reader_workbench_has_progress(ReaderWorkbenchKind kind) {
    return kind == VP_DAILY || kind == VP_FLOW;
}

inline int reader_workbench_row_height(ReaderWorkbenchKind kind, int size) {
    return size + size / (reader_workbench_has_progress(kind) ? 2 : 4);
}

inline int reader_workbench_height(ReaderWorkbenchKind kind, int size, int count) {
    return size * 2 + count * reader_workbench_row_height(kind, size);
}

struct ReaderWorkbenchRow {
    char title[145];
    int8_t progress; // -1 when an item has no calculable progress.
};

struct ReaderWorkbenchList {
    uint8_t count;
    ReaderWorkbenchRow rows[READER_WORKBENCH_MAX_ROWS];
};

struct ReaderWorkbenchSnapshot {
    uint32_t generated_at;
    uint8_t binding[32];
    uint8_t available;
    ReaderWorkbenchList lists[VP_BLOCK_COUNT];
};
