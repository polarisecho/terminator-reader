#include "sd.h"
#include <Arduino.h>
#include <SD_MMC.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "vectorfont.h"
#include "reader_storage.h"

static uint8_t g_sd_clk = 0;
static uint8_t g_sd_cmd = 0;
static uint8_t g_sd_d0 = 0;
static uint32_t g_sd_freq_khz = 0;

bool sd_init(uint8_t clk, uint8_t cmd, uint8_t d0, uint32_t freq_khz) {
    reader_storage_invalidate_shelf_index();
    g_sd_clk = clk;
    g_sd_cmd = cmd;
    g_sd_d0 = d0;
    g_sd_freq_khz = freq_khz;
    if (!SD_MMC.setPins(clk, cmd, d0, -1, -1, -1)) {
        Serial.println("SD_MMC setPins failed");
        return false;
    }
    // EPUB conversion keeps the archive, font, flattened book and temporary
    // streams open together. The Arduino default (5) is too small.
    constexpr uint8_t kMaxOpenFiles = 12;
    if (SD_MMC.begin("/sdcard", true, false, freq_khz, kMaxOpenFiles)) {       //物理连接仅有1线模式
        return true;
    }
    Serial.printf("SD_MMC init failed (freq %lu kHz)\n", (unsigned long)freq_khz);
    return false;
}

bool sd_reinit() {
    vectorfont_close();
    SD_MMC.end();
    delay(5);
    if (g_sd_freq_khz == 0) {
        Serial.println("SD_MMC reinit skipped (no saved pins)");
        return false;
    }
    return sd_init(g_sd_clk, g_sd_cmd, g_sd_d0, g_sd_freq_khz);
}

void sd_deinit() {
    vectorfont_close();
    SD_MMC.end();
}

// ── 目录浏览状态 ──
static DirEntry* g_entries = nullptr;   // PSRAM 中的条目数组
static int g_entry_count = 0;           // 当前条目数
static int g_entry_capacity = 0;        // 已分配容量
static char g_current_path[512] = "/";  // 当前目录路径

// 内部：解析一个目录并填充 g_entries
static int sd_dir_read_internal(const char* path) {
    // 释放旧数据
    if (g_entries) {
        free(g_entries);
        g_entries = nullptr;
        g_entry_count = 0;
        g_entry_capacity = 0;
    }

    File dir = SD_MMC.open(path);
    if (!dir || !dir.isDirectory()) {
        Serial.printf("sd_dir: 无法打开目录 %s\n", path);
        if (dir) dir.close();
        return -1;
    }

    // 初始分配 32 个条目
    g_entry_capacity = 32;
    g_entries = (DirEntry*)ps_malloc(sizeof(DirEntry) * g_entry_capacity);
    if (!g_entries) {
        Serial.println("sd_dir: PSRAM 分配失败");
        dir.close();
        return -1;
    }

    g_entry_count = 0;
    File entry = dir.openNextFile();
    while (entry) {
        const char* name = entry.name();
        // 跳过当前目录和上级目录的原始项
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            entry.close();
            entry = dir.openNextFile();
            continue;
        }

        // 动态扩容
        if (g_entry_count >= g_entry_capacity) {
            int new_cap = g_entry_capacity * 2;
            DirEntry* new_buf = (DirEntry*)ps_malloc(sizeof(DirEntry) * new_cap);
            if (!new_buf) {
                Serial.println("sd_dir: PSRAM 扩容失败");
                entry.close();
                break;
            }
            memcpy(new_buf, g_entries, sizeof(DirEntry) * g_entry_count);
            free(g_entries);
            g_entries = new_buf;
            g_entry_capacity = new_cap;
        }

        DirEntry* de = &g_entries[g_entry_count];
        strncpy(de->name, name, SD_DIR_NAME_MAX);
        de->name[SD_DIR_NAME_MAX] = '\0';
        de->is_dir = entry.isDirectory();
        de->size = de->is_dir ? 0 : entry.size();
        g_entry_count++;

        entry.close();
        entry = dir.openNextFile();
    }
    dir.close();

    // 简单排序：目录在前，文件在后，各自按名称升序
    for (int i = 0; i < g_entry_count - 1; i++) {
        for (int j = i + 1; j < g_entry_count; j++) {
            bool swap = false;
            if (g_entries[i].is_dir != g_entries[j].is_dir) {
                // 目录优先
                if (!g_entries[i].is_dir && g_entries[j].is_dir) swap = true;
            } else {
                // 同类型按名称排序
                if (strcasecmp(g_entries[i].name, g_entries[j].name) > 0) swap = true;
            }
            if (swap) {
                DirEntry tmp = g_entries[i];
                g_entries[i] = g_entries[j];
                g_entries[j] = tmp;
            }
        }
    }

    // 更新路径
    strncpy(g_current_path, path, sizeof(g_current_path) - 1);
    g_current_path[sizeof(g_current_path) - 1] = '\0';

    return g_entry_count;
}

int sd_dir_open(const char* path) {
    return sd_dir_read_internal(path);
}

void sd_dir_close() {
    if (g_entries) {
        free(g_entries);
        g_entries = nullptr;
    }
    g_entry_count = 0;
    g_entry_capacity = 0;
    g_current_path[0] = '/';
    g_current_path[1] = '\0';
}

int sd_dir_count() {
    return g_entry_count;
}

const DirEntry* sd_dir_get(int index) {
    if (!g_entries || index < 0 || index >= g_entry_count) return nullptr;
    return &g_entries[index];
}

bool sd_dir_enter(int index) {
    if (!g_entries || index < 0 || index >= g_entry_count) return false;
    if (!g_entries[index].is_dir) return false;

    // 拼接新路径
    char new_path[512];
    const char* base = g_current_path;
    int len = snprintf(new_path, sizeof(new_path), "%s/%s",
                       strcmp(base, "/") == 0 ? "" : base,
                       g_entries[index].name);

    // 规范化路径
    if (len <= 0 || (size_t)len >= sizeof(new_path)) return false;

    return sd_dir_read_internal(new_path) >= 0;
}

bool sd_dir_up() {
    // 已经在根目录
    if (strcmp(g_current_path, "/") == 0) return false;

    // 找最后一个 '/'
    char parent[512];
    strncpy(parent, g_current_path, sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = '\0';

    char* last_slash = strrchr(parent, '/');
    if (!last_slash) return false;

    if (last_slash == parent) {
        // 根目录：如 "/foo" → "/"
        parent[1] = '\0';
    } else {
        *last_slash = '\0';
    }

    return sd_dir_read_internal(parent) >= 0;
}

const char* sd_dir_path() {
    return g_current_path;
}

bool sd_dir_refresh() {
    return sd_dir_read_internal(g_current_path) >= 0;
}
