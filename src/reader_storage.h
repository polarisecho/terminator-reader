#pragma once

#include <stdint.h>
#include <stddef.h>

#include "reader_document.h"

// Persistent user data format. Everything stored here must survive removal of
// /sdcard/temp. Version numbers start at 1 because no legacy data is retained.
struct ReaderPersistentState {
    uint64_t book_id;
    uint64_t reading_seconds;
    uint32_t position_offset;
    uint32_t position_flags;
    uint32_t bookmark_offsets[READER_BOOKMARK_COUNT];
    uint32_t bookmark_flags[READER_BOOKMARK_COUNT];
};

// One aggregated primary-shelf reading entry. A "day" changes at 05:00,
// rather than midnight; day_number is the Unix civil-day number after applying
// that offset.
struct ReaderDailyRecord {
    uint32_t day_number;
    uint64_t reading_seconds;
    char book_id[17];
    char title[256];
    char filename[256];
};

// Selects the persistent data namespace used by subsequent book operations.
// Temporary render/index caches remain shared because they contain no shelf
// membership and can be regenerated from the source book.
void reader_storage_set_secondary(bool secondary);
bool reader_storage_is_secondary();

// Build a path-independent fingerprint from the source file. The returned
// lower-case hexadecimal id is always 16 characters plus NUL.
bool reader_storage_book_id(const char* source_path, uint64_t* out_id,
                            char out_hex[17]);

bool reader_storage_cache_dir(const char* book_id, char* out, size_t out_size);
bool reader_storage_state_load(const char* book_id,
                               ReaderPersistentState* out_state);
bool reader_storage_state_save(const char* book_id,
                               const ReaderPersistentState& state);

// Monotonic open order used by the bookshelf. It is independent of RTC time
// and survives deletion of /sdcard/temp.
uint64_t reader_storage_open_order_load(const char* book_id);
uint64_t reader_storage_open_time_load(const char* book_id);
bool reader_storage_mark_opened(const char* book_id, uint64_t opened_at,
                                uint64_t* out_order = nullptr);

uint64_t reader_storage_total_time_load();
bool reader_storage_total_time_save(uint64_t seconds);

// Daily history is deliberately primary-shelf only. Calls made while the S2
// namespace is active are ignored.
bool reader_storage_daily_add(const char* book_id, uint32_t day_number,
                              uint64_t seconds, const char* title,
                              const char* filename);
// Loads the newest records first. The return value never exceeds capacity.
size_t reader_storage_daily_load(ReaderDailyRecord* records,
                                 size_t capacity, uint64_t minimum_seconds = 0);

// Remove all disposable reader indexes/render caches, preserving progress.
bool reader_storage_clear_all_caches();

// Main-task only. Pending scans ignore display filters and secondary-shelf data.
size_t reader_storage_daily_pending(uint32_t user_id, const char* device_id,
                                    ReaderDailyRecord* records,
                                    size_t capacity);
bool reader_storage_daily_ack(uint32_t user_id, const char* device_id,
                              const ReaderDailyRecord& record);

// Bounded full-upload scan; cursor is the last successfully uploaded record.
size_t reader_storage_daily_full(ReaderDailyRecord* records, size_t capacity,
                                 const ReaderDailyRecord* after = nullptr);
