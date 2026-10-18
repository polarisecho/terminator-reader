#include "reader_storage.h"
#include "loading_ui.h"

#include <Arduino.h>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

namespace {

constexpr uint32_t STATE_MAGIC = 0x31534452U; // "RDS1"
constexpr uint32_t STATS_MAGIC = 0x31535452U; // "RTS1"
constexpr uint32_t OPEN_MAGIC = 0x314E504FU;  // "OPN1"
constexpr uint32_t DAILY_MAGIC = 0x31594452U; // "RDY1"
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

struct DailyFile {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    ReaderDailyRecord record;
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

bool cache_path_is_under(const char* path, const char* root) {
    const size_t length = strlen(root);
    return strncmp(path, root, length) == 0 &&
           (path[length] == '/' || path[length] == 0);
}

bool remove_cache_tree(const char* path, const char* allowed_root) {
    if (!cache_path_is_under(path, allowed_root) ||
        strcmp(path, allowed_root) == 0) return false;
    struct stat st = {};
    if (stat(path, &st) != 0) return true;
    if (!S_ISDIR(st.st_mode)) return remove(path) == 0;
    DIR* dir = opendir(path);
    if (!dir) return false;
    bool ok = true;
    struct dirent* entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) continue;
        char child[640];
        const int count = snprintf(child, sizeof(child), "%s/%s", path,
                                   entry->d_name);
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(child) ||
            !remove_cache_tree(child, allowed_root)) ok = false;
    }
    closedir(dir);
    return rmdir(path) == 0 && ok;
}

bool clear_cache_children(const char* root) {
    DIR* dir = opendir(root);
    if (!dir) return true;
    bool ok = true;
    struct dirent* entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) continue;
        char child[640];
        const int count = snprintf(child, sizeof(child), "%s/%s", root,
                                   entry->d_name);
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(child) ||
            !remove_cache_tree(child, root)) ok = false;
    }
    closedir(dir);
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

bool valid_book_id(const char* id) {
    if (!id || strlen(id) != 16) return false;
    for (int i = 0; i < 16; ++i)
        if (!isxdigit(static_cast<unsigned char>(id[i]))) return false;
    return true;
}

bool load_daily_file(const char* path, ReaderDailyRecord* out) {
    DailyFile disk = {};
    if (!read_exact(path, &disk, sizeof(disk)) ||
        disk.magic != DAILY_MAGIC || disk.version != STORAGE_VERSION ||
        disk.size != sizeof(DailyFile) ||
        disk.checksum != checksum32(&disk, offsetof(DailyFile, checksum)) ||
        !valid_book_id(disk.record.book_id)) return false;
    disk.record.title[sizeof(disk.record.title) - 1] = 0;
    disk.record.filename[sizeof(disk.record.filename) - 1] = 0;
    *out = disk.record;
    return true;
}

struct SyncAck {
    uint32_t user_id;
    uint32_t day_number;
    uint64_t seconds;
    uint32_t checksum;
};

bool sync_ack_path(uint32_t user_id, const char* device_id,
                   const ReaderDailyRecord& record, char* path, size_t size) {
    if (!user_id || !device_id || strlen(device_id) != 12) return false;
    for (const char* p = device_id; *p; ++p)
        if (!isdigit(static_cast<unsigned char>(*p)) && (*p < 'A' || *p > 'F')) return false;
    if (!valid_book_id(record.book_id)) return false;
    snprintf(path, size, "/sdcard/t2/data/reading-sync/%s/%lu/%s/%lu.bin", device_id,
             static_cast<unsigned long>(user_id), record.book_id,
             static_cast<unsigned long>(record.day_number));
    return true;
}

bool already_synced(uint32_t user_id, const char* device_id, const ReaderDailyRecord& record) {
    char path[256];
    if (!sync_ack_path(user_id, device_id, record, path, sizeof(path))) return false;
    SyncAck ack = {};
    return read_exact(path, &ack, sizeof(ack)) && ack.user_id == user_id &&
        ack.day_number == record.day_number && ack.seconds >= record.reading_seconds &&
        ack.checksum == checksum32(&ack, offsetof(SyncAck, checksum));
}

