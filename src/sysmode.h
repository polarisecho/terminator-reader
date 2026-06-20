#pragma once

#include <stdint.h>
#include <stdbool.h>

// ── 系统级模式 ──
typedef enum {
    SYSMODE_SET        = 0,  // 系统设置
    SYSMODE_APP_READER = 1,  // 文件阅读器
} SysMode;

SysMode sysmode_get();
void sysmode_set(SysMode mode);

// 统一按钮处理（内部调用 t2_btnReadAll，按模式分发，刷新内置）
void sysmode_handle_btn();
