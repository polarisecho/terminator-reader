#pragma once

#include <stdint.h>
#include <stdbool.h>

class FASTEPD;
class PCF8563_Class;

// ── 系统级初始化（硬件、SD、字库、显示屏） ──
void t2_sys_init(FASTEPD& epaper, PCF8563_Class& rtc);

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

// ── 电池电压（IO4 = ADC1_CH3，分压 2/3，返回毫伏） ──
int sysmode_read_battery_mv();

// ── 绘制状态栏（右上角：电池电压 + 图标区，在主界面渲染后、update 前调用） ──
void sysmode_draw_statusbar(FASTEPD& disp);

// ── Shift 指示块局部刷新（画黑块/擦除 + partialUpdate，不触发全刷） ──
void sysmode_refresh_shift_indicator(FASTEPD& disp);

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