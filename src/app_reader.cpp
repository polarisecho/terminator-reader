#include "app_reader.h"
#include "app_reader_menu.h"
#include <Arduino.h>

static FASTEPD* g_disp = nullptr;
static AppMode g_mode = APP_MODE_MENU;
static uint8_t g_btn_prev = 0x0F;

void app_reader_init(FASTEPD& disp) {
    g_disp = &disp;
    g_mode = APP_MODE_MENU;
    g_btn_prev = 0x0F;
}

AppMode app_get_mode() { return g_mode; }

void app_set_mode(AppMode mode) {
    g_mode = mode;
    g_btn_prev = 0x0F;
}

// ── 边沿检测 ──
static inline bool btn_pressed(uint8_t mask, uint8_t cur, uint8_t prev) {
    return ((prev & mask) != 0) && ((cur & mask) == 0);
}

// ── 统一按钮入口 ──
void app_handle_btn(uint8_t btn_state) {
    uint8_t cur = btn_state & 0x0F;
    uint8_t prev = g_btn_prev;
    g_btn_prev = cur;
    if (cur == 0x0F) return;  // 无按键按下，快速返回

    if (btn_pressed(BTN_UP, cur, prev)) {
        Serial.printf("BTN UP  mode=%d\n", g_mode);
        switch (g_mode) {
            case APP_MODE_READER:    break;
            case APP_MODE_MENU:     menu_reader_select_prev();  break;
            case APP_MODE_BOOK_SET: break;
            case APP_MODE_SET:      break;
        }
    }

    if (btn_pressed(BTN_DOWN, cur, prev)) {
        Serial.printf("BTN DOWN mode=%d\n", g_mode);
        switch (g_mode) {
            case APP_MODE_READER:    break;
            case APP_MODE_MENU:     menu_reader_select_next();  break;
            case APP_MODE_BOOK_SET: break;
            case APP_MODE_SET:      break;
        }
    }

    if (btn_pressed(BTN_OK, cur, prev)) {
        Serial.printf("BTN OK  mode=%d\n", g_mode);
        switch (g_mode) {
            case APP_MODE_READER:    break;
            case APP_MODE_MENU:
                if (menu_reader_selected_is_dir()) {
                    menu_reader_enter();
                }
                break;
            case APP_MODE_BOOK_SET: break;
            case APP_MODE_SET:      break;
        }
    }

    if (btn_pressed(BTN_BACK, cur, prev)) {
        Serial.printf("BTN BACK mode=%d\n", g_mode);
        switch (g_mode) {
            case APP_MODE_READER:    break;
            case APP_MODE_MENU:     menu_reader_up(); break;
            case APP_MODE_BOOK_SET: app_set_mode(APP_MODE_READER); break;
            case APP_MODE_SET:      app_set_mode(APP_MODE_READER); break;
        }
    }
}
