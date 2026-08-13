#pragma once

// Negative cache for cover thumbnails. It lives under the disposable cache
// tree, so deleting a book's cache also makes the firmware try the cover again.
bool thumbnail_failure_cached(const char* book_id);
bool thumbnail_failure_store(const char* book_id, const char* stage);

