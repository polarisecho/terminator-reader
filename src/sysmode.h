#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "pcb_version.h"

class FASTEPD;
class PCF8563_Class;

// ── 系统级初始化（硬件、SD、字库、显示屏） ──
void t2_sys_init(FASTEPD& epaper, PCF8563_Class& rtc);
void sysmode_portrait_size(int& width,int& height);

// ── 系统级模式 ──
typedef enum {
    SYSMODE_INIT       = 0,  // 初始化
    SYSMODE_SET        = 1,  // 系统设置
    SYSMODE_APP_READER = 2,  // 文件阅读器
} SysMode;

SysMode sysmode_get();
void sysmode_set(SysMode mode);

// 统一按钮处理（内部调用 t2_btnReadAll，按模式分发，刷新内置）
void sysmode_handle_btn();

// Synchronize the main-loop debouncer after a button event collected during
// a slow display update has been consumed by the application.
void sysmode_sync_button_state(uint8_t state);

// ── 电池电压（IO4 = ADC1_CH3，分压 2/3，返回毫伏） ──
int sysmode_read_battery_mv();

// 左下角电池信息：1 显示估算百分比，0 显示原始电压。
#ifndef READER_BATTERY_PERCENT_ENABLED
#define READER_BATTERY_PERCENT_ENABLED 1
#endif

// 4.20V = 100%，3.50V = 0%，中间按锂电池典型放电曲线分段插值。
int  sysmode_battery_percent_from_mv(int mv);
void sysmode_format_footer_battery(char* out, size_t out_size, int mv);

// Read HH:MM from the external PCF8563 RTC on demand.
void sysmode_format_rtc_time(char* out, size_t out_size);
// True when RTC voltage, calendar, or I2C data is invalid (including before 2020). Used by the
// launcher warning; other date/time UI keeps its existing behavior.
bool sysmode_rtc_needs_sync();
// Seconds on a stable civil-time scale derived from the external RTC. Returns
// zero when the RTC value is unavailable or invalid.
uint64_t sysmode_rtc_timestamp();
// Update the external RTC from a trusted local civil time source, such as the
// phone browser used by the Wi-Fi configuration portal.
bool sysmode_set_rtc_datetime(int year, int month, int day,
                              int hour, int minute, int second);

// PCF8563 relative countdown wake source (1..15300 seconds). Longer waits use
// whole minutes; the caller checks its monotonic deadline after each wake.
bool sysmode_rtc_timer_arm_seconds(uint16_t seconds);
void sysmode_rtc_timer_cancel();
bool sysmode_rtc_timer_stopped();
uint8_t sysmode_rtc_interrupt_flags(); // bit 3=AF, bit 2=TF

// Draw the final shutdown page and wait for the panel power-down tail.
bool sysmode_show_deep_sleep_screen();
bool sysmode_panel_power_off_verified();
bool sysmode_keep_boot_cover();
bool sysmode_set_keep_boot_cover(bool keep);

// Terminal shutdown only; normal wake reinitializes through cold boot.
bool sysmode_shutdown_sd_for_deep_sleep();

#ifndef READER_LOW_BATTERY_FOOTER_TEST
#define READER_LOW_BATTERY_FOOTER_TEST 0
#endif

#ifndef READER_LOW_BATTERY_PERCENT
#define READER_LOW_BATTERY_PERCENT 15
#endif

// Select the controller board and display here (or in build_flags). UI
// geometry adapts from the actual logical panel size.
#ifndef READER_PANEL_BOARD
#if PCB_VERSION == TERMINATOR2_0
#define READER_PANEL_BOARD BB_PANEL_TERMINATOR_2_0
#else
#define READER_PANEL_BOARD BB_PANEL_TERMINATOR_2_1_2
#endif
#endif

#ifndef READER_DISPLAY_PANEL
#define READER_DISPLAY_PANEL BBEP_DISPLAY_ED115OC1
#endif

// 在底栏绘制前调用；低电量时铺黑底并返回 true，不额外读取 ADC。
bool sysmode_begin_footer_warning(FASTEPD& disp, int footer_y, int mv);
void sysmode_draw_footer_text(FASTEPD& disp, bool warning, const char* text,
                              int x, int y, int right_x, int line_height);

// ── 绘制状态栏（右上角：电池电压 + 图标区，在主界面渲染后、update 前调用） ──
void sysmode_draw_statusbar(FASTEPD& disp);

// SHIFT 字样局部刷新；擦除沿笔画外扩 1px，不触发全刷。
void sysmode_refresh_shift_indicator(FASTEPD& disp);

// Replace the reader's SHIFT footer label with a transient action label.
// Passing an empty string erases the old glyph strokes and their 1px halo.
void sysmode_show_reader_action_indicator(FASTEPD& disp, const char* text);

// ── 图标预留接口（通用，后续扩展复杂按键/状态图标） ──
#define SYSMODE_MAX_ICONS 8

typedef struct {
    int x, y;        // 左上角坐标（逻辑坐标）
    int w, h;        // 宽高
    bool visible;    // 是否绘制
} SysModeIcon;

// 添加一个图标占位，返回 ID（-1 表示已满）
int  sysmode_icon_add(int x, int y, int w, int h);
void sysmode_icon_set_visible(int id, bool visible);
void sysmode_icon_clear_all();


#define LOGO_MIDDLE_X  935
#define LOGO_MIDDLE_Y  1706

// Five-minute calendar-alarm trial, independent of the inactivity timer.
void sysmode_alarm_poll();
void sysmode_alarm_update_footer();
bool sysmode_alarm_pending();
bool sysmode_alarm_boot();
bool sysmode_alarm_format(char* out, size_t size);

uint64_t sysmode_alarm_notice_remaining_us();

void sysmode_alarm_dismiss();

void sysmode_alarm_reconfigure();
