#include "sysmode.h"
#include "btn.h"
#include "loading_ui.h"
#include "app_reader.h"
#include "FastEPD.h"
#include "utf8font.h"
#include "sd.h"
#include "Roboto_Black_40.h"
#include "power.h"
#include "ui_layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <Wire.h>
#include <Pcf8563.h>
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "esp_sleep.h"
#include "esp_system.h"

static FASTEPD* g_sys_epd = nullptr;
static PCF8563_Class* g_sys_rtc = nullptr;
static bool g_sd_ready = false;
static bool g_sd_mount_attempted = false;
static bool g_init_button_down = false;
static uint8_t g_button_stable = 0x0F;
static uint8_t g_button_candidate = 0x0F;
static uint8_t g_button_same = 0;

namespace {
constexpr uint8_t PCF8563_I2C_ADDR = 0x51;
constexpr uint8_t PCF8563_STATUS2_REG = 0x01;
constexpr uint8_t PCF8563_TIMER_CTRL_REG = 0x0E;
constexpr uint8_t PCF8563_TIMER_VALUE_REG = 0x0F;
constexpr uint8_t PCF8563_AF = 0x08;
constexpr uint8_t PCF8563_TF = 0x04;
constexpr uint8_t PCF8563_AIE = 0x02;
constexpr uint8_t PCF8563_TIE = 0x01;

bool rtc_read_register(uint8_t reg, uint8_t* value) {
    if (!value) return false;
    Wire.beginTransmission(PCF8563_I2C_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom(PCF8563_I2C_ADDR, (uint8_t)1) != 1) return false;
    *value = Wire.read();
    return true;
}

bool rtc_write_register(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(PCF8563_I2C_ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}
} // namespace

static int sys_get_mode() { return g_sys_epd ? g_sys_epd->getMode() : BB_MODE_1BPP; }

// 硬件引脚
#define SDA_PIN 40
#define SCL_PIN 39
#define SD_CLK  42
#define SD_CMD  41
#define SD_D0   2
#define SD_FREQ 40000

// LOGO 三个圆环参数
#define LOGO_ANGLE_BASE   (10)
#define LOGO_ANGLE_OFFSET 120
#define LOGO_RING_RADIUS  600

static SysMode g_sys_mode = SYSMODE_INIT;

static bool sys_try_init_sd() {
    const bool card_present = t2_sd_card_present();
    Serial.printf("SD-CD: P1.7=%s\n", card_present ? "inserted" : "empty");
    if (!card_present) {
        g_sd_ready = false;
        Serial.println("SD: no card");
        return false;
    }

    // A failed begin may leave the SD_MMC driver initialized internally.
    // End it before a later button-triggered retry.
    if (g_sd_mount_attempted) {
        sd_deinit();
        delay(5);
    }
    g_sd_mount_attempted = true;

    if (!sd_init(SD_CLK, SD_CMD, SD_D0, SD_FREQ)) {
        g_sd_ready = false;
        Serial.println("SD: mount failed");
        return false;
    }

    g_sd_ready = true;
    if (!utf8font_init("/sdcard/font/default_font_80.fdx",
                       "/sdcard/font/default_font_80.fnt")) {
        Serial.println("SD: mounted, font init failed");
    } else if (!utf8font_load_font(UTF8FONT_HEADING,
                                   "/sdcard/font/default_font_100.fdx",
                                   "/sdcard/font/default_font_100.fnt")) {
        // Reading remains available with the body font. EPUB headings fall
        // back to 80px until the optional 100px files are present.
        Serial.println("SD: heading font init failed; using body font");
    }
    Serial.println("SD: ready");
    return true;
}

SysMode sysmode_get() { return g_sys_mode; }
void sysmode_set(SysMode mode) { g_sys_mode = mode; }

void sysmode_sync_button_state(uint8_t state) {
    state &= 0x0F;
    g_button_stable = state;
    g_button_candidate = state;
    g_button_same = 2;
}

void sysmode_handle_btn() {
    const uint8_t raw = t2_btnReadAll() & 0x0F;
    if (raw != g_button_candidate) {
        g_button_candidate = raw;
        g_button_same = 1;
    } else if (g_button_same < 2) {
        ++g_button_same;
        if (g_button_same >= 2) g_button_stable = raw;
    }
    const uint8_t btn = g_button_stable;
    if (raw != 0x0F) power_note_activity();
    switch (g_sys_mode) {
        case SYSMODE_INIT: {
            // Trigger once on release. Any combination of the four buttons
            // retries SD detection while the no-card page is shown.
            const bool button_down = (btn & 0x0f) != 0x0f;
            if (button_down) {
                g_init_button_down = true;
                break;
            }
            if (!g_init_button_down) break;
            g_init_button_down = false;

            if (!g_sd_ready) {
                loading_ui_begin();
                const bool ready = sys_try_init_sd();
                loading_ui_end();
                if (!ready) break;
            }

            app_reader_init(*g_sys_epd);
            sysmode_set(SYSMODE_APP_READER);
            break;
        }
        case SYSMODE_APP_READER: app_handle_btn(btn); break;
        case SYSMODE_SET:        break;
    }
}

// ═══════════════════════════════════════════
//  系统初始化
// ═══════════════════════════════════════════

void t2_sys_init(FASTEPD& epaper, PCF8563_Class& rtc) {
    g_sys_epd = &epaper;
    g_sys_rtc = &rtc;
    Serial.begin(115200);
    delay(100);
    Wire.begin(SDA_PIN, SCL_PIN);
    rtc.begin();
    Serial.printf("Boot: %lums reset_reason=%d wake_cause=%d ext1=0x%llX\n",
                  millis(), (int)esp_reset_reason(),
                  (int)esp_sleep_get_wakeup_cause(),
                  (unsigned long long)esp_sleep_get_ext1_wakeup_status());
    t2_btn_init();
    loading_ui_begin();
    sys_try_init_sd();
    
    // ED115OC1 timing trial promoted from the LUT debugger. Other displays,
    // including ED103TC2, retain the selected board's default bus speed.
    const uint32_t panel_bus_speed =
        (READER_DISPLAY_PANEL == BBEP_DISPLAY_ED1150C1) ? 20000000U : 0U;
    int epd_rc = epaper.initPanel(READER_PANEL_BOARD, panel_bus_speed);
    if (epd_rc != BBEP_SUCCESS)
        Serial.printf("EPD initPanel failed rc=%d\n", epd_rc);

    epd_rc = epaper.setPanelSize(READER_DISPLAY_PANEL);
    if (epd_rc != BBEP_SUCCESS)
        Serial.printf("EPD setPanelSize failed rc=%d\n", epd_rc);
    epaper.setUpdateCallback(t2_btn_capture_update);
    loading_ui_init(epaper);

    epaper.setRotation(90);
    utf8font_set_display_rotation(90, epaper.height(), epaper.width());

    const UiLayout ui = ui_layout(epaper.width(), epaper.height());
    const int logo_middle_x = ui.px(LOGO_MIDDLE_X);
    const int logo_middle_y = ui.px(LOGO_MIDDLE_Y);
    const int logo_ring_radius = ui.px(LOGO_RING_RADIUS);
    const int logo_dot_radius = max(1, ui.px(50));
    const int logo_dot_inner_radius = max(1, ui.px(48));

    utf8font_set_mode_callback(sys_get_mode);
    epaper.setMode(BB_MODE_1BPP);
    // Keep power through the framebuffer drawing stage. The following full
    // update is the final boot operation and owns the power-down request.
    epd_rc = epaper.clearWhite(true);
    if (epd_rc != BBEP_SUCCESS)
        Serial.printf("EPD clearWhite failed rc=%d\n", epd_rc);
    epaper.fillCircle(logo_middle_x+cos(radians(LOGO_ANGLE_BASE))*logo_ring_radius, logo_middle_y+sin(radians(LOGO_ANGLE_BASE))*logo_ring_radius, logo_dot_radius, BBEP_BLACK);
    epaper.fillCircle(logo_middle_x+cos(radians(LOGO_ANGLE_BASE))*logo_ring_radius, logo_middle_y+sin(radians(LOGO_ANGLE_BASE))*logo_ring_radius, logo_dot_inner_radius, BBEP_WHITE);

    epaper.fillCircle(logo_middle_x+cos(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET))*logo_ring_radius, logo_middle_y+sin(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET))*logo_ring_radius, logo_dot_radius, BBEP_BLACK);
    epaper.fillCircle(logo_middle_x+cos(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET))*logo_ring_radius, logo_middle_y+sin(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET))*logo_ring_radius, logo_dot_inner_radius, BBEP_WHITE);

    epaper.fillCircle(logo_middle_x+cos(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET*2))*logo_ring_radius, logo_middle_y+sin(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET*2))*logo_ring_radius, logo_dot_radius, BBEP_BLACK);
    epaper.fillCircle(logo_middle_x+cos(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET*2))*logo_ring_radius, logo_middle_y+sin(radians(LOGO_ANGLE_BASE+LOGO_ANGLE_OFFSET*2))*logo_ring_radius, logo_dot_inner_radius, BBEP_WHITE);

    epaper.fillRect(logo_middle_x-ui.px(25), logo_middle_y-ui.px(2), ui.px(50), max(1, ui.px(4)), BBEP_BLACK);
    epaper.fillRect(logo_middle_x-ui.px(2), logo_middle_y-ui.px(25), max(1, ui.px(4)), ui.px(50), BBEP_BLACK);

    // epaper.drawCircle(LOGO_MIDDLE_X, LOGO_MIDDLE_Y-450, 200, BBEP_BLACK);
    // epaper.drawCircle(LOGO_MIDDLE_X, LOGO_MIDDLE_Y-750, 150, BBEP_BLACK);
    // epaper.drawCircle(LOGO_MIDDLE_X, LOGO_MIDDLE_Y-1000, 150, BBEP_BLACK);
    // epaper.drawCircle(LOGO_MIDDLE_X, LOGO_MIDDLE_Y-1400, 200, BBEP_BLACK);
    // epaper.fillRect(LOGO_MIDDLE_X-20, LOGO_MIDDLE_Y-1-450, 40, 2, BBEP_BLACK);
    // epaper.fillRect(LOGO_MIDDLE_X-1, LOGO_MIDDLE_Y-20-450, 2, 40, BBEP_BLACK);

    utf8font_drawSentance_buf("晨昏线", logo_middle_x+ui.px(300), logo_middle_y+ui.px(350), 10000, 200,
                              epaper.currentBuffer(), epaper.width(), epaper.height());

    if (!g_sd_ready) {
        epaper.setFont(Roboto_Black_40);
        epaper.setTextColor(BBEP_BLACK);
        epaper.drawString("NO SD CARD", CENTER_X, epaper.height() - 120);
    }

    epd_rc = epaper.fullUpdate(false, false);
    if (epd_rc != BBEP_SUCCESS)
        Serial.printf("EPD boot fullUpdate failed rc=%d\n", epd_rc);
    loading_ui_end();
}

