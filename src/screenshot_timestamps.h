#pragma once

#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <utime.h>

inline bool screenshot_timestamp_valid(time_t value) {
    return value >= static_cast<time_t>(1577836800); // Do not use dates before 2020
}

inline void screenshot_date_key(time_t value, char out[16]) {
    struct tm local = {};
#ifdef _WIN32
    const bool converted = localtime_s(&local, &value) == 0;
#else
    const bool converted = localtime_r(&value, &local) != nullptr;
#endif
    if (!screenshot_timestamp_valid(value) || !converted ||
        !strftime(out, 16, "%Y%m%d", &local)) strcpy(out, "unknown");
}

// ESP-IDF's FAT VFS maps utime() to f_utime(), including directory entries.
// Store FAT's two-second resolution explicitly; no sidecar metadata is used.
inline bool screenshot_write_timestamp(const char* path, time_t value) {
    if (!screenshot_timestamp_valid(value)) return false;
    utimbuf times = {};
    times.actime = times.modtime = value - value % 2;
    return utime(path, &times) == 0;
}

inline bool screenshot_stamp_saved(const char* path, time_t value) {
    if (!path || strlen(path) >= 640) return false;
    char directory[640];
    strcpy(directory, path);
    char* slash = strrchr(directory, '/');
    if (!slash || slash == directory) return false;
    *slash = 0;
    const bool file_ok = screenshot_write_timestamp(path, value);
    const bool directory_ok = screenshot_write_timestamp(directory, value);
    return file_ok && directory_ok;
}
