#include "reader_storage.h"
#include "loading_ui.h"

#include <Arduino.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

uint32_t checksum32(const void* data, size_t size, uint32_t hash = 2166136261U) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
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

constexpr uint32_t SLOT_MAGIC = 0x31534c52U;
struct StorageSlot {
    uint32_t magic, generation, size, checksum;
};

void slot_path(char (&out)[576], const char* path, int slot) {
    snprintf(out, sizeof(out), "%s.slot%d", path, slot);
}

uint32_t read_slot(const char* path, size_t size, void* data = nullptr) {
    FILE* file = fopen(path, "rb");
    if (!file) return 0;
    StorageSlot header = {};
    bool ok = fread(&header, sizeof(header), 1, file) == 1 &&
              header.magic == SLOT_MAGIC && header.generation && header.size == size;
    uint32_t checksum = checksum32(&header, offsetof(StorageSlot, checksum));
    uint8_t scratch[128];
    for (size_t offset = 0; ok && offset < size;) {
        const size_t count = size - offset < sizeof(scratch) ? size - offset : sizeof(scratch);
        void* dest = data ? static_cast<uint8_t*>(data) + offset : scratch;
        ok = fread(dest, 1, count, file) == count;
        if (ok) checksum = checksum32(dest, count, checksum);
        offset += count;
    }
    ok = ok && checksum == header.checksum && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    return ok ? header.generation : 0;
}

int newest_slot(const char* path, size_t size, uint32_t& generation) {
    char slot[576];
    slot_path(slot, path, 0);
    const uint32_t a = read_slot(slot, size);
    slot_path(slot, path, 1);
    const uint32_t b = read_slot(slot, size);
    if (!a && !b) { generation = 0; return -1; }
    const bool newer_b = b && (!a || static_cast<int32_t>(b - a) > 0);
    generation = newer_b ? b : a;
    return newer_b ? 1 : 0;
}

bool slots_exist(const char* path) {
    char slot[576];
    struct stat st = {};
    slot_path(slot, path, 0);
    if (stat(slot, &st) == 0) return true;
    slot_path(slot, path, 1);
    return stat(slot, &st) == 0;
}

bool atomic_write(const char* path, const void* data, size_t size) {
    if (!ensure_parent(path)) return false;
    uint32_t generation;
    const int active = newest_slot(path, size, generation);
    char target[576];
    slot_path(target, path, active == 0 ? 1 : 0);
    StorageSlot header = {SLOT_MAGIC, generation == UINT32_MAX ? 1 : generation + 1,
                          static_cast<uint32_t>(size), 0};
    const uint32_t checksum = checksum32(&header, offsetof(StorageSlot, checksum));
    header.checksum = checksum32(data, size, checksum);
    FILE* file = fopen(target, "wb");
    if (!file) return false;
    const bool written = fwrite(&header, sizeof(header), 1, file) == 1 &&
                         fwrite(data, 1, size, file) == size &&
                         fflush(file) == 0 && fsync(fileno(file)) == 0;
    const bool closed = fclose(file) == 0;
    if (written && closed && read_slot(target, size) == header.generation) return true;
    remove(target);
    return false;
}

