#pragma once
#include <stddef.h>
#include <stdint.h>

// All entry points run on the app task. Only bounded HTTPS work runs off-task.
void reader_cloud_init();
bool reader_cloud_configured();
bool reader_cloud_offline();
// Apply only when a previous VP request has finished.
bool reader_cloud_set_offline(bool enabled);
void reader_cloud_poll();
void reader_cloud_check_account();
bool reader_cloud_start_binding();
void reader_cloud_cancel_binding();
bool reader_cloud_sync(bool manual,bool full=true);
// Independently of reading-history upload preferences; reports actual portrait geometry.
bool reader_cloud_sync_cover(int width, int height);
bool reader_cloud_sync_workbench();
void reader_cloud_queue_workbench();
void reader_cloud_refresh_workbench_for_cover();
struct ReaderWorkbenchSnapshot;
const ReaderWorkbenchSnapshot* reader_cloud_workbench();
void reader_cloud_queue_reading_sync(bool primary);
bool reader_cloud_busy();
// Includes automatic work queued behind an active request.
bool reader_cloud_pending();
bool reader_cloud_bound();
uint32_t reader_cloud_revision();
const char* reader_cloud_device_id();
const char* reader_cloud_account();
const char* reader_cloud_message();
const char* reader_cloud_qr_url();

// Result of the latest accepted sync attempt, not inferred from UI text.
bool reader_cloud_sync_succeeded();

// Explicit device-side confirmation; preserve reading history.
bool reader_cloud_unbind();

struct ReaderCoverLog;
ReaderCoverLog& reader_cloud_cover_log();

bool reader_cloud_sync_alarm(int width,int height);
// Confirmed in settings; revoke the remote login before destructive on-card cleanup.
bool reader_cloud_reset_card();

bool reader_cloud_cached_bookmarks(const char* book_id,uint32_t* offsets,uint32_t* flags);

bool reader_cloud_sync_all(int width,int height);
bool reader_cloud_sync_incremental();
bool reader_cloud_sync_normal();
bool reader_cloud_has_local_changes();
uint32_t reader_cloud_user_id();

bool reader_cloud_download();
bool reader_cloud_conflict_pending();
const char* reader_cloud_conflict_title();
void reader_cloud_resolve_conflict(int choice); // 0=cancel, 1=upload, 2=download

bool reader_cloud_conflict_is_batch();

struct ReaderCloudBookResult {
 char title[256];
 uint64_t local_seconds,cloud_seconds;
 uint8_t status; // 0=unfinished, 1=uploaded, 2=downloaded, 3=unchanged, 4=no cloud data, 5=conflict
};
size_t reader_cloud_report_count();
bool reader_cloud_report_item(size_t index,ReaderCloudBookResult* out);
bool reader_cloud_take_report_ready();