uint8_t sysmode_rtc_interrupt_flags() {
    uint8_t status = 0;
    return rtc_read_register(PCF8563_STATUS2_REG, &status)
        ? status & (PCF8563_AF | PCF8563_TF) : 0;
}

void sysmode_rtc_timer_cancel() {
    // Stop the countdown first, then clear TF/TIE while preserving a future
    // calendar alarm's AF/AIE state. Flag bits are cleared by writing zero.
    rtc_write_register(PCF8563_TIMER_CTRL_REG, 0x03); // TE=0, 1/60 Hz
    uint8_t status = 0;
    if (!rtc_read_register(PCF8563_STATUS2_REG, &status)) return;
    const uint8_t next = status & (PCF8563_AF | PCF8563_AIE);
    rtc_write_register(PCF8563_STATUS2_REG, next);
}

bool sysmode_rtc_timer_arm_minutes(uint8_t minutes) {
    if (minutes == 0) return false;

    // Test mode currently owns INT, so discard stale flags before arming. The
    // timer uses a held-low interrupt (TI/TP=0) suitable for cascaded wakeup.
    if (!rtc_write_register(PCF8563_TIMER_CTRL_REG, 0x03) ||
        !rtc_write_register(PCF8563_STATUS2_REG, PCF8563_TIE) ||
        !rtc_write_register(PCF8563_TIMER_VALUE_REG, minutes) ||
        !rtc_write_register(PCF8563_TIMER_CTRL_REG, 0x83)) { // TE=1, 1/60 Hz
        sysmode_rtc_timer_cancel();
        return false;
    }
    uint8_t status = 0xff;
    uint8_t control = 0xff;
    uint8_t value = 0xff;
    const bool readback_ok =
        rtc_read_register(PCF8563_STATUS2_REG, &status) &&
        rtc_read_register(PCF8563_TIMER_CTRL_REG, &control) &&
        rtc_read_register(PCF8563_TIMER_VALUE_REG, &value);
    Serial.printf("RTC timer: arm=%u readback=%s status2=0x%02X "
                  "control=0x%02X value=%u\n",
                  minutes, readback_ok ? "ok" : "failed", status, control,
                  value);
    return readback_ok && (status & PCF8563_TIE) &&
           control == 0x83 && value == minutes;
}

