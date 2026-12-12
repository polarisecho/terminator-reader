#pragma once

#include <stdint.h>
#include <stddef.h>

#include "reader_document.h"
#include "reader_workbench.h"

bool reader_storage_workbench_cache(ReaderWorkbenchSnapshot& snapshot, bool save);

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
// Primary and S2 index/render caches use separate disposable roots.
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
bool reader_storage_clear_caches(bool secondary);
bool reader_storage_clear_generated_caches();
bool reader_storage_clear_s2_contents();
bool reader_storage_clear_reading_data(bool secondary);
const char* reader_storage_cache_root();
const char* reader_storage_render_cache_root();

// Main-task only. Pending scans ignore display filters and secondary-shelf data.
size_t reader_storage_daily_pending(uint32_t user_id, const char* device_id,
                                    ReaderDailyRecord* records,
                                    size_t capacity,bool shelf_only=false,
                                    bool include_finished=false);
bool reader_storage_daily_ack(uint32_t user_id, const char* device_id,
                              const ReaderDailyRecord& record);

// Bounded full-upload scan; cursor is the last successfully uploaded record.
size_t reader_storage_daily_full(ReaderDailyRecord* records, size_t capacity,
                                 const ReaderDailyRecord* after = nullptr,bool shelf_only=false);

// Card identity is portable across devices; never regenerate a damaged identity silently.
bool reader_storage_source_id(char out[33], const char* seed);
struct ReaderBookSnapshot {
    ReaderPersistentState state;
    uint32_t revision;
    int32_t page_index, total_pages;
    int32_t bookmark_pages[READER_BOOKMARK_COUNT];
    char book_id[17], title[256];
};
bool reader_storage_snapshot_save(const ReaderBookSnapshot& snapshot);
size_t reader_storage_snapshots(ReaderBookSnapshot* out,size_t capacity,const char* after,
                               uint32_t pending_user=0,bool shelf_only=false,
                               bool include_finished=false);
bool reader_storage_reset_card();

bool reader_storage_apply_bookmarks(const char* book_id,const uint32_t* offsets,const uint32_t* flags);

size_t reader_storage_legacy_devices(uint32_t user,char (*ids)[13],size_t capacity);

bool reader_storage_bookmark_cache(uint32_t user,const char* book_id,uint32_t* offsets,uint32_t* flags,bool save);

struct ReaderBookReceipt {uint32_t revision;uint64_t synced_at;int32_t page_index,total_pages;uint64_t reading_seconds;uint32_t checksum;};
bool reader_storage_book_ack(uint32_t user,const ReaderBookSnapshot& book,uint64_t synced_at);
bool reader_storage_book_receipt(uint32_t user,const char* id,ReaderBookReceipt* receipt);
uint64_t reader_storage_book_updated(const char* id);
bool reader_storage_book_touch(const char* id,uint64_t timestamp);

enum class ReaderBookLocation : uint8_t { Inbox, Shelf, Finished };

struct ReaderBookStatus {
    uint64_t changed_at;
    uint32_t revision;
    ReaderBookLocation location;
};

struct ReaderBookStatusUpdate {
    ReaderBookStatus status;
    char book_id[17], title[256];
};

bool reader_storage_note_book_move(const char* id, const char* folder, uint64_t rtc_time);
bool reader_storage_pending_book_statuses(uint32_t user, ReaderBookStatusUpdate* out,
                                         size_t capacity, size_t& cursor, size_t& count);
bool reader_storage_ack_book_status(uint32_t user, const ReaderBookStatusUpdate& book);

bool reader_storage_refresh_primary_shelf(bool all_three=false, bool reuse=false,
                                          bool include_status_folders=false);
void reader_storage_begin_shelf_index();
bool reader_storage_add_shelf_book(uint64_t id, const char* name,
                                   ReaderBookLocation location = ReaderBookLocation::Shelf);
void reader_storage_finish_shelf_index();
void reader_storage_invalidate_shelf_index();
bool reader_storage_on_primary_shelf(const char* book_id, bool include_finished=false);

bool reader_storage_cloud_version(uint32_t user,const char* id,uint32_t* version,bool save);
bool reader_storage_restore_snapshot(uint32_t user,const ReaderBookSnapshot& remote,uint64_t now,bool overwrite=false);

bool reader_storage_primary_title(const char* id,char* out,size_t size,bool include_finished=false);

size_t reader_storage_download_targets(ReaderBookSnapshot* out,size_t capacity,const char* after);
