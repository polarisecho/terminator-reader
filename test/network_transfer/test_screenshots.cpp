#include <cassert>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>
#include <utime.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// MinGW's CRT utime() rejects directories. Model the POSIX/FAT operation with
// the equivalent Windows native timestamp call for the host filesystem tests.
static int host_utime(const char* path, const utimbuf* times) {
    HANDLE handle = CreateFileA(path, FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return -1;
    ULARGE_INTEGER access, modified;
    access.QuadPart = (uint64_t(times->actime) + 11644473600ULL) * 10000000ULL;
    modified.QuadPart = (uint64_t(times->modtime) + 11644473600ULL) * 10000000ULL;
    FILETIME a = {access.LowPart, access.HighPart}, m = {modified.LowPart, modified.HighPart};
    const bool ok = SetFileTime(handle, nullptr, &a, &m) != 0;
    CloseHandle(handle);
    return ok ? 0 : -1;
}
#define utime host_utime
#endif
#include "screenshot_browser.h"

namespace fs = std::filesystem;
static uint32_t tick;
static unsigned pauses;
static uint32_t clock_ms() { return tick; }
static void pause_scan() { ++pauses; }

static time_t date(int day, int hour = 12) {
    tm local = {};
    local.tm_year = 126; local.tm_mon = 9; local.tm_mday = day;
    local.tm_hour = hour; local.tm_isdst = -1;
    return mktime(&local);
}

static std::vector<std::pair<std::string, time_t>> ordered(ScreenshotBrowser& browser,
                                                          const char* book, time_t fallback = 0) {
    std::vector<std::pair<std::string, time_t>> items;
    uint32_t cursor = 0;
    do {
        assert(browser.begin(book, cursor, tick, fallback) == ScreenshotBrowser::OK);
        const auto page = browser.read(clock_ms, [&](const char* name, time_t modified) {
            items.emplace_back(name, modified); return true;
        }, pause_scan);
        assert(!page.failed);
        cursor = page.next;
    } while (cursor);
    return items;
}

static void date_checks() {
    fs::create_directories("dated/older");
    fs::create_directories("dated/newer");
    fs::create_directories("dated/repair");
    fs::create_directories("dated/repair-empty");
    std::ofstream("dated/older/p5.png");
    std::ofstream("dated/older/p4.png");
    std::ofstream("dated/older/p3.png");
    std::ofstream("dated/older/unknown.png");
    assert(screenshot_write_timestamp("dated/older/p5.png", date(20, 18)));
    assert(screenshot_write_timestamp("dated/older/p4.png", date(20, 17)));
    assert(screenshot_write_timestamp("dated/older/p3.png", date(19)));
    utimbuf missing = {}; missing.actime = missing.modtime = 315532800; // FAT default 1980
    assert(utime("dated/older/unknown.png", &missing) == 0);
    // Directory order must use the directory timestamp, not newest child time.
    assert(screenshot_write_timestamp("dated/older", date(18)));
    assert(screenshot_write_timestamp("dated/newer", date(21)));
    std::ofstream("dated/repair/old.png");
    std::ofstream("dated/repair/new.png");
    assert(screenshot_write_timestamp("dated/repair/old.png", date(18)));
    assert(screenshot_write_timestamp("dated/repair/new.png", date(19)));
    assert(utime("dated/repair", &missing) == 0);
    assert(utime("dated/repair-empty", &missing) == 0);
    ScreenshotBrowser browser("dated");
    const auto books = ordered(browser, nullptr, date(17));
    assert(books.size() == 4 && books[0].first == "newer" && books[1].first == "repair" &&
           books[2].first == "older" && books[3].first == "repair-empty");
    struct stat st = {};
    assert(stat("dated/repair", &st) == 0 && st.st_mtime == date(19));
    assert(stat("dated/repair-empty", &st) == 0 && st.st_mtime == date(17));
    const auto shots = ordered(browser, "older");
    assert(shots.size() == 4 && shots[0].first == "p5.png" && shots[1].first == "p4.png" &&
           shots[2].first == "p3.png" && shots[3].first == "unknown.png");
    char key[16];
    screenshot_date_key(shots[0].second, key); assert(!strcmp(key, "20261020"));
    screenshot_date_key(shots[1].second, key); assert(!strcmp(key, "20261020"));
    screenshot_date_key(shots[2].second, key); assert(!strcmp(key, "20261019"));
    screenshot_date_key(shots[3].second, key); assert(!strcmp(key, "unknown"));
    // A successful new screenshot updates BOTH native timestamps, at FAT resolution.
    assert(screenshot_stamp_saved("dated/older/p5.png", date(22) + 1));
    assert(stat("dated/older", &st) == 0 && st.st_mtime == date(22));
    assert(stat("dated/older/p5.png", &st) == 0 && st.st_mtime == date(22));
    assert(ordered(browser, nullptr)[0].first == "older");
    // Allocation failure is explicit rather than a silently truncated catalogue.
    ScreenshotBrowser oom("dated", [](void*, size_t) -> void* { return nullptr; });
    assert(oom.begin("older", 0, tick) == ScreenshotBrowser::OK);
    assert(oom.read(clock_ms, [](const char*, time_t) { assert(false); return true; }, pause_scan).failed);
    puts("PASS: native folder mtime order/repair, descending screenshot dates, unknown dates, saved timestamps and OOM");
}

static std::set<std::string> collect(ScreenshotBrowser& browser, const char* book) {
    std::set<std::string> names;
    uint32_t cursor = 0;
    unsigned pages = 0;
    do {
        assert(browser.begin(book, cursor, tick) == ScreenshotBrowser::OK);
        pauses = 0;
        unsigned emitted = 0;
        const auto page = browser.read(clock_ms, [&](const char* name, time_t) {
            assert(names.insert(name).second); ++emitted; return true;
        }, pause_scan);
        assert(!page.failed && emitted <= ScreenshotBrowser::kPageEntries);
        assert(pauses <= ScreenshotBrowser::kPageReads);
        cursor = page.next;
        assert(++pages < 1000);
    } while (cursor);
    return names;
}

int main() {
    date_checks();
    fs::create_directory("shots");
    fs::create_directory("shots/book");
    fs::create_directory("shots/empty");
    for (int n = 0; n < 2200; ++n)
        std::ofstream("shots/book/" + std::to_string(n) + ".png");
    for (int n = 0; n < 350; ++n)
        std::ofstream("shots/book/junk" + std::to_string(n) + ".txt");
    std::ofstream("shots/legacy.PNG");
    std::ofstream("shots/legacy2.png");
    std::ofstream("shots/ignore.txt");
    fs::create_directory("shots/book/nested");
    std::ofstream("shots/book/nested/ignore.png");
    ScreenshotBrowser browser("shots");
    assert(sizeof(browser) < 4096); // metadata stays fixed as the catalogue grows
    assert(collect(browser, nullptr) == std::set<std::string>({"", "book", "empty"}));
    assert(collect(browser, "book").size() == 2200); // no former 512-entry cutoff
    assert(collect(browser, "") == std::set<std::string>({"legacy.PNG", "legacy2.png"}));
    assert(collect(browser, "empty").empty());
    assert(collect(browser, "missing").empty());
    for (const char* bad : {"..", "../book", "a/b", "a\\b", "\n"})
        assert(browser.begin(bad, 0, tick) == ScreenshotBrowser::INVALID);
    assert(browser.begin("ignore.txt", 0, tick) == ScreenshotBrowser::STORAGE);
    assert(browser.begin("book", 42, tick) == ScreenshotBrowser::EXPIRED);
    assert(browser.begin("book", 0, tick) == ScreenshotBrowser::OK);
    // A slow medium yields to the main loop after the time budget, even if
    // it has not produced a full page; scan positions survive across requests.
    auto page = browser.read(clock_ms, [](const char*, time_t) { return true; }, [] { tick += 10; });
    assert(page.next && page.scanning && tick == ScreenshotBrowser::kPageMs);
    const uint32_t old = page.next;
    assert(browser.begin("empty", old, tick) == ScreenshotBrowser::EXPIRED);
    assert(browser.begin("book", old, tick) == ScreenshotBrowser::OK);
    page = browser.read(clock_ms, [](const char*, time_t) { return true; }, pause_scan);
    assert(browser.begin("book", old, tick) == ScreenshotBrowser::EXPIRED);
    tick += ScreenshotBrowser::kIdleMs;
    browser.expire(tick);
    assert(browser.begin("book", page.next, tick) == ScreenshotBrowser::EXPIRED);
    // Disconnect cancels the open iterator; clear handles leaving the screen.
    assert(browser.begin("book", 0, tick) == ScreenshotBrowser::OK);
    assert(browser.read(clock_ms, [](const char*, time_t) { return false; }, pause_scan).failed);
    assert(browser.begin("book", 0, tick) == ScreenshotBrowser::OK);
    page = browser.read(clock_ms, [](const char*, time_t) { return true; }, pause_scan);
    browser.clear();
    assert(browser.begin("book", page.next, tick) == ScreenshotBrowser::EXPIRED);
    // Idle expiry also works across millis() wrap.
    tick = UINT32_MAX - 100;
    assert(browser.begin("book", 0, tick) == ScreenshotBrowser::OK);
    page = browser.read(clock_ms, [](const char*, time_t) { return true; }, pause_scan);
    tick += ScreenshotBrowser::kIdleMs;
    assert(browser.begin("book", page.next, tick) == ScreenshotBrowser::EXPIRED);
    puts("PASS: 2200 screenshots, lazy book scan, bounded pages/time, legacy files, validation, expiry and disconnect cleanup");
}
