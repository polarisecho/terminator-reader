#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

bool sd_init(uint8_t clk, uint8_t cmd, uint8_t d0, uint32_t freq_khz);
void sd_deinit();
bool sd_reinit();

// ── 目录浏览 API ──

#define SD_DIR_NAME_MAX 255

// 单个目录项（用于渲染）
typedef struct {
    char name[SD_DIR_NAME_MAX + 1];  // 文件/目录名（不含路径）
    bool is_dir;                      // true=目录, false=文件
    size_t size;                      // 文件大小（字节），目录为0
} DirEntry;

// 打开指定目录并读取其内容到内存（PSRAM）
// 返回条目数量，失败返回 -1
int sd_dir_open(const char* path);

// 关闭当前目录，释放 PSRAM
void sd_dir_close();

// 获取当前目录条目数（不含 "." 和 ".."）
int sd_dir_count();

// 通过索引获取条目指针（0 ~ count-1），供渲染使用
const DirEntry* sd_dir_get(int index);

// 进入子目录（index: 0 ~ count-1），仅对目录有效
// 成功返回 true，会自动刷新条目列表
bool sd_dir_enter(int index);

// 返回上一级目录，成功返回 true
bool sd_dir_up();

// 获取当前完整路径字符串（调用者不释放）
const char* sd_dir_path();

// 重新读取当前目录（刷新）
bool sd_dir_refresh();
