#pragma once

#include "screenshot_timestamps.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#ifdef ARDUINO
#include <esp32-hal-psram.h>
#endif

// Catalogue only the requested directory in PSRAM. Scan in short slices, then
// sort once: book folders by their native mtime, screenshots by file mtime.
class ScreenshotBrowser {
public:
    static constexpr unsigned kPageEntries = 256;
    static constexpr unsigned kPageReads = 4096;
    static constexpr uint32_t kPageMs = 250;
    static constexpr uint32_t kIdleMs = 120000;
    enum Error { OK, INVALID, EXPIRED, STORAGE };
    using Resize = void* (*)(void*, size_t);
    explicit ScreenshotBrowser(const char* root, Resize resize = resize_default)
        : root_(root), resize_(resize) {}
    ~ScreenshotBrowser() { clear(); }

    static bool component_allowed(const char* name) {
        if (!name || !*name || strlen(name) > 255 ||
            !strcmp(name, ".") || !strcmp(name, "..")) return false;
        for (const unsigned char* p = (const unsigned char*)name; *p; ++p)
            if (*p < 32 || *p == '/' || *p == '\\') return false;
        return true;
    }
    static bool png_name(const char* name) {
        const char* dot = name ? strrchr(name, '.') : nullptr;
        return component_allowed(name) && dot && !strcasecmp(dot, ".png");
    }
    void clear() { for (auto& slot : slots_) close(slot); }
    void cancel() { if (active_) close(*active_); active_ = nullptr; }
    void expire(uint32_t now) {
        for (auto& slot : slots_)
            if (slot.id && uint32_t(now - slot.at) >= kIdleMs) close(slot);
    }

    // nullptr selects book folders; "" selects legacy root-level screenshots.
    Error begin(const char* book, uint32_t cursor, uint32_t now, time_t fallback_time = 0) {
        expire(now);
        active_ = nullptr;
        if (book && *book && !component_allowed(book)) return INVALID;
        if (cursor) {
            for (auto& slot : slots_)
                if (slot.id == cursor && slot.books == (book == nullptr) &&
                    !strcmp(slot.book, book ? book : "")) active_ = &slot;
            if (!active_) return EXPIRED;
        } else {
            for (auto& slot : slots_) if (!slot.id) { active_ = &slot; break; }
            if (!active_) {
                active_ = &slots_[0];
                for (auto& slot : slots_)
                    if (uint32_t(now - slot.at) > uint32_t(now - active_->at)) active_ = &slot;
            }
            close(*active_);
            active_->books = book == nullptr;
            snprintf(active_->book, sizeof(active_->book), "%s", book ? book : "");
            char path[800];
            make_path(*active_, nullptr, path, sizeof(path));
            errno = 0;
            active_->dir = opendir(path);
            if (!active_->dir && errno != ENOENT) return STORAGE;
        }
        do { ++sequence_; } while (!sequence_);
        active_->id = sequence_; // a lost response requires an explicit reload
        active_->at = now;
        active_->fallback_time = fallback_time;
        return OK;
    }

