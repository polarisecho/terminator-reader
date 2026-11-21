#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

class FASTEPD;

// ── 应用模式枚举 ──
typedef enum {
    APP_MODE_LAUNCHER = 0,  // APP 选择界面
    APP_MODE_MENU     = 1,  // 文件夹/文件浏览器
    APP_MODE_READER   = 2,  // 文本阅读器
    APP_MODE_BOOK_SET = 3,  // 阅读设置
    APP_MODE_SET      = 4,  // 系统设置
    APP_MODE_IMAGE    = 5,  // 图片查看
    APP_MODE_FILE_SET = 6,  // 文件设置/EPUB元数据
    APP_MODE_BOOKSHELF = 7, // 封面网格书架
    APP_MODE_GALLERY  = 8,  // 专用图库
    APP_MODE_IMAGE_SET = 9, // 单张图片设置
} AppMode;

// ── 四个按钮的位定义（对应 t2_btnReadAll 返回值） ──
// BTN1=bit3(0x08), BTN2=bit2(0x04), BTN3=bit1(0x02), BTN4=bit0(0x01)
// 按下为 0
#define BTN_UP    0x04  // BTN1
#define BTN_DOWN  0x01  // BTN2
#define BTN_OK    0x02  // BTN3
#define BTN_BACK  0x08  // BTN4

// ── 应用框架层（模式 + 按钮分发） ──

// 初始化
void app_reader_init(FASTEPD& disp);

// 模式管理
AppMode app_get_mode();
void app_set_mode(AppMode mode);
bool app_deep_sleep_timeout_allowed();
bool app_is_reader_mode();
int app_refresh_reading_page(FASTEPD& disp, int clear_mode);
// Restore the active view if a shutdown screen was shown but sleep was aborted.
void app_restore_after_cancelled_sleep();

// 统一按钮入口
// btn_state: t2_btnReadAll() 的返回值（4位，0=按下）
void app_handle_btn(uint8_t btn_state);
void app_process_captured_buttons();

// ── Shift 状态（BACK 键切换，影响所有按钮行为） ──
bool app_is_shift();
void app_toggle_shift();

// Normal close (including optional sync), retaining a valid UI on cancellation.
bool app_close_book_for_sleep();