bool read_exact(const char* path, void* data, size_t size) {
    uint32_t generation;
    const int active = newest_slot(path, size, generation);
    if (active >= 0) {
        char slot[576];
        slot_path(slot, path, active);
        if (read_slot(slot, size, data)) return true;
        slot_path(slot, path, 1 - active);
        if (read_slot(slot, size, data)) return true;
    }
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
    if (stat(path, &st) != 0) return errno == ENOENT;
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
    if (!dir) return errno == ENOENT;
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

bool clear_secondary_books(const char* folder) {
    DIR* dir = opendir(folder);
    if (!dir) return errno == ENOENT;
    bool ok = true;
    while (dirent* entry = readdir(dir)) {
        const char* name = entry->d_name;
        const char* extension = strrchr(name, '.');
        if (!extension || (strcasecmp(extension, ".txt") && strcasecmp(extension, ".epub"))) continue;
        char path[640];
        const int size = snprintf(path, sizeof(path), "%s/%s", folder, name);
        if (size <= 0 || static_cast<size_t>(size) >= sizeof(path)) {
            ok = false;
            continue;
        }
        struct stat st = {};
        if (stat(path, &st) != 0 || (S_ISREG(st.st_mode) && remove(path) != 0)) ok = false;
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

const char* reader_storage_cache_root() {
    return g_secondary ? "/sdcard/temp/reader-s2" : "/sdcard/temp/reader";
}
const char* reader_storage_render_cache_root() {
    return g_secondary ? "/sdcard/temp/temp/reader-s2" : "/sdcard/temp/temp/reader";
}
bool reader_storage_clear_caches(bool secondary) {
    const bool main_ok = clear_cache_children(secondary ? "/sdcard/temp/reader-s2" : "/sdcard/temp/reader");
    const bool render_ok = clear_cache_children(secondary ? "/sdcard/temp/temp/reader-s2" : "/sdcard/temp/temp/reader");
    const bool inline_ok = clear_cache_children(secondary ? "/sdcard/temp/epub-inline/temp/reader-s2"
                                                          : "/sdcard/temp/epub-inline/temp/reader");
    return main_ok && render_ok && inline_ok;
}
bool reader_storage_clear_all_caches() {
    const bool primary = reader_storage_clear_caches(false);
    return reader_storage_clear_caches(true) && primary;
}
bool reader_storage_clear_generated_caches() {
    return clear_cache_children("/sdcard/temp");
}
bool reader_storage_clear_s2_contents() {
    const bool inbox = clear_secondary_books("/sdcard/Books2/Inbox");
    const bool shelf = clear_secondary_books("/sdcard/Books2/Shelf");
    const bool finished = clear_secondary_books("/sdcard/Books2/Finished");
    const bool caches = reader_storage_clear_caches(true);
    return inbox && shelf && finished && caches;
}
bool reader_storage_clear_reading_data(bool secondary) {
    // Explicit allowlist: preserve card identity, credentials, config and caches.
    const char* names[] = {"books", "stats.bin", "stats.bin.bak", "stats.bin.new",
                           "stats.bin.slot0", "stats.bin.slot1",
        "reading-days", "reading-sync", "book-sync", "cloud-bookmarks"};
    bool ok = true;
    for (const char* name : names) {
        char path[256];
        snprintf(path, sizeof(path), "%s/%s", secondary ? "/sdcard/t2/data/s2" : "/sdcard/t2/data", name);
        if (!remove_cache_tree(path, secondary ? "/sdcard/t2/data/s2" : "/sdcard/t2/data")) ok = false;
    }
    return ok;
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
    const int n = snprintf(out, out_size, "%s/%s", reader_storage_cache_root(), book_id);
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
                         bool full = false, const ReaderDailyRecord* after = nullptr,
                         bool shelf_only=false,bool include_finished=false) {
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
            if (len < 20 || strncmp(entry->d_name + 16, ".bin", 4)) continue;
            const char* suffix = entry->d_name + 20;
            if (*suffix && strcmp(suffix, ".bak") && strcmp(suffix, ".slot0") &&
                strcmp(suffix, ".slot1")) continue;
            char filename[21];
            memcpy(filename, entry->d_name, 20); filename[20] = 0;
            char path[544];
            snprintf(path, sizeof(path), "%s/%s", day_path, filename);
            struct stat st = {};
            // Process each logical record once, even when legacy and slot files coexist.
            if (*suffix && stat(path, &st) == 0) continue;
            char entry_path[576];
            if (!strcmp(suffix, ".slot1") || !strcmp(suffix, ".bak")) {
                slot_path(entry_path, path, 0);
                if (stat(entry_path, &st) == 0) continue;
            }
            if (!strcmp(suffix, ".bak")) {
                slot_path(entry_path, path, 1);
                if (stat(entry_path, &st) == 0) continue;
            }
            ReaderDailyRecord record = {};
            bool loaded = load_daily_file(path, &record);
            if (!loaded) {
                char backup[576];
                snprintf(backup, sizeof(backup), "%s.bak", path);
                loaded = load_daily_file(backup, &record);
            }
            if (loaded && (!shelf_only||reader_storage_on_primary_shelf(record.book_id, include_finished)) && record.day_number == days[d] &&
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
                                    size_t capacity,bool shelf_only,bool include_finished) {
    return user_id ? daily_load(records, capacity, 0, user_id, device_id,false,nullptr,shelf_only,include_finished) : 0;
}
size_t reader_storage_daily_full(ReaderDailyRecord* records, size_t capacity,
                                 const ReaderDailyRecord* after,bool shelf_only) {
    return daily_load(records, capacity, 0, 0, nullptr, true, after,shelf_only);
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

bool reader_storage_source_id(char out[33],const char* seed) {
    const char* paths[]={"/sdcard/t2/data/source.id","/sdcard/t2/data/source.id.bak"};
    bool exists=slots_exist(paths[0]) || slots_exist(paths[1]);
    for(const char* path:paths){
        struct stat st={};if(stat(path,&st)==0)exists=true;
        char value[33]={};
        if(read_exact(path,value,33)&&value[32]==0){
            bool valid=true;for(int i=0;i<32;++i)if(!isxdigit((unsigned char)value[i]))valid=false;
            if(valid){memcpy(out,value,33);return true;}
        }
    }
    if(exists||!seed||strlen(seed)!=32)return false;
    for(int i=0;i<32;++i)if(!isxdigit((unsigned char)seed[i]))return false;
    if(!atomic_write(paths[0],seed,33)||!atomic_write(paths[0],seed,33))return false;
    memcpy(out,seed,33);return true;
}
namespace {
struct SnapshotFile {uint32_t magic;ReaderBookSnapshot snapshot;uint32_t checksum;};
bool load_snapshot(const char* path,ReaderBookSnapshot* out){
    SnapshotFile file={};
    if(!read_exact(path,&file,sizeof(file))||file.magic!=0x31504e53||
       file.checksum!=checksum32(&file,offsetof(SnapshotFile,checksum)))return false;
    *out=file.snapshot;out->book_id[16]=0;out->title[255]=0;return valid_book_id(out->book_id);
}
}
bool reader_storage_snapshot_save(const ReaderBookSnapshot& snapshot){
    if(g_secondary||!valid_book_id(snapshot.book_id))return false;
    char path[256];snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/cloud.bin",snapshot.book_id);
    ReaderBookSnapshot old={};
    if(!load_snapshot(path,&old)){char backup[272];snprintf(backup,sizeof(backup),"%s.bak",path);load_snapshot(backup,&old);}
    if(old.revision==UINT32_MAX)return false;
    SnapshotFile file={};file.magic=0x31504e53;file.snapshot=snapshot;file.snapshot.revision=old.revision+1;
    file.checksum=checksum32(&file,offsetof(SnapshotFile,checksum));return atomic_write(path,&file,sizeof(file));
}
size_t reader_storage_snapshots(ReaderBookSnapshot* out,size_t capacity,const char* after,
                               uint32_t pending_user,bool shelf_only,bool include_finished){
    DIR* dir=opendir("/sdcard/t2/data/books");if(!dir)return 0;
    size_t count=0;dirent* entry;
    while((entry=readdir(dir))){
        if(!valid_book_id(entry->d_name)||(shelf_only&&!reader_storage_on_primary_shelf(entry->d_name,include_finished))||(after&&strcmp(entry->d_name,after)<=0))continue;
        char path[256];snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/cloud.bin",entry->d_name);
        ReaderBookSnapshot value={};
        if(!load_snapshot(path,&value)){
            strcat(path,".bak");
            if(!load_snapshot(path,&value)){
                snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/state.bin",entry->d_name);
                if(!load_state_file(path,&value.state)){strcat(path,".bak");if(!load_state_file(path,&value.state))continue;}
                strcpy(value.book_id,entry->d_name);value.page_index=-1;
                for(int i=0;i<READER_BOOKMARK_COUNT;++i)value.bookmark_pages[i]=-1;
                const bool secondary=g_secondary;g_secondary=false;
                bool saved=reader_storage_snapshot_save(value);g_secondary=secondary;
                if(!saved)continue;value.revision=1;
            }
        }
        if(!value.title[0]&&shelf_only)reader_storage_primary_title(value.book_id,value.title,sizeof(value.title),include_finished);
        ReaderBookReceipt receipt={};
        if(pending_user&&reader_storage_book_receipt(pending_user,value.book_id,&receipt)&&receipt.revision>=value.revision)continue;
        size_t pos=0;while(pos<count&&strcmp(out[pos].book_id,value.book_id)<0)++pos;
        if(pos>=capacity)continue;
        if(count<capacity)++count;
        for(size_t i=count-1;i>pos;--i)out[i]=out[i-1];out[pos]=value;
    }
    closedir(dir);return count;
}
bool reader_storage_workbench_cache(ReaderWorkbenchSnapshot& snapshot, bool save) {
    const char* path = "/sdcard/t2/data/workbench.bin";
    return save ? atomic_write(path, &snapshot, sizeof(snapshot))
                : read_exact(path, &snapshot, sizeof(snapshot));
}

bool reader_storage_reset_card(){
    reader_storage_invalidate_shelf_index();
    // Exact mount root only; FAT paths contain no symlinks. Keep these root entries case-insensitively.
    DIR* dir=opendir("/sdcard");if(!dir)return false;
    bool ok=true;dirent* entry;
    while((entry=readdir(dir))){
        const char* name=entry->d_name;
        if(!strcmp(name,".")||!strcmp(name,"..")||!strcasecmp(name,"font")||!strcasecmp(name,"test"))continue;
        if(strchr(name,'/')||strchr(name,'\\')){ok=false;continue;}
        char path[640];int n=snprintf(path,sizeof(path),"/sdcard/%s",name);
        if(n<=0||(size_t)n>=sizeof(path)||!remove_cache_tree(path,"/sdcard"))ok=false;

    }
    closedir(dir);return ok;
}

bool reader_storage_apply_bookmarks(const char* book_id,const uint32_t* offsets,const uint32_t* flags){
    if(!valid_book_id(book_id))return false;
    // Never create a primary entry for an S2-only book; primary state must already exist.
    char path[256];snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/state.bin",book_id);
    ReaderPersistentState state={};
    if(!load_state_file(path,&state)){strcat(path,".bak");if(!load_state_file(path,&state))return true;}
    if(!memcmp(state.bookmark_offsets,offsets,sizeof(state.bookmark_offsets))&&!memcmp(state.bookmark_flags,flags,sizeof(state.bookmark_flags)))return true;
    memcpy(state.bookmark_offsets,offsets,sizeof(state.bookmark_offsets));memcpy(state.bookmark_flags,flags,sizeof(state.bookmark_flags));
    const bool secondary=g_secondary;g_secondary=false;bool ok=reader_storage_state_save(book_id,state);g_secondary=secondary;
    return ok;
}

size_t reader_storage_legacy_devices(uint32_t user,char (*ids)[13],size_t capacity){
    DIR* dir=opendir("/sdcard/t2/data/reading-sync");if(!dir)return 0;
    size_t count=0;dirent* entry;
    while(count<capacity&&(entry=readdir(dir))){
        if(strlen(entry->d_name)!=12)continue;bool valid=true;
        for(const char* p=entry->d_name;*p;++p)if(!isxdigit((unsigned char)*p))valid=false;
        if(!valid)continue;
        char path[128];snprintf(path,sizeof(path),"/sdcard/t2/data/reading-sync/%s/%lu",entry->d_name,(unsigned long)user);
        struct stat st={};if(stat(path,&st)||!S_ISDIR(st.st_mode))continue;
        strcpy(ids[count++],entry->d_name);
    }closedir(dir);return count;
}

bool reader_storage_bookmark_cache(uint32_t user,const char* book_id,uint32_t* offsets,uint32_t* flags,bool save){
    if(!user||!valid_book_id(book_id))return false;
    struct Cache {uint32_t offsets[5],flags[5],checksum;};Cache cache={};
    char path[256];snprintf(path,sizeof(path),"/sdcard/t2/data/cloud-bookmarks/%lu/%s.bin",(unsigned long)user,book_id);
    if(save){memcpy(cache.offsets,offsets,sizeof(cache.offsets));memcpy(cache.flags,flags,sizeof(cache.flags));cache.checksum=checksum32(&cache,offsetof(Cache,checksum));return atomic_write(path,&cache,sizeof(cache));}
    if(!read_exact(path,&cache,sizeof(cache))||cache.checksum!=checksum32(&cache,offsetof(Cache,checksum)))return false;
    memcpy(offsets,cache.offsets,sizeof(cache.offsets));memcpy(flags,cache.flags,sizeof(cache.flags));return true;
}

bool reader_storage_book_receipt(uint32_t user,const char* id,ReaderBookReceipt* receipt){
 if(!user||!valid_book_id(id)||!receipt)return false;char path[256];
 snprintf(path,sizeof(path),"/sdcard/t2/data/book-sync/%lu/%s.bin",(unsigned long)user,id);
 return read_exact(path,receipt,sizeof(*receipt))&&receipt->checksum==checksum32(receipt,offsetof(ReaderBookReceipt,checksum));
}
bool reader_storage_book_ack(uint32_t user,const ReaderBookSnapshot& book,uint64_t synced_at){
 const char* id=book.book_id;const uint32_t revision=book.revision;
 if(!user||!valid_book_id(id))return false;ReaderBookReceipt receipt={};receipt.revision=revision;receipt.synced_at=synced_at;receipt.page_index=book.page_index;receipt.total_pages=book.total_pages;receipt.reading_seconds=book.state.reading_seconds;
 receipt.checksum=checksum32(&receipt,offsetof(ReaderBookReceipt,checksum));char path[256];
 snprintf(path,sizeof(path),"/sdcard/t2/data/book-sync/%lu/%s.bin",(unsigned long)user,id);return atomic_write(path,&receipt,sizeof(receipt));
}
uint64_t reader_storage_book_updated(const char* id){
 if(!valid_book_id(id))return 0;char path[256];uint64_t stamp=0;
 snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/cloud.time",id);read_exact(path,&stamp,sizeof(stamp));return stamp;
}
bool reader_storage_book_touch(const char* id,uint64_t timestamp){
 if(g_secondary||!valid_book_id(id)||!timestamp)return false;char path[256];snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/cloud.time",id);return atomic_write(path,&timestamp,sizeof(timestamp));
}

namespace {
constexpr const char* primary_folders[] = {
    "/sdcard/Books/Inbox", "/sdcard/Books/Shelf", "/sdcard/Books/Finished"
};
struct ShelfBook { uint64_t id; char name[256]; ReaderBookLocation location; };
ShelfBook* shelf_books = nullptr;
size_t shelf_count = 0, shelf_capacity = 0;
bool shelf_valid = false, shelf_all_three = false, shelf_dirty = true;
bool shelf_has_status_folders = false, shelf_sorted_by_id = false;

bool book_in_reading_sync_scope(const ShelfBook& book, bool include_finished = false) {
    return shelf_all_three || book.location == ReaderBookLocation::Shelf ||
           (include_finished && book.location == ReaderBookLocation::Finished);
}

bool read_book_status(const char* id, ReaderBookStatus& status) {
    char path[256];
    snprintf(path, sizeof(path), "/sdcard/t2/data/book-status/%s.bin", id);
    return read_exact(path, &status, sizeof(status)) && status.revision &&
           status.location <= ReaderBookLocation::Finished;
}

bool save_book_status(const char* id, ReaderBookStatus& status,
                      ReaderBookLocation location, uint64_t changed_at) {
    if (status.revision == UINT32_MAX) return false;
    status = {changed_at, status.revision + 1, location};
    char path[256];
    snprintf(path, sizeof(path), "/sdcard/t2/data/book-status/%s.bin", id);
    return atomic_write(path, &status, sizeof(status));
}

void book_status_receipt_path(char (&path)[256], uint32_t user, const char* id) {
    snprintf(path, sizeof(path), "/sdcard/t2/data/book-sync/%lu/%s.status",
             (unsigned long)user, id);
}
}

bool reader_storage_note_book_move(const char* id, const char* folder, uint64_t rtc_time) {
    if (g_secondary || !valid_book_id(id)) return false;
    for (size_t i = 0; i < sizeof(primary_folders) / sizeof(*primary_folders); ++i) {
        if (strcmp(folder, primary_folders[i])) continue;
        ReaderBookStatus previous = {};
        if (!read_book_status(id, previous)) previous = {};
        constexpr uint64_t timezone_offset = 8 * 3600;
        const uint64_t changed_at = rtc_time > timezone_offset ? rtc_time - timezone_offset : 0;
        return save_book_status(id, previous, static_cast<ReaderBookLocation>(i), changed_at);
    }
    return false;
}

bool reader_storage_ack_book_status(uint32_t user, const ReaderBookStatusUpdate& book) {
    char path[256];
    book_status_receipt_path(path, user, book.book_id);
    return atomic_write(path, &book.status.revision, sizeof(book.status.revision));
}

bool reader_storage_pending_book_statuses(uint32_t user, ReaderBookStatusUpdate* out,
                                         size_t capacity, size_t& cursor, size_t& count) {
    count = 0;
    if (!cursor || shelf_dirty || !shelf_valid || !shelf_has_status_folders) {
        if (!reader_storage_refresh_primary_shelf(shelf_all_three, true, true)) return false;
        if (!shelf_sorted_by_id && shelf_count > 1) {
            qsort(shelf_books, shelf_count, sizeof(*shelf_books), [](const void* a, const void* b) {
                const auto& lhs = *static_cast<const ShelfBook*>(a);
                const auto& rhs = *static_cast<const ShelfBook*>(b);
                if (lhs.id != rhs.id) return lhs.id < rhs.id ? -1 : 1;
                if (lhs.location != rhs.location) return lhs.location < rhs.location ? -1 : 1;
                return strcmp(lhs.name, rhs.name);
            });
            shelf_sorted_by_id = true;
        }
        cursor = 0;
    }
    while (cursor < shelf_count && count < capacity) {
        const ShelfBook* book = &shelf_books[cursor++];
        ReaderBookStatusUpdate update = {};
        snprintf(update.book_id, sizeof(update.book_id), "%016llx", (unsigned long long)book->id);
        const bool known = read_book_status(update.book_id, update.status);
        if (!known) update.status = {};
        // Copies share a fingerprint. Prefer the last recorded location while a copy is there.
        while (cursor < shelf_count && shelf_books[cursor].id == book->id) {
            if (known && book->location != update.status.location &&
                shelf_books[cursor].location == update.status.location) book = &shelf_books[cursor];
            ++cursor;
        }
        if (!known || update.status.location != book->location) {
            // A pre-existing book or a move via a computer has no recorded event time.
            if (!save_book_status(update.book_id, update.status, book->location, 0)) return false;
        }
        char receipt[256];
        book_status_receipt_path(receipt, user, update.book_id);
        uint32_t acknowledged = 0;
        const bool synced = read_exact(receipt, &acknowledged, sizeof(acknowledged)) &&
                            acknowledged == update.status.revision;
        loading_ui_poll();
        if (synced) continue;
        snprintf(update.title, sizeof(update.title), "%s", book->name);
        if (char* extension = strrchr(update.title, '.')) *extension = 0;
        out[count++] = update;
    }
    return true;
}

void reader_storage_begin_shelf_index() {
    shelf_count = 0;
    shelf_valid = shelf_all_three = false;
    shelf_has_status_folders = shelf_sorted_by_id = false;
}

bool reader_storage_add_shelf_book(uint64_t id, const char* name, ReaderBookLocation location) {
    if (shelf_count == shelf_capacity) {
        const size_t capacity = shelf_capacity ? shelf_capacity * 2 : 64;
        auto* grown = static_cast<ShelfBook*>(ps_malloc(capacity * sizeof(ShelfBook)));
        if (!grown) return false;
        if (shelf_count) memcpy(grown, shelf_books, shelf_count * sizeof(ShelfBook));
        free(shelf_books);
        shelf_books = grown;
        shelf_capacity = capacity;
    }
    auto& book = shelf_books[shelf_count++];
    book.id = id;
    book.location = location;
    snprintf(book.name, sizeof(book.name), "%s", name);
    return true;
}

void reader_storage_finish_shelf_index() { shelf_valid = true; shelf_dirty = false; }
void reader_storage_invalidate_shelf_index() { shelf_dirty = true; }

bool reader_storage_refresh_primary_shelf(bool all_three, bool reuse, bool include_status_folders){
 const bool scan_all = all_three || include_status_folders;
 if (reuse && shelf_valid && !shelf_dirty && (!scan_all || shelf_has_status_folders)) {
  shelf_all_three=all_three;
  return true;
 }
 reader_storage_begin_shelf_index();
 struct stat root={};if(stat("/sdcard",&root)!=0)return false;
 for(size_t i=0;i<sizeof(primary_folders)/sizeof(*primary_folders);++i){
  const auto location=static_cast<ReaderBookLocation>(i);
  if(!scan_all&&location!=ReaderBookLocation::Shelf)continue;
  const char* folder=primary_folders[i];
  DIR* dir=opendir(folder);if(!dir){struct stat st={};if(stat(folder,&st)==0)return false;continue;}
  bool ok=true;dirent* e;
  while(ok&&(e=readdir(dir))){
   const char* ext=strrchr(e->d_name,'.');if(e->d_name[0]=='.'||!ext||(strcasecmp(ext,".epub")&&strcasecmp(ext,".txt")))continue;
   char path[640];int n=snprintf(path,sizeof(path),"%s/%s",folder,e->d_name);struct stat st={};
   if(n<=0||(size_t)n>=sizeof(path)||stat(path,&st)){ok=false;break;}if(!S_ISREG(st.st_mode))continue;
   uint64_t id;char hex[17];if(!reader_storage_book_id(path,&id,hex)){ok=false;break;}
   if(!reader_storage_add_shelf_book(id,e->d_name,location)){ok=false;break;}
   loading_ui_poll();
  }closedir(dir);if(!ok)return false;
 }
 shelf_all_three=all_three;
 shelf_has_status_folders=scan_all;
 reader_storage_finish_shelf_index();return true;
}
bool reader_storage_on_primary_shelf(const char* book_id,bool include_finished){
 if(!shelf_valid||!valid_book_id(book_id))return false;uint64_t id=strtoull(book_id,nullptr,16);
 for(size_t i=0;i<shelf_count;++i)if(shelf_books[i].id==id&&book_in_reading_sync_scope(shelf_books[i],include_finished))return true;return false;
}

bool reader_storage_cloud_version(uint32_t user,const char* id,uint32_t* version,bool save){
 if(!user||!valid_book_id(id)||!version)return false;
 struct Version {uint32_t value,checksum;};Version v={};char path[256];
 snprintf(path,sizeof(path),"/sdcard/t2/data/book-sync/%lu/%s.version",(unsigned long)user,id);
 if(save){v.value=*version;v.checksum=checksum32(&v,offsetof(Version,checksum));return atomic_write(path,&v,sizeof(v));}
 if(!read_exact(path,&v,sizeof(v))||v.checksum!=checksum32(&v,offsetof(Version,checksum)))return false;*version=v.value;return true;
}
bool reader_storage_restore_snapshot(uint32_t user,const ReaderBookSnapshot& remote,uint64_t now,bool overwrite){
 if(!reader_storage_on_primary_shelf(remote.book_id))return false;
 const bool secondary=g_secondary;g_secondary=false;ReaderPersistentState local={};
 bool ok=true;if(!reader_storage_state_load(remote.book_id,&local))local.book_id=strtoull(remote.book_id,nullptr,16);
 if(ok){ReaderBookSnapshot value=remote;value.state.book_id=local.book_id;
  // Downloaded time is a reference total; never add it to local daily records.
  value.state.reading_seconds=(!overwrite&&local.reading_seconds>remote.state.reading_seconds?local.reading_seconds:remote.state.reading_seconds);
  ok=reader_storage_state_save(value.book_id,value.state)&&reader_storage_snapshot_save(value);
  if(ok){char path[256];snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/cloud.bin",value.book_id);
   ok=load_snapshot(path,&value)&&reader_storage_book_ack(user,value,now)&&reader_storage_book_touch(value.book_id,now);
  }
 }
 g_secondary=secondary;return ok;
}

bool reader_storage_primary_title(const char* hex,char* out,size_t size,bool include_finished){
 if(!shelf_valid||!valid_book_id(hex)||!out||!size)return false;
 uint64_t id=strtoull(hex,nullptr,16);for(size_t i=0;i<shelf_count;++i)if(shelf_books[i].id==id&&book_in_reading_sync_scope(shelf_books[i],include_finished)){snprintf(out,size,"%s",shelf_books[i].name);return true;}
 return false;
}

size_t reader_storage_download_targets(ReaderBookSnapshot* out,size_t capacity,const char* after){
 if(!shelf_valid)return 0;size_t count=0;
 for(size_t i=0;i<shelf_count;++i){char id[17];snprintf(id,sizeof(id),"%016llx",(unsigned long long)shelf_books[i].id);
  if((after&&strcmp(id,after)<=0)||!book_in_reading_sync_scope(shelf_books[i]))continue;
  size_t pos=0;while(pos<count&&strcmp(out[pos].book_id,id)<0)++pos;if(pos<count&&!strcmp(out[pos].book_id,id))continue;if(pos>=capacity)continue;
  ReaderBookSnapshot value={};char path[256];snprintf(path,sizeof(path),"/sdcard/t2/data/books/%s/cloud.bin",id);
   if(!load_snapshot(path,&value)){strcat(path,".bak");if(!load_snapshot(path,&value)){value.state.book_id=shelf_books[i].id;value.page_index=-1;for(int m=0;m<READER_BOOKMARK_COUNT;++m){value.bookmark_pages[m]=-1;value.state.bookmark_offsets[m]=UINT32_MAX;}}}
   strcpy(value.book_id,id);if(!value.title[0])snprintf(value.title,sizeof(value.title),"%s",shelf_books[i].name);
  if(count<capacity)++count;for(size_t j=count-1;j>pos;--j)out[j]=out[j-1];out[pos]=value;
 }return count;
}
