#include "reader_storage.h"
#include "thumbnail_cache.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

namespace {

bool ensure_dir(const char* path) {
    struct stat st = {};
    return stat(path, &st) == 0 ? S_ISDIR(st.st_mode) : mkdir(path, 0755) == 0;
}

bool marker_path(const char* book_id, char* out, size_t out_size,
                 bool create_dirs) {
    if (!book_id || strlen(book_id) != 16 || !out || out_size == 0)
        return false;
    if (create_dirs &&
        (!ensure_dir("/sdcard/temp") ||
         !ensure_dir(reader_storage_cache_root())))
        return false;
    char dir[64];
    const int dir_n = snprintf(dir, sizeof(dir),
                               "%s/%s", reader_storage_cache_root(), book_id);
    if (dir_n <= 0 || static_cast<size_t>(dir_n) >= sizeof(dir)) return false;
    if (create_dirs && !ensure_dir(dir)) return false;
    const int n = snprintf(out, out_size, "%s/thumbnail.failed", dir);
    return n > 0 && static_cast<size_t>(n) < out_size;
}

} // namespace

bool thumbnail_failure_cached(const char* book_id) {
    char path[96];
    if (!marker_path(book_id, path, sizeof(path), false)) return false;
    struct stat st = {};
    const bool hit = stat(path, &st) == 0 && S_ISREG(st.st_mode);
    if (hit) Serial.printf("thumbnail: negative cache HIT id=%s\n", book_id);
    return hit;
}

bool thumbnail_failure_store(const char* book_id, const char* stage) {
    char path[96];
    if (!marker_path(book_id, path, sizeof(path), true)) return false;
    FILE* file = fopen(path, "wb");
    if (!file) return false;
    const int written = fprintf(file, "version=1\nstage=%s\n",
                                stage && stage[0] ? stage : "unknown");
    const int close_status = fclose(file);
    const bool ok = written > 0 && close_status == 0;
    Serial.printf("thumbnail: negative cache WRITE id=%s stage=%s status=%s\n",
                  book_id, stage ? stage : "unknown", ok ? "ok" : "fail");
    return ok;
}