    struct Result { uint32_t next; bool failed; bool scanning; };
    template<class Clock, class Emit, class Yield>
    Result read(Clock clock, Emit emit, Yield pause) {
        if (!active_) return {0, true, false};
        Slot& slot = *active_;
        const uint32_t started = clock();
        for (unsigned reads = 0; !slot.sorted && reads < kPageReads; ++reads) {
            // Only folders without valid native dates need a one-time child
            // scan. Normal root enumeration never visits another book's PNGs.
            if (slot.repair) {
                if (!repair_step(slot)) { close(slot); return {0, true, false}; }
            } else {
                errno = 0;
                dirent* entry = slot.dir ? readdir(slot.dir) : nullptr;
                if (!entry) {
                    if (slot.dir && errno) { close(slot); return {0, true, false}; }
                    if (slot.dir) closedir(slot.dir);
                    slot.dir = nullptr;
                    if (slot.count > 1) qsort(slot.entries, slot.count, sizeof(Entry), compare);
                    slot.sorted = true;
                    break;
                }
                if (!scan_entry(slot, entry)) { close(slot); return {0, true, false}; }
            }
            if ((reads & 15U) == 15U) pause();
            if (uint32_t(clock() - started) >= kPageMs) break;
        }
        if (!slot.sorted) { slot.at = clock(); return {slot.id, false, true}; }
        unsigned emitted = 0;
        while (slot.position < slot.count && emitted++ < kPageEntries) {
            const Entry& entry = slot.entries[slot.position++];
            if (!emit(entry.name, entry.modified)) { close(slot); return {0, true, false}; }
            if ((emitted & 15U) == 0) pause();
            if (uint32_t(clock() - started) >= kPageMs) break;
        }
        if (slot.position == slot.count) { close(slot); return {0, false, false}; }
        slot.at = clock();
        return {slot.id, false, false};
    }
private:
    struct Entry { char name[256]; time_t modified; };
    struct Slot {
        DIR* dir = nullptr;
        DIR* repair = nullptr;
        Entry* entries = nullptr;
        size_t count = 0, capacity = 0, position = 0;
        uint32_t id = 0, at = 0;
        time_t fallback_time = 0, newest = 0;
        bool books = false, legacy = false, sorted = false;
        char book[256] = {}, repair_book[256] = {};
    };
    static void* resize_default(void* pointer, size_t size) {
#ifdef ARDUINO
        return ps_realloc(pointer, size);
#else
        return realloc(pointer, size);
#endif
    }
    void make_path(const Slot& slot, const char* name, char* out, size_t size) const {
        snprintf(out, size, "%s%s%s%s%s", root_, slot.book[0] ? "/" : "", slot.book,
                 name ? "/" : "", name ? name : "");
    }
    bool append(Slot& slot, const char* name, time_t modified) {
        if (slot.count == slot.capacity) {
            const size_t capacity = slot.capacity ? slot.capacity * 2 : 64;
            if (capacity > SIZE_MAX / sizeof(Entry)) return false;
            auto* grown = static_cast<Entry*>(resize_(slot.entries, capacity * sizeof(Entry)));
            if (!grown) return false; // report OOM, never truncate a successful list
            slot.entries = grown;
            slot.capacity = capacity;
        }
        Entry& item = slot.entries[slot.count++];
        snprintf(item.name, sizeof(item.name), "%s", name);
        item.modified = screenshot_timestamp_valid(modified) ? modified : 0;
        return true;
    }
    static int compare(const void* lhs, const void* rhs) {
        const Entry& a = *static_cast<const Entry*>(lhs);
        const Entry& b = *static_cast<const Entry*>(rhs);
        // The legacy root group follows the actual book folders.
        if ((!a.name[0]) != (!b.name[0])) return a.name[0] ? -1 : 1;
        if (a.modified != b.modified) return a.modified > b.modified ? -1 : 1;
        const int folded = strcasecmp(b.name, a.name);
        return folded ? folded : strcmp(b.name, a.name);
    }
    bool scan_entry(Slot& slot, const dirent* entry) {
        const char* name = entry->d_name;
        if (!component_allowed(name)) return true;
        if (!slot.books && !png_name(name)) return true;
        char path[800];
        make_path(slot, name, path, sizeof(path));
        struct stat st = {};
        if (stat(path, &st)) return false;
        if (slot.books && S_ISDIR(st.st_mode)) {
            if (screenshot_timestamp_valid(st.st_mtime)) return append(slot, name, st.st_mtime);
            snprintf(slot.repair_book, sizeof(slot.repair_book), "%s", name);
            slot.newest = 0;
            slot.repair = opendir(path);
            return slot.repair != nullptr;
        }
        if (!S_ISREG(st.st_mode) || !png_name(name)) return true;
        if (!slot.books) return append(slot, name, st.st_mtime);
        if (slot.legacy) return true;
        slot.legacy = true;
        return append(slot, "", 0);
    }
    bool repair_step(Slot& slot) {
        errno = 0;
        dirent* entry = readdir(slot.repair);
        if (entry) {
            if (!png_name(entry->d_name)) return true;
            char path[800];
            snprintf(path, sizeof(path), "%s/%s/%s", root_, slot.repair_book, entry->d_name);
            struct stat st = {};
            if (stat(path, &st)) return false;
            if (S_ISREG(st.st_mode) && screenshot_timestamp_valid(st.st_mtime) && st.st_mtime > slot.newest)
                slot.newest = st.st_mtime;
            return true;
        }
        if (errno) return false;
        closedir(slot.repair);
        slot.repair = nullptr;
        time_t modified = slot.newest ? slot.newest : slot.fallback_time;
        if (screenshot_timestamp_valid(modified)) {
            char path[800];
            snprintf(path, sizeof(path), "%s/%s", root_, slot.repair_book);
            if (!screenshot_write_timestamp(path, modified)) return false;
            struct stat st = {};
            if (stat(path, &st)) return false;
            modified = st.st_mtime;
        }
        return append(slot, slot.repair_book, modified);
    }
    static void close(Slot& slot) {
        if (slot.dir) closedir(slot.dir);
        if (slot.repair) closedir(slot.repair);
        free(slot.entries);
        slot = Slot{};
    }
    const char* root_;
    Resize resize_;
    Slot slots_[4];
    Slot* active_ = nullptr;
    uint32_t sequence_ = 0;
};