bool sysmode_show_deep_sleep_screen() {
    if (!g_sys_epd) return false;

    FASTEPD& disp = *g_sys_epd;
    disp.setMode(BB_MODE_1BPP);
    disp.fillScreen(BBEP_WHITE);
    utf8font_select_font(UTF8FONT_BODY);

    char time_text[16];
    sysmode_format_rtc_time(time_text, sizeof(time_text));
    const char* message = "已进入深度睡眠";
    const int line_h = 100;
    const int time_x = max(5, (disp.width() - utf8font_measure_text(time_text)) / 2);
    const int message_x = max(5, (disp.width() - utf8font_measure_text(message)) / 2);
    const int first_y = max(5, disp.height() / 2 - line_h);
    uint8_t* buffer = disp.currentBuffer();
    utf8font_drawSingleLine_buf(time_text, time_x, first_y, disp.width() - 5,
                                line_h, buffer, disp.width(), disp.height());
    utf8font_drawSingleLine_buf(message, message_x, first_y + line_h,
                                disp.width() - 5, line_h, buffer,
                                disp.width(), disp.height());

    const int rc = disp.fullUpdate(CLEAR_FAST, false);
    Serial.printf("sleep-test: deep-sleep screen fullUpdate rc=%d\n", rc);
    disp.backupPlane();
    const uint32_t started = millis();
    while (disp.servicePower() && (uint32_t)(millis() - started) < 1000) {
        delay(5);
    }
    return rc == BBEP_SUCCESS;
}