int compare_days_desc(const void* lhs, const void* rhs) {
    const uint32_t a = *static_cast<const uint32_t*>(lhs);
    const uint32_t b = *static_cast<const uint32_t*>(rhs);
    return a == b ? 0 : (a > b ? -1 : 1);
}

int compare_records_desc(const void* lhs, const void* rhs) {
    const ReaderDailyRecord* a =
        static_cast<const ReaderDailyRecord*>(lhs);
    const ReaderDailyRecord* b =
        static_cast<const ReaderDailyRecord*>(rhs);
    if (a->day_number != b->day_number)
        return a->day_number > b->day_number ? -1 : 1;
    return strcmp(a->title, b->title);
}

} // namespace

void reader_storage_set_secondary(bool secondary) {
    g_secondary = secondary;
}

bool reader_storage_is_secondary() { return g_secondary; }

bool reader_storage_clear_all_caches() {
    const bool main_ok = clear_cache_children("/sdcard/temp/reader");
    const bool render_ok = clear_cache_children("/sdcard/temp/temp/reader");
    Serial.printf("reader-storage: clear caches main=%d render=%d\n",
                  main_ok ? 1 : 0, render_ok ? 1 : 0);
    return main_ok && render_ok;
}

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

bool reader_storage_daily_add(const char* book_id, uint32_t day_number,
                              uint64_t seconds, const char* title,
                              const char* filename) {
    if (g_secondary || !valid_book_id(book_id) || !seconds ||
        !day_number) return false;

    char dir[512], path[544], backup[576];
    snprintf(dir, sizeof(dir), "/sdcard/t2/data/reading-days/%lu",
             static_cast<unsigned long>(day_number));
    snprintf(path, sizeof(path), "%s/%s.bin", dir, book_id);

    ReaderDailyRecord record = {};
    if (!load_daily_file(path, &record)) {
        snprintf(backup, sizeof(backup), "%s.bak", path);
        load_daily_file(backup, &record);
    }
    if (record.day_number != day_number ||
        strcmp(record.book_id, book_id) != 0) record = {};
    record.day_number = day_number;
    record.reading_seconds += seconds;
    strncpy(record.book_id, book_id, sizeof(record.book_id) - 1);
    if (title && title[0])
        strncpy(record.title, title, sizeof(record.title) - 1);
    if (filename && filename[0])
        strncpy(record.filename, filename, sizeof(record.filename) - 1);

    DailyFile disk = {};
    disk.magic = DAILY_MAGIC;
    disk.version = STORAGE_VERSION;
    disk.size = sizeof(DailyFile);
    disk.record = record;
    disk.checksum = checksum32(&disk, offsetof(DailyFile, checksum));
    return atomic_write(path, &disk, sizeof(disk));
}

static int sync_record_order(const void* lhs, const void* rhs) {
    const auto& a = *static_cast<const ReaderDailyRecord*>(lhs);
    const auto& b = *static_cast<const ReaderDailyRecord*>(rhs);
    if (a.day_number != b.day_number) return a.day_number > b.day_number ? -1 : 1;
    return strcmp(a.book_id, b.book_id);
}

