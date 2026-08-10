#pragma once
#include <stdint.h>
#include <stdbool.h>

class FASTEPD;

// ── 阅读器设置菜单（OK 键呼出，居中列表） ──

// 菜单条目（从上到下排列，返回为中间默认项）
typedef enum {
    TXT_SET_EXIT      = 0,  // 退出
    TXT_SET_SHUTDOWN  = 1,  // 关机
    TXT_SET_RETURN    = 2,  // 返回阅读（默认选中，居中）
    TXT_SET_BOOKMARK  = 3,  // 书签
    TXT_SET_JUMP      = 4,  // 跳转
    TXT_SET_REBUILD   = 5,  // 重建索引
    TXT_SET_COUNT     = 6,
    TXT_SET_BOOKMARK_READ = 100,
    TXT_SET_TOC_READ = 101,
    TXT_SET_NONE      = -1, // 未实现/无动作
} TxtSetAction;

// 初始化布局参数（与阅读器/菜单一致）
void reader_txt_set_init(FASTEPD& disp, int x, int y, int max_w, int line_h);

// 打开设置菜单：clearWhite + 渲染 + 全刷，并保存一次阅读页码索引
// 默认选中「返回」
void reader_txt_set_open();

// 关闭（清理状态）
void reader_txt_set_close();

// 强制全刷
void reader_txt_set_refresh();

// 选择（内置局部刷新）
TxtSetAction reader_txt_set_select_prev();
TxtSetAction reader_txt_set_select_next();
TxtSetAction reader_txt_set_move_selection(int delta);

// 确认当前条目，返回对应动作（返回/退出立即由调用方处理，
// 其余动作在此仅留出入口，返回 TXT_SET_NONE 表示暂未实现）
TxtSetAction reader_txt_set_enter();

// 查询当前选中
int reader_txt_set_selected();