// ═══════════════════════════════════════════
//  电池电压（IO4 = ADC1_CH3，分压 2/3）
// ═══════════════════════════════════════════

int sysmode_read_battery_mv() {
    // ESP32-S3 ADC 默认 12-bit, 0-3.3V (11dB attenuation)
    int raw = analogRead(4);
    if (raw <= 0) raw = 1;  // 避免除零
    float v_adc = (float)raw * 3.3f / 4095.0f;
    float v_bat = v_adc * 1.5f;   // 分压比 2/3 → 实际 = ADC × 3/2
    return (int)(v_bat * 1000.0f);
}

int sysmode_battery_percent_from_mv(int mv) {
    struct BatteryPoint {
        int mv;
        int percent;
    };
    static const BatteryPoint curve[] = {
        {3500,   0},
        {3600,   5},
        {3700,  15},
        {3750,  25},
        {3800,  35},
        {3850,  50},
        {3900,  60},
        {3950,  70},
        {4000,  80},
        {4050,  85},
        {4100,  90},
        {4150,  95},
        {4200, 100},
    };

    if (mv <= curve[0].mv) return 0;
    const int last = (int)(sizeof(curve) / sizeof(curve[0])) - 1;
    if (mv >= curve[last].mv) return 100;

    for (int i = 1; i <= last; ++i) {
        if (mv <= curve[i].mv) {
            const BatteryPoint& lo = curve[i - 1];
            const BatteryPoint& hi = curve[i];
            return lo.percent +
                   (mv - lo.mv) * (hi.percent - lo.percent) /
                       (hi.mv - lo.mv);
        }
    }
    return 100;
}

