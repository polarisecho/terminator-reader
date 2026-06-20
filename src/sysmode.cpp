#include "sysmode.h"
#include "btn.h"
#include "app_reader.h"

static SysMode g_sys_mode = SYSMODE_APP_READER;

SysMode sysmode_get() { return g_sys_mode; }
void sysmode_set(SysMode mode) { g_sys_mode = mode; }

void sysmode_handle_btn() {
    uint8_t btn = t2_btnReadAll();
    switch (g_sys_mode) {
        case SYSMODE_APP_READER: app_handle_btn(btn); break;
        case SYSMODE_SET:        break;
    }
}
