#include "reader_storage.h"
#include "loading_ui.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

namespace {

constexpr uint32_t STATE_MAGIC = 0x31534452U; // "RDS1"
constexpr uint32_t STATS_MAGIC = 0x31535452U; // "RTS1"
constexpr uint32_t OPEN_MAGIC = 0x314E504FU;  // "OPN1"
constexpr uint16_t STORAGE_VERSION = 1;
constexpr uint32_t BOOKMARK_EMPTY = 0xffffffffU;
constexpr size_t HASH_WINDOW = 64U * 1024U;
bool g_secondary = false;

const char* data_root() {
    return g_secondary ? "/sdcard/t2/data/s2" : "/sdcard/t2/data";
}

#pragma pack(push, 1)
struct StateFile {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    ReaderPersistentState state;
    uint32_t checksum;
};

struct StatsFile {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint64_t total_seconds;
    uint32_t checksum;
};

struct OpenFile {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint64_t order;
    uint64_t opened_at;
    uint32_t checksum;
};
#pragma pack(pop)

uint32_t checksum32(const void* data, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t hash = 2166136261U;
    while (size--) {
        hash ^= *p++;
        hash *= 16777619U;
    }
    return hash;
}

uint64_t hash64_update(uint64_t hash, const void* data, size_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    while (size--) {
        hash ^= *p++;
        hash *= 1099511628211ULL;
    }
    return hash;
}

bool mkdir_p(const char* path) {
    if (!path || strncmp(path, "/sdcard/", 8) != 0) return false;
    char temp[512];
    if (strlen(path) >= sizeof(temp)) return false;
    strcpy(temp, path);
    for (char* p = temp + 8; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        struct stat st = {};
        if (stat(temp, &st) != 0 && mkdir(temp, 0755) != 0) return false;
        *p = '/';
    }
    struct stat st = {};
    return stat(temp, &st) == 0 || mkdir(temp, 0755) == 0;
}

bool ensure_parent(const char* path) {
    char parent[512];
    if (!path || strlen(path) >= sizeof(parent)) return false;
    strcpy(parent, path);
    char* slash = strrchr(parent, '/');
    if (!slash) return false;
    *slash = 0;
    return mkdir_p(parent);
}

bool atomic_write(const char* path, const void* data, size_t size) {
    if (!ensure_parent(path)) return false;
    char fresh[544], backup[544];
    snprintf(fresh, sizeof(fresh), "%s.new", path);
    snprintf(backup, sizeof(backup), "%s.bak", path);

    FILE* file = fopen(fresh, "wb");
    if (!file) return false;
    const bool wrote = fwrite(data, 1, size, file) == size;
    const bool closed = fclose(file) == 0;
    if (!wrote || !closed) {
        remove(fresh);
        return false;
    }

    remove(backup);
    const bool had_old = rename(path, backup) == 0;
    if (rename(fresh, path) != 0) {
        if (had_old) rename(backup, path);
        remove(fresh);
        return false;
    }
    // Retain the previous valid slot. load() uses it when the primary slot is
    // damaged by a later interrupted SD write.
    return true;
}

bool read_exact(const char* path, void* data, size_t size) {
    FILE* file = fopen(path, "rb");
    if (!file) return false;
    const bool ok = fread(data, 1, size, file) == size;
    fclose(file);
    return ok;
}

bool load_state_file(const char* path, ReaderPersistentState* out) {
    StateFile disk = {};
    if (!read_exact(path, &disk, sizeof(disk)) ||
        disk.magic != STATE_MAGIC || disk.version != STORAGE_VERSION ||
        disk.size != sizeof(StateFile) ||
        disk.checksum != checksum32(&disk, offsetof(StateFile, checksum))) {
        return false;
    }
    *out = disk.state;
    return true;
}

} // namespace

void reader_storage_set_secondary(bool secondary) {
    g_secondary = secondary;
}

bool reader_storage_is_secondary() { return g_secondary; }

bool reader_storage_book_id(const char* source_path, uint64_t* out_id,
                            char out_hex[17]) {
    if (!source_path || !out_id || !out_hex) return false;
    struct stat source = {};
    if (stat(source_path, &source) != 0 || source.st_size < 0) return false;
    FILE* file = fopen(source_path, "rb");
    if (!file) return false;

    uint8_t* buffer = static_cast<uint8_t*>(malloc(16U * 1024U));
    if (!buffer) {
        fclose(file);
        return false;
    }

    const uint64_t file_size = static_cast<uint64_t>(source.st_size);
    uint64_t hash = 1469598103934665603ULL;
    hash = hash64_update(hash, &file_size, sizeof(file_size));
    uint64_t starts[3] = {0, file_size > HASH_WINDOW ?
                              (file_size - HASH_WINDOW) / 2 : 0,
                          file_size > HASH_WINDOW ? file_size - HASH_WINDOW : 0};
    uint64_t previous = UINT64_MAX;
    bool ok = true;
    for (uint64_t start : starts) {
        if (start == previous) continue;
        previous = start;
        if (fseek(file, static_cast<long>(start), SEEK_SET) != 0) {
            ok = false;
            break;
        }
        uint64_t remaining = file_size - start;
        if (remaining > HASH_WINDOW) remaining = HASH_WINDOW;
        hash = hash64_update(hash, &start, sizeof(start));
        while (remaining > 0) {
            loading_ui_poll();
            const size_t want = remaining > 16U * 1024U
                ? 16U * 1024U : static_cast<size_t>(remaining);
            const size_t got = fread(buffer, 1, want, file);
            if (got != want) {
                ok = false;
                break;
            }
            hash = hash64_update(hash, buffer, got);
            remaining -= got;
        }
        if (!ok) break;
    }
    free(buffer);
    fclose(file);
    if (!ok) return false;

    *out_id = hash;
    snprintf(out_hex, 17, "%016llx", static_cast<unsigned long long>(hash));
    return true;
}

