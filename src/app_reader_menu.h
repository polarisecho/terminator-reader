#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

class FASTEPD;

// ── 文件浏览器菜单（状态 + 渲染 + 自动刷新） ──

// 初始化：绑定显示对象并设定布局参数
void menu_reader_init(FASTEPD& disp, int x, int y, int max_w, int line_h);

// 打开指定目录（自动清屏+全刷）
bool menu_reader_open(const char* path);
void menu_reader_close();

// 强制全刷（shift 状态变化等场景）
void menu_reader_refresh();

// 目录导航（内置全刷）
bool menu_reader_enter();
bool menu_reader_up();

// 选择（内置局部刷新）
void menu_reader_select_prev();
void menu_reader_select_next();
void menu_reader_move_selection(int delta);

// 翻页（内置全刷）
void menu_reader_page_up();
void menu_reader_page_down();
void menu_reader_goto_page(int page);

// 切换 1bpp/4bpp 渲染模式
void menu_reader_toggle_mode();
bool menu_reader_is_1bpp();

// 查询
int  menu_reader_selected_index();
const char* menu_reader_selected_path();
bool menu_reader_selected_is_dir();
int  menu_reader_per_page();
int  menu_reader_current_page();
int  menu_reader_total_pages();
int  menu_reader_count();