static size_t daily_load(ReaderDailyRecord* records, size_t capacity,
                         uint64_t minimum_seconds, uint32_t pending_user, const char* device_id,
                         bool full = false, const ReaderDailyRecord* after = nullptr) {
    if (!records || capacity == 0) return 0;
    const char* root = "/sdcard/t2/data/reading-days";
    DIR* dir = opendir(root);
    if (!dir) return 0;

    // 4096 reading days is over eleven years and keeps stack use bounded.
    constexpr size_t MAX_DAYS = 4096;
    uint32_t* days = static_cast<uint32_t*>(
        ps_malloc(MAX_DAYS * sizeof(uint32_t)));
    if (!days) {
        closedir(dir);
        return 0;
    }
    size_t day_count = 0;
    for (dirent* entry = readdir(dir); entry; entry = readdir(dir)) {
        if (day_count >= MAX_DAYS || !isdigit(
                static_cast<unsigned char>(entry->d_name[0]))) continue;
        char* end = nullptr;
        const unsigned long value = strtoul(entry->d_name, &end, 10);
        if (end && *end == 0 && value > 0 && value <= UINT32_MAX)
            days[day_count++] = static_cast<uint32_t>(value);
    }
    closedir(dir);
    qsort(days, day_count, sizeof(uint32_t), compare_days_desc);

    size_t count = 0;
    for (size_t d = 0; d < day_count && (full || count < capacity); ++d) {
        char day_path[512];
        snprintf(day_path, sizeof(day_path), "%s/%lu", root,
                 static_cast<unsigned long>(days[d]));
        DIR* day_dir = opendir(day_path);
        if (!day_dir) continue;
        for (dirent* entry = readdir(day_dir); entry && (full || count < capacity);
             entry = readdir(day_dir)) {
            const size_t len = strlen(entry->d_name);
            const bool backup_only = len == 24 && strcmp(entry->d_name + 16, ".bin.bak") == 0;
            if (!backup_only && (len != 20 || strcmp(entry->d_name + 16, ".bin") != 0))
                continue;
            char filename[21];
            memcpy(filename, entry->d_name, 20); filename[20] = 0;
            char path[544];
            snprintf(path, sizeof(path), "%s/%s", day_path, filename);
            struct stat st = {};
            if (backup_only && stat(path, &st) == 0) continue;
            ReaderDailyRecord record = {};
            bool loaded = load_daily_file(path, &record);
            if (!loaded) {
                char backup[576];
                snprintf(backup, sizeof(backup), "%s.bak", path);
                loaded = load_daily_file(backup, &record);
            }
            if (loaded && record.day_number == days[d] &&
                record.reading_seconds >= minimum_seconds &&
                (!pending_user || !already_synced(pending_user, device_id, record))) {
                if (!full) records[count++] = record;
                else if (!after || sync_record_order(&record, after) > 0) {
                    // Keep the next bounded batch in stable day/book order,
                    // independent of FAT directory order and display titles.
                    if (count < capacity) records[count++] = record;
                    else if (sync_record_order(&record, &records[count - 1]) < 0)
                        records[count - 1] = record;
                    else continue;
                    qsort(records, count, sizeof(ReaderDailyRecord), sync_record_order);
                }
            }
        }
        closedir(day_dir);
    }
    free(days);
    qsort(records, count, sizeof(ReaderDailyRecord), full ? sync_record_order : compare_records_desc);
    return count;
}

size_t reader_storage_daily_load(ReaderDailyRecord* records, size_t capacity,
                                uint64_t minimum_seconds) {
    return daily_load(records, capacity, minimum_seconds, 0, nullptr);
}
size_t reader_storage_daily_pending(uint32_t user_id, const char* device_id,
                                    ReaderDailyRecord* records,
                                    size_t capacity) {
    return user_id ? daily_load(records, capacity, 0, user_id, device_id) : 0;
}
size_t reader_storage_daily_full(ReaderDailyRecord* records, size_t capacity,
                                 const ReaderDailyRecord* after) {
    return daily_load(records, capacity, 0, 0, nullptr, true, after);
}
bool reader_storage_daily_ack(uint32_t user_id, const char* device_id,
                              const ReaderDailyRecord& record) {
    char path[256];
    if (!user_id || !sync_ack_path(user_id, device_id, record, path, sizeof(path))) return false;
    SyncAck ack = {};
    ack.user_id = user_id;
    ack.day_number = record.day_number;
    ack.seconds = record.reading_seconds;
    ack.checksum = checksum32(&ack, offsetof(SyncAck, checksum));
    return atomic_write(path, &ack, sizeof(ack));
}
