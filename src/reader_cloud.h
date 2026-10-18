#pragma once
#include <stddef.h>
#include <stdint.h>

// All entry points run on the app task. Only bounded HTTPS work runs off-task.
void reader_cloud_init();
void reader_cloud_poll();
void reader_cloud_check_account();
bool reader_cloud_start_binding();
void reader_cloud_cancel_binding();
bool reader_cloud_sync(bool manual);
void reader_cloud_book_closed(bool primary);
bool reader_cloud_busy();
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