void sysmode_format_footer_battery(char* out, size_t out_size, int mv) {
    if (!out || out_size == 0) return;
#if READER_BATTERY_PERCENT_ENABLED
    snprintf(out, out_size, "%d%%", sysmode_battery_percent_from_mv(mv));
#else
    snprintf(out, out_size, "%.2fV", mv / 1000.0f);
#endif
}

void sysmode_format_rtc_time(char* out, size_t out_size) {
    if (!out || out_size == 0) return;
    if (!g_sys_rtc) {
        snprintf(out, out_size, "--:--");
        return;
    }
    const RTC_Date now = g_sys_rtc->getDateTime();
    snprintf(out, out_size, "%02u:%02u",
             (unsigned)now.hour, (unsigned)now.minute);
}

bool sysmode_rtc_needs_sync() {
    if (!g_sys_rtc) return false;
    return g_sys_rtc->getDateTime().year < 2000;
}

uint64_t sysmode_rtc_timestamp() {
    if (!g_sys_rtc) return 0;
    const RTC_Date now = g_sys_rtc->getDateTime();
    if (now.year < 2000 || now.year > 2199 || now.month < 1 ||
        now.month > 12 || now.day < 1 || now.day > 31 || now.hour > 23 ||
        now.minute > 59 || now.second > 59) return 0;
    // Howard Hinnant's civil-date conversion, shifted to Unix-day zero. Only
    // differences are used by the bookshelf, so local timezone is irrelevant.
    int year = now.year;
    const unsigned month = now.month;
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 +
                         now.day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = era * 146097LL + static_cast<int64_t>(doe) - 719468;
    if (days < 0) return 0;
    return static_cast<uint64_t>(days) * 86400ULL +
           static_cast<uint64_t>(now.hour) * 3600ULL +
           static_cast<uint64_t>(now.minute) * 60ULL + now.second;
}

bool sysmode_set_rtc_datetime(int year, int month, int day,
                              int hour, int minute, int second) {
    if (!g_sys_rtc || year < 2000 || year > 2199 || month < 1 || month > 12 ||
        day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 ||
        minute > 59 || second < 0 || second > 59) return false;
    g_sys_rtc->setDateTime((uint16_t)year, (uint8_t)month, (uint8_t)day,
                           (uint8_t)hour, (uint8_t)minute, (uint8_t)second);
    // The UI reads the external RTC, but FAT timestamps use the ESP32 system
    // clock. Keep both clocks aligned so new uploads really sort first.
    const uint64_t timestamp = sysmode_rtc_timestamp();
    bool system_ok = false;
    if (timestamp) {
        timeval tv = {};
        tv.tv_sec = (time_t)timestamp;
        system_ok = settimeofday(&tv, nullptr) == 0;
    }
    Serial.printf("RTC: browser sync %04d-%02d-%02d %02d:%02d:%02d system=%d\n",
                  year, month, day, hour, minute, second, system_ok ? 1 : 0);
    return true;
}