bool reader_storage_cache_dir(const char* book_id, char* out, size_t out_size) {
    if (!book_id || strlen(book_id) != 16 || !out || out_size == 0) return false;
    const int n = snprintf(out, out_size, "/sdcard/temp/reader/%s", book_id);
    return n > 0 && static_cast<size_t>(n) < out_size;
}

bool reader_storage_state_load(const char* book_id,
                               ReaderPersistentState* out_state) {
    if (!book_id || !out_state) return false;
    char path[512], backup[544];
    snprintf(path, sizeof(path), "%s/books/%s/state.bin",
             data_root(), book_id);
    if (load_state_file(path, out_state)) return true;
    snprintf(backup, sizeof(backup), "%s.bak", path);
    return load_state_file(backup, out_state);
}

bool reader_storage_state_save(const char* book_id,
                               const ReaderPersistentState& state) {
    if (!book_id) return false;
    char path[512];
    snprintf(path, sizeof(path), "%s/books/%s/state.bin",
             data_root(), book_id);
    StateFile disk = {};
    disk.magic = STATE_MAGIC;
    disk.version = STORAGE_VERSION;
    disk.size = sizeof(StateFile);
    disk.state = state;
    disk.checksum = checksum32(&disk, offsetof(StateFile, checksum));
    return atomic_write(path, &disk, sizeof(disk));
}

uint64_t reader_storage_open_order_load(const char* book_id) {
    if (!book_id || strlen(book_id) != 16) return 0;
    char path[512];
    snprintf(path, sizeof(path), "%s/books/%s/opened.bin",
             data_root(), book_id);
    OpenFile disk = {};
    if (!read_exact(path, &disk, sizeof(disk)) || disk.magic != OPEN_MAGIC ||
        disk.version != STORAGE_VERSION || disk.size != sizeof(OpenFile) ||
        disk.checksum != checksum32(&disk, offsetof(OpenFile, checksum)))
        return 0;
    return disk.order;
}

uint64_t reader_storage_open_time_load(const char* book_id) {
    if (!book_id || strlen(book_id) != 16) return 0;
    char path[512];
    snprintf(path, sizeof(path), "%s/books/%s/opened.bin",
             data_root(), book_id);
    OpenFile disk = {};
    if (!read_exact(path, &disk, sizeof(disk)) || disk.magic != OPEN_MAGIC ||
        disk.version != STORAGE_VERSION || disk.size != sizeof(OpenFile) ||
        disk.checksum != checksum32(&disk, offsetof(OpenFile, checksum)))
        return 0;
    return disk.opened_at;
}

bool reader_storage_mark_opened(const char* book_id, uint64_t opened_at,
                                uint64_t* out_order) {
    if (!book_id || strlen(book_id) != 16) return false;
    char sequence_path[512];
    snprintf(sequence_path, sizeof(sequence_path), "%s/open-sequence.bin",
             data_root());
    OpenFile sequence = {};
    if (!read_exact(sequence_path, &sequence, sizeof(sequence)) ||
        sequence.magic != OPEN_MAGIC || sequence.version != STORAGE_VERSION ||
        sequence.size != sizeof(OpenFile) ||
        sequence.checksum != checksum32(&sequence,
                                        offsetof(OpenFile, checksum))) {
        sequence.magic = OPEN_MAGIC;
        sequence.version = STORAGE_VERSION;
        sequence.size = sizeof(OpenFile);
        sequence.order = 0;
        sequence.opened_at = 0;
    }
    ++sequence.order;
    sequence.checksum = checksum32(&sequence, offsetof(OpenFile, checksum));
    if (!atomic_write(sequence_path, &sequence, sizeof(sequence))) return false;

    char path[512];
    snprintf(path, sizeof(path), "%s/books/%s/opened.bin",
             data_root(), book_id);
    OpenFile marker = sequence;
    marker.opened_at = opened_at;
    marker.checksum = checksum32(&marker, offsetof(OpenFile, checksum));
    if (!atomic_write(path, &marker, sizeof(marker))) return false;
    if (out_order) *out_order = marker.order;
    return true;
}

uint64_t reader_storage_total_time_load() {
    char primary[512], backup[544];
    snprintf(primary, sizeof(primary), "%s/stats.bin", data_root());
    snprintf(backup, sizeof(backup), "%s.bak", primary);
    const char* paths[] = {primary, backup};
    StatsFile disk = {};
    for (const char* path : paths) {
        if (read_exact(path, &disk, sizeof(disk)) && disk.magic == STATS_MAGIC &&
            disk.version == STORAGE_VERSION && disk.size == sizeof(StatsFile) &&
            disk.checksum == checksum32(&disk, offsetof(StatsFile, checksum))) {
            return disk.total_seconds;
        }
    }
    return 0;
}

bool reader_storage_total_time_save(uint64_t seconds) {
    StatsFile disk = {};
    disk.magic = STATS_MAGIC;
    disk.version = STORAGE_VERSION;
    disk.size = sizeof(StatsFile);
    disk.total_seconds = seconds;
    disk.checksum = checksum32(&disk, offsetof(StatsFile, checksum));
    char path[512];
    snprintf(path, sizeof(path), "%s/stats.bin", data_root());
    return atomic_write(path, &disk, sizeof(disk));
}