bool sysmode_begin_footer_warning(FASTEPD& disp, int footer_y, int mv) {
#if READER_LOW_BATTERY_FOOTER_TEST
    const bool warning = true;
#else
    const bool warning =
        sysmode_battery_percent_from_mv(mv) < READER_LOW_BATTERY_PERCENT;
#endif
    if (!warning || footer_y < 0 || footer_y >= disp.height()) return false;
    disp.fillRect(0, footer_y, disp.width(), disp.height() - footer_y,
                  BBEP_BLACK);
    return true;
}

void sysmode_draw_footer_text(FASTEPD& disp, bool warning, const char* text,
                              int x, int y, int max_width, int line_height) {
    uint8_t* buf = disp.currentBuffer();
    if (warning) {
        utf8font_drawSentance_inverted_buf(text, x, y, max_width, line_height,
                                           buf, disp.width(), disp.height());
    } else {
        utf8font_drawSentance_buf(text, x, y, max_width, line_height,
                                  buf, disp.width(), disp.height());
    }
}

// ═══════════════════════════════════════════
//  图标预留接口（静态变量）
// ═══════════════════════════════════════════

static SysModeIcon g_icons[SYSMODE_MAX_ICONS];
static int g_icon_count = 0;

// ═══════════════════════════════════════════
//  状态栏绘制（右上角：电池电压 + 图标区）
//  使用主字体渲染，后续可换精简字体
// ═══════════════════════════════════════════

void sysmode_draw_statusbar(FASTEPD& disp) {
    uint8_t* scr   = disp.currentBuffer();
    int      scr_w = disp.width();
    int      scr_h = disp.height();

    const FontIndexHeader* hdr = utf8font_header();
    int font_h = hdr ? hdr->glyph_height : 100;

    // ── 电池电压（右对齐，位置固定） ──
    int mv = sysmode_read_battery_mv();
    char vol[16];
    if (mv >= 1000)
        snprintf(vol, sizeof(vol), "%.2fV", mv / 1000.0f);
    else
        snprintf(vol, sizeof(vol), "%dmV", mv);

    int text_px = (int)(strlen(vol) * font_h * 0.6f);
    int vol_x = scr_w - text_px - 20;   // 固定右边距
    int vol_y = 5;

    utf8font_drawSentance_buf(vol, vol_x, vol_y, 10000, font_h,
                              scr, scr_w, scr_h);

    // ── Shift 指示块（电压左边，留空） ──
    if (app_is_shift()) {
        int s_w = font_h * 6 / 10 + 1;  // 同光标条宽度+1
        int s_h = font_h;
        int s_x = vol_x - s_w - 12;     // 电压左边留 12px 空隙
        int s_y = 2;
        disp.fillRect(s_x, s_y, s_w, s_h, BBEP_BLACK);
        // TODO: 白字 S（需反色渲染，后续精简字体时一并处理）
    }

    // ── 图标占位（小黑块） ──
    for (int i = 0; i < g_icon_count; i++) {
        if (!g_icons[i].visible) continue;
        disp.fillRect(g_icons[i].x, g_icons[i].y,
                      g_icons[i].w, g_icons[i].h, BBEP_BLACK);
    }
}

// ═══════════════════════════════════════════
//  Shift 指示块局部刷新（不触发全刷）
// ═══════════════════════════════════════════

void sysmode_refresh_shift_indicator(FASTEPD& disp) {
    const FontIndexHeader* hdr = utf8font_header();
    int font_h = hdr ? hdr->glyph_height : 100;
    int scr_w = disp.width();
    int scr_h = disp.height();

    // ── 计算电压位置（与 draw_statusbar 一致） ──
    const int s_w = utf8font_measure_text("SHIFT");
    const int s_x = scr_w * 3 / 4 - s_w / 2;
    int s_h = font_h;
    int s_y = scr_h - font_h - 20; // match the file-browser footer margin

    // ── 画/擦 shift 块 ──
    // The normal fast black/white waveform is used for this small overlay.

    // ── Native 行范围（rotation 90） ──
    int s, e, rot = disp.getRotation();
    if (rot == 90 || rot == 270) {
        s = scr_w - s_x - s_w;
        e = scr_w - s_x;             // inclusive: refresh width + 1
    } else {
        s = s_y;
        e = s_y + s_h;               // inclusive: refresh height + 1
    }

    if (disp.getMode() != BB_MODE_1BPP) {
        // A 4bpp full page occupies the storage aliased by the 1bpp history
        // plane. Initialize both overlay planes before the first partial.
        disp.begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);
    } else {
        disp.setMode(BB_MODE_1BPP);
    }
    disp.fillRect(s_x, s_y, s_w + 1, s_h, BBEP_WHITE);
    if (app_is_shift()) {
        utf8font_drawSentance_buf("SHIFT", s_x, s_y, scr_w - 5, font_h,
                                  disp.currentBuffer(), scr_w, scr_h);
    } else {
        // This footer slot is reserved exclusively for SHIFT. Force the old
        // comparison plane black across its one-pixel-expanded bounding box,
        // so hiding the label emits the same deliberate black-to-white cleanup
        // pulse used by the known-empty selection frames.
        disp.seed1bppPreviousBlackRect(s_x - 1, s_y - 1,
                                       s_w + 3, s_h + 2);
    }

    disp.partialUpdate(false, max(0, s - 2),
                       min(disp.height() - 1, e + 2));
    // Stay in 1bpp so a second SHIFT press can erase the existing indicator
    // using the comparison plane. Page rendering explicitly switches to 4bpp.
}

void sysmode_show_reader_action_indicator(FASTEPD& disp, const char* text) {
    const FontIndexHeader* hdr = utf8font_header();
    const int font_h = hdr ? hdr->glyph_height : 100;
    const int scr_w = disp.width();
    const int scr_h = disp.height();
    const int shift_w = utf8font_measure_text("SHIFT");
    const int action_w = utf8font_measure_text("saving");
    const int area_w = max(shift_w, action_w);
    const int center_x = scr_w * 3 / 4;
    const int area_x = center_x - area_w / 2;
    const int text_w = text && text[0] ? utf8font_measure_text(text) : 0;
    const int text_x = center_x - text_w / 2;
    const int y = scr_h - font_h - 20;

    int start, end;
    const int rotation = disp.getRotation();
    if (rotation == 90 || rotation == 270) {
        start = scr_w - area_x - area_w;
        end = scr_w - area_x;
    } else {
        start = y;
        end = y + font_h;
    }

    const bool rebuilt_overlay = disp.getMode() != BB_MODE_1BPP;
    if (rebuilt_overlay)
        disp.begin1bppOverlay(BBEP_WHITE, BBEP_WHITE);
    else
        disp.setMode(BB_MODE_1BPP);
    disp.fillRect(area_x - 1, y - 1, area_w + 3, font_h + 2, BBEP_WHITE);
    if (text && text[0]) {
        utf8font_drawSentance_buf(text, text_x, y, scr_w - 5, font_h,
                                  disp.currentBuffer(), scr_w, scr_h);
    } else if (rebuilt_overlay) {
        disp.seed1bppPreviousBlackRect(area_x - 1, y - 1,
                                       area_w + 3, font_h + 2);
    }
    disp.partialUpdate(false, max(0, start - 3),
                       min(disp.height() - 1, end + 3));
}

// ═══════════════════════════════════════════
//  图标预留接口
// ═══════════════════════════════════════════

int sysmode_icon_add(int x, int y, int w, int h) {
    if (g_icon_count >= SYSMODE_MAX_ICONS) return -1;
    int id = g_icon_count++;
    g_icons[id].x = x;
    g_icons[id].y = y;
    g_icons[id].w = w;
    g_icons[id].h = h;
    g_icons[id].visible = true;
    return id;
}

void sysmode_icon_set_visible(int id, bool visible) {
    if (id >= 0 && id < g_icon_count)
        g_icons[id].visible = visible;
}

void sysmode_icon_clear_all() {
    g_icon_count = 0;
}
