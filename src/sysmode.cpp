#include "sysmode.h"
#include <Preferences.h>
#include "reader_alarm.h"
#include "btn.h"
#include "loading_ui.h"
#include "app_reader.h"
#include "FastEPD.h"
#include "utf8font.h"
#include "vectorfont.h"
#include "system_text_screens.h"
#include "boot_cover.h"
#include "sd.h"
#include "ui_assets.h"
#include "power.h"
#include "reader_document.h"
#include <time.h>
#include "reader_footer_overlay.h"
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
void sysmode_portrait_size(int& width,int& height) {
    width = height = 0;
    if (!g_sys_epd) return;
    const int w = g_sys_epd->width(), h = g_sys_epd->height();
    width = w < h ? w : h;
    height = w < h ? h : w;
}
static bool g_epd_ready = false;
static PCF8563_Class* g_sys_rtc = nullptr;
static bool g_sd_ready = false;
static bool g_sd_mount_attempted = false;

static uint16_t g_alarm_minutes = 0xffff;
static bool g_alarm_boot = false;
static bool g_alarm_checkpoint_boot = false;
static uint64_t g_alarm_notice_until = 0;
static uint32_t g_alarm_notice_revision = 0, g_alarm_notice_serial = 0;
static bool g_alarm_armed = false;
static uint32_t g_alarm_poll_at = 0;
static bool g_alarm_poll_started = false;
static bool schedule_refresh_alarm();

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

static bool schedule_refresh_alarm() {
    const uint64_t now = sysmode_rtc_timestamp();
    if (!now) return false;
    const ReaderAlarmConfig config=reader_alarm_config();
    const bool test = reader_alarm_test_enabled();
    const uint64_t next = reader_alarm_next_trigger(config, now, test);
    if(!next){
        uint8_t status=0;return rtc_read_register(PCF8563_STATUS2_REG,&status)&&
            rtc_write_register(PCF8563_STATUS2_REG,(status&~(PCF8563_AF|PCF8563_AIE))|PCF8563_TF);
    }
    const uint8_t hour = (next / 3600) % 24, minute = (next / 60) % 60;
    const uint8_t values[] = {uint8_t((minute / 10) * 16 + minute % 10),
                              uint8_t((hour / 10) * 16 + hour % 10),
                              uint8_t((reader_alarm_day_of_month(next/86400)/10)*16+reader_alarm_day_of_month(next/86400)%10), 0x80};
    uint8_t status = 0;
    if (!rtc_read_register(PCF8563_STATUS2_REG, &status)) return false;
    // Preserve TF even if it arrives between the read and write. Clear only
    // the alarm flag and disable AIE while replacing its comparison fields.
    if (!rtc_write_register(PCF8563_STATUS2_REG, (status & ~0x0a) | PCF8563_TF)) return false;
    for (uint8_t i = 0; i < 4; ++i) {
        uint8_t actual = 0;
        if (!rtc_write_register(0x09 + i, values[i]) ||
            !rtc_read_register(0x09 + i, &actual) || actual != values[i]) return false;
    }
    if (!rtc_read_register(PCF8563_STATUS2_REG, &status) ||
        !rtc_write_register(PCF8563_STATUS2_REG, status | PCF8563_AF | PCF8563_TF | PCF8563_AIE) ||
        !rtc_read_register(PCF8563_STATUS2_REG, &status)) return false;
    return (status & PCF8563_AIE) && (!test || (status & PCF8563_AF) || sysmode_rtc_timestamp() < next);
}

bool sysmode_alarm_pending() { return g_alarm_notice_until != 0; }
uint64_t sysmode_alarm_notice_remaining_us() {
    const uint64_t now=sysmode_rtc_timestamp();
    return g_alarm_notice_until>now ? (g_alarm_notice_until-now)*1000000ULL : 0;
}
bool sysmode_alarm_boot() { return g_alarm_boot||g_alarm_checkpoint_boot; }
bool sysmode_alarm_format(char* out, size_t size) {
    if (!out || !size || !sysmode_alarm_pending()) return false;
    snprintf(out, size, "闹钟：%02u:%02u", g_alarm_minutes / 60, g_alarm_minutes % 60);
    return true;
}
void sysmode_alarm_poll() {
    if (g_alarm_poll_started && (uint32_t)(millis() - g_alarm_poll_at) < 200) return;
    g_alarm_poll_started = true;
    g_alarm_poll_at = millis();
    const uint64_t now=sysmode_rtc_timestamp();
    if (g_alarm_notice_until && now>=g_alarm_notice_until) g_alarm_notice_until=0;
    if (!now) {
        // Release a stale calendar interrupt, but leave the countdown timer alone.
        uint8_t status = 0;
        if (rtc_read_register(PCF8563_STATUS2_REG, &status))
            rtc_write_register(PCF8563_STATUS2_REG, (status & ~(PCF8563_AF | PCF8563_AIE)) | PCF8563_TF);
        g_alarm_boot = g_alarm_checkpoint_boot = g_alarm_armed = false;
        g_alarm_notice_until = 0;
        return;
    }
    uint8_t status = 0;
    if (!rtc_read_register(PCF8563_STATUS2_REG, &status)) return;
    if (status & PCF8563_AF) {
        uint8_t minute = 0, hour = 0;
        if (!rtc_read_register(0x09, &minute) || !rtc_read_register(0x0a, &hour)) return;
        const unsigned m = (minute >> 4) * 10 + (minute & 15);
        const unsigned h = (hour >> 4) * 10 + (hour & 15);
        const ReaderAlarmConfig config=reader_alarm_config();
        if (reader_alarm_trigger_matches(config, now, reader_alarm_test_enabled()) &&
            (now/60)%1440==h*60+m && !(minute & 0x80) && !(hour & 0x80) && m < 60 && h < 24)
        {
            g_alarm_minutes = h * 60 + m;
            // A delayed flag must not revive a notice from a previous minute.
            g_alarm_notice_until = now && (now/60)%1440==g_alarm_minutes ? (now/60+1)*60 : 0;
            ++g_alarm_notice_revision;
            g_alarm_notice_serial = g_sys_epd ? g_sys_epd->fullUpdateSerial() : 0;
        }
        else {g_alarm_notice_until=0;if(g_alarm_boot)g_alarm_checkpoint_boot=true;g_alarm_boot=false;}
        g_alarm_armed = false;
    }
    if (!g_alarm_armed) g_alarm_armed = schedule_refresh_alarm();
}

void sysmode_alarm_update_footer() {
    static uint32_t shown_revision = 0;
    static bool visible = false;
    static uint32_t overlay_serial = 0;
    if (!g_epd_ready || !g_sd_ready || g_alarm_boot) return;
    if (app_get_mode() == APP_MODE_IMAGE || app_get_mode() == APP_MODE_IMAGE_SET) {
        g_alarm_notice_until=0;
        reader_alarm_footer_discard();
        visible=false;
        return;
    }
    if (visible && overlay_serial != g_sys_epd->fullUpdateSerial()) {
        reader_alarm_footer_discard();
        visible=false;
    }
    // Any newer full screen owns the footer. Never replay a notice over it.
    if (g_sys_epd->fullUpdateSerial() != g_alarm_notice_serial) {
        g_alarm_notice_until=0;
        reader_alarm_footer_discard();
        visible=false;
        return;
    }
    if (!sysmode_alarm_pending()) {
        if (visible && reader_alarm_footer_restore(*g_sys_epd)) visible=false;
        if (!visible) reader_alarm_footer_discard();
        return;
    }
    if (visible && shown_revision==g_alarm_notice_revision) return;
    char alarm[32], battery[16], clock[16];
    sysmode_alarm_format(alarm, sizeof(alarm));
    sysmode_format_footer_battery(battery, sizeof(battery), sysmode_read_battery_mv());
    sysmode_format_rtc_time(clock, sizeof(clock));
    utf8font_select_font(UTF8FONT_BODY);
    if (reader_alarm_footer_overlay(*g_sys_epd, battery, alarm, clock,
                                   app_is_reader_mode() && app_is_shift())) {
        shown_revision=g_alarm_notice_revision;
        visible=true;
        overlay_serial=g_sys_epd->fullUpdateSerial();
    }
}

void sysmode_alarm_dismiss() {
    g_alarm_notice_until=0;
    sysmode_alarm_update_footer();
}

static int sys_get_mode() { return g_sys_epd ? g_sys_epd->getMode() : BB_MODE_1BPP; }

// 硬件引脚
#define SDA_PIN 40
#define SCL_PIN 39
#define SD_CLK  42
#define SD_CMD  41
#define SD_D0   2
#define SD_FREQ 40000

static SysMode g_sys_mode = SYSMODE_INIT;

static void init_flash_ascii() {
    if (!ui_assets_init()) {
        Serial.println("UI assets: missing or invalid");
        return;
    }
    for (uint8_t font = UTF8FONT_ASCII_40; font <= UTF8FONT_ASCII_72; ++font) {
        const auto id = static_cast<Utf8FontId>(font);
        const int em = utf8font_flash_ascii_size(id);
        char name[16];
        snprintf(name, sizeof(name), "ascii%d.fdx", em);
        const UiAsset index = ui_asset_find(name);
        snprintf(name, sizeof(name), "ascii%d.fnt", em);
        const UiAsset pixels = ui_asset_find(name);
        // An older asset image has no 72px entry and can still use 60px.
        if ((em != 72 || index.data || pixels.data) &&
            !utf8font_register_flash_ascii(id, index.data, index.size, pixels.data, pixels.size))
            Serial.printf("UI assets: invalid ASCII %dpx\n", em);
    }
}

static void draw_centered_ascii(FASTEPD& display, Utf8FontId font, const char* text, int y) {
    const uint8_t previous = utf8font_current_font();
    if (utf8font_select_font(font)) {
        const int x = max(0, (display.width() - utf8font_measure_text(text)) / 2);
        utf8font_drawSingleLine_buf(text, x, y, display.width(), utf8font_font_height(font),
            display.currentBuffer(), display.width(), display.height());
        utf8font_select_font(previous);
        return;
    }
    display.setFont(FONT_12x16);
    display.setTextColor(BBEP_BLACK);
    const int x = max(0, (display.width() - (int)strlen(text) * 12) / 2);
    display.drawString(text, x, y);
}

static bool sys_try_init_sd() {
#if READER_USE_SD_CD
    const bool card_present = t2_sd_card_present();
    Serial.printf("SD-CD: P1.7=%s\n", card_present ? "inserted" : "empty");
    if (!card_present) {
        g_sd_ready = false;
        Serial.println("SD: no card");
        return false;
    }
#endif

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
    if (!g_epd_ready) return;
    const uint8_t raw = t2_btnReadAll() & 0x0F;
    if (raw != g_button_candidate) {
        g_button_candidate = raw;
        g_button_same = 1;
    } else if (g_button_same < 2) {
        ++g_button_same;
        if (g_button_same >= 2) g_button_stable = raw;
    }
    const uint8_t btn = g_button_stable;
    if (raw != 0x0F) power_note_user_activity();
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

            g_alarm_boot = false;
            g_alarm_notice_until=0;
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
    setenv("TZ", "CST-8", 1);
    tzset();
    g_sys_epd = &epaper;
    g_sys_rtc = &rtc;
    Serial.begin(115200);
    delay(100);
    Wire.begin(SDA_PIN, SCL_PIN);
    rtc.begin();
    Serial.printf("RTC: boot time %s\n", sysmode_rtc_needs_sync() ? "invalid (voltage, date or I2C)" : "valid");
    const bool alarm_flag = (sysmode_rtc_interrupt_flags() & PCF8563_AF) != 0;
    // Hardware wake cause decides the route, independently of the old page
    // or a key level sampled after boot. A latched alarm wins this boot path.
    g_alarm_boot = !sysmode_rtc_needs_sync() && esp_reset_reason() == ESP_RST_DEEPSLEEP && alarm_flag;
    sysmode_alarm_poll();
    if (!g_alarm_boot) g_alarm_notice_until=0; // Opening the device clears old notices.
    Serial.printf("Boot: %lums reset_reason=%d wake_cause=%d ext1=0x%llX\n",
                  millis(), (int)esp_reset_reason(),
                  (int)esp_sleep_get_wakeup_cause(),
                  (unsigned long long)esp_sleep_get_ext1_wakeup_status());
    t2_btn_init();
    loading_ui_begin();
    init_flash_ascii();
    sys_try_init_sd();
    
    // ED115OC1 timing trial promoted from the LUT debugger. Other displays,
    // including ED103TC2, retain the selected board's default bus speed.
    const uint32_t panel_bus_speed =
        (READER_DISPLAY_PANEL == BBEP_DISPLAY_ED115OC1) ? 20000000U : 0U;
    int epd_rc = epaper.initPanel(READER_PANEL_BOARD, panel_bus_speed);
    if (epd_rc != BBEP_SUCCESS) {
        Serial.printf("EPD initPanel failed rc=%d\n", epd_rc);
        loading_ui_end();
        return;
    }

    epd_rc = epaper.setPanelSize(READER_DISPLAY_PANEL);
    if (epd_rc != BBEP_SUCCESS) {
        Serial.printf("EPD setPanelSize failed rc=%d\n", epd_rc);
        loading_ui_end();
        return;
    }
    g_epd_ready = true;
    epaper.setUpdateCallback(t2_btn_capture_update);
    loading_ui_init(epaper);

    epaper.setRotation(90);
    utf8font_set_display_rotation(90, epaper.height(), epaper.width());

    utf8font_set_mode_callback(sys_get_mode);
    if (sysmode_alarm_boot()) {
        Serial.printf("Boot display: %s\n", g_alarm_checkpoint_boot ? "RTC checkpoint, retaining screen" : "RTC alarm");
        loading_ui_end();
        return;
    }
    // Preserve FreeType's antialiased edge coverage in the Logo page.
    epaper.setMode(BB_MODE_4BPP);
    // Keep power through the framebuffer drawing stage. The following full
    // update is the final boot operation and owns the power-down request.
    epd_rc = epaper.clearWhite(true);
    if (epd_rc != BBEP_SUCCESS)
        Serial.printf("EPD clearWhite failed rc=%d\n", epd_rc);
    const uint32_t title_started = millis();
    const bool custom_cover = g_sd_ready && boot_cover_draw(epaper);
    if (!custom_cover) epaper.fillScreen(15);
    const bool large_title = custom_cover || system_draw_boot_title(epaper);
    Serial.printf("Boot title: vector=%d render_ms=%lu\n", large_title,
                  (unsigned long)(millis() - title_started));
    if (!large_title) {
        Serial.printf("Boot vector font: %s\n", vectorfont_error_string(vectorfont_last_error()));
        epaper.fillScreen(15);
        const int mark_bottom = system_draw_boot_mark(epaper, epaper.height() / 8);
        const int title_y = max(mark_bottom + 100, epaper.height() * 2 / 3);
        utf8font_drawSingleLine_buf("晨昏线",
            max(5, (epaper.width() - utf8font_measure_text("晨昏线")) / 2), title_y,
            epaper.width() - 5, 100, epaper.currentBuffer(), epaper.width(), epaper.height());
        draw_centered_ascii(epaper, UTF8FONT_ASCII_60, "Terminator", title_y + 150);
    }
    vectorfont_close();

    if (!g_sd_ready) {
        draw_centered_ascii(epaper, UTF8FONT_ASCII_40, "NO SD CARD", epaper.height() - 120);
    } else if (!large_title) {
        draw_centered_ascii(epaper, UTF8FONT_ASCII_40, "VECTOR FONT UNAVAILABLE", epaper.height() - 120);
    }

    epd_rc = epaper.fullUpdate(false, false);
    if (epd_rc != BBEP_SUCCESS)
        Serial.printf("EPD boot fullUpdate failed rc=%d\n", epd_rc);
    if (esp_reset_reason() == ESP_RST_DEEPSLEEP)
        Serial.printf("Boot display: cover refresh rc=%d\n", epd_rc);
    loading_ui_end();
}

uint8_t sysmode_rtc_interrupt_flags() {
    uint8_t status = 0;
    return rtc_read_register(PCF8563_STATUS2_REG, &status)
        ? status & (PCF8563_AF | PCF8563_TF) : 0;
}

bool sysmode_shutdown_sd_for_deep_sleep() {
    // Terminal main-loop path: rendering and synchronous I/O have returned.
    utf8font_deinit();
    sd_dir_close();
    sd_deinit();
    g_sd_ready = false;
    g_sd_mount_attempted = false;
    // Release the bus even on boards with an always-powered card.
    pinMode(SD_CLK, INPUT);
    pinMode(SD_CMD, INPUT);
    pinMode(SD_D0, INPUT);
#if READER_HAS_SD_POWER_SWITCH
    bbepPCA9535DigitalWrite(SD_POWER_PCA_PIN, 1);
    const auto read_pca = [](uint8_t reg, uint8_t& value) {
        constexpr uint8_t address = 0x20;
        Wire.beginTransmission(address);
        Wire.write(reg);
        if (Wire.endTransmission(false) != 0 ||
            Wire.requestFrom(address, uint8_t{1}) != 1) return false;
        value = Wire.read();
        return true;
    };
    constexpr uint8_t bit = 1U << (SD_POWER_PCA_PIN % 8);
    uint8_t direction = 0xff;
    uint8_t levels = 0;
    return read_pca(6 + SD_POWER_PCA_PIN / 8, direction) &&
           (direction & bit) == 0 &&
           read_pca(SD_POWER_PCA_PIN / 8, levels) && (levels & bit) != 0;
#else
    return true;
#endif
}

void sysmode_rtc_timer_cancel() {
    // Stop the countdown first, then clear TF/TIE while preserving a future
    // calendar alarm's AF/AIE state. Flag bits are cleared by writing zero.
    rtc_write_register(PCF8563_TIMER_CTRL_REG, 0x03); // TE=0, 1/60 Hz
    uint8_t status = 0;
    if (!rtc_read_register(PCF8563_STATUS2_REG, &status)) return;
    // Writing AF=1 leaves it unchanged, including an alarm arriving after
    // the read. Writing a sampled AF=0 could accidentally clear that alarm.
    const uint8_t next = PCF8563_AF | (status & PCF8563_AIE);
    rtc_write_register(PCF8563_STATUS2_REG, next);
}

bool sysmode_rtc_timer_stopped() {
    uint8_t status = 0xff, control = 0xff;
    return rtc_read_register(PCF8563_STATUS2_REG, &status) &&
           rtc_read_register(PCF8563_TIMER_CTRL_REG, &control) &&
           !(control & 0x80) && !(status & (PCF8563_TF | PCF8563_TIE));
}

bool sysmode_rtc_timer_arm_seconds(uint16_t seconds) {
    if (seconds == 0 || seconds > 255U * 60U) return false;
    const bool use_minutes = seconds > 255;
    const uint8_t ticks = use_minutes ? seconds / 60 : seconds;
    const uint8_t control = use_minutes ? 0x83 : 0x82;
    uint8_t status = 0;
    if (!rtc_read_register(PCF8563_STATUS2_REG, &status)) return false;

    // Keep calendar alarm enable/flag intact. TI/TP=0 holds INT low until TF
    // is cleared, so the PCA9535 cascade cannot miss a short interrupt pulse.
    if (!rtc_write_register(PCF8563_TIMER_CTRL_REG, 0x03) ||
        !rtc_write_register(PCF8563_STATUS2_REG,
                            PCF8563_AF | (status & PCF8563_AIE) | PCF8563_TIE) ||
        !rtc_write_register(PCF8563_TIMER_VALUE_REG, ticks) ||
        !rtc_write_register(PCF8563_TIMER_CTRL_REG, control)) {
        sysmode_rtc_timer_cancel();
        return false;
    }
    uint8_t actual_control = 0xff;
    uint8_t value = 0xff;
    const bool readback_ok =
        rtc_read_register(PCF8563_STATUS2_REG, &status) &&
        rtc_read_register(PCF8563_TIMER_CTRL_REG, &actual_control) &&
        rtc_read_register(PCF8563_TIMER_VALUE_REG, &value);
    // The first tick is asynchronous and may precede the readback.
    const bool ok = readback_ok && (status & PCF8563_TIE) &&
                    !(status & 0x10) && actual_control == control &&
                    (value == ticks || value == ticks - 1);
    if (!ok) {
        Serial.println("RTC timer: register verification failed");
        sysmode_rtc_timer_cancel();
    }
    return ok;
}

namespace {
bool g_sleep_screen_interrupted = false;
void sleep_screen_update(void* user) {
    t2_btn_capture_update(user);
    if ((t2_btnReadAll() & 0x0f) != 0x0f) g_sleep_screen_interrupted = true;
}

bool power_down_sleep_screen(FASTEPD& disp) {
    const int rc = disp.einkPower(0);
    const uint32_t started = millis();
    while (disp.servicePower() && (uint32_t)(millis() - started) < 1000) {
        sleep_screen_update(nullptr);
        delay(5);
    }
    sleep_screen_update(nullptr);
    return rc == BBEP_SUCCESS && disp.powerOffVerified();
}
}

bool sysmode_panel_power_off_verified() {
    return g_sys_epd && g_sys_epd->powerOffVerified();
}

bool sysmode_keep_boot_cover(){
 Preferences p;bool keep=true;if(p.begin("reader",true)){keep=p.getBool("sleep_cover",true);p.end();}return keep;
}
bool sysmode_set_keep_boot_cover(bool keep){
 Preferences p;if(!p.begin("reader",false))return false;const bool ok=p.putBool("sleep_cover",keep)==1;p.end();return ok;
}
bool sysmode_show_deep_sleep_screen() {
    if (!g_sys_epd) return false;
    if(g_alarm_checkpoint_boot||(!g_alarm_boot&&sysmode_get()==SYSMODE_INIT&&sysmode_keep_boot_cover())){
        // Preserve the e-paper image, but still complete electrical power-down.
        g_sleep_screen_interrupted = false;
        t2_btn_capture_begin();
        const bool powered_off = power_down_sleep_screen(*g_sys_epd);
        t2_btn_capture_end();
        return powered_off && !g_sleep_screen_interrupted;
    }

    FASTEPD& disp = *g_sys_epd;
    g_sleep_screen_interrupted = false;
    t2_btn_capture_begin();
    disp.setUpdateCallback(sleep_screen_update);
    // Big outline text needs grayscale; the ordinary shutdown page is mono.
    disp.setMode(g_alarm_boot ? BB_MODE_4BPP : BB_MODE_1BPP);
    disp.fillScreen(g_alarm_boot ? 15 : BBEP_WHITE);
    if (g_alarm_boot && boot_cover_draw(disp,true)) {
        // Custom image/time layers are painted locally before the single refresh.
    } else if (g_alarm_boot) {
        // The configured off-state alarm centers its HH:MM in
        // outline text. The Chinese label also exercises the second font.
        char wake[16];
        if (g_alarm_minutes < 1440)
            snprintf(wake, sizeof(wake), "%02u:%02u", g_alarm_minutes / 60, g_alarm_minutes % 60);
        else sysmode_format_rtc_time(wake, sizeof(wake));
        const uint32_t clock_started = millis();
        const bool large_clock = system_draw_alarm_clock(disp, wake);
        Serial.printf("Sleep clock: vector=%d render_ms=%lu\n", large_clock,
                      (unsigned long)(millis() - clock_started));
        if (!large_clock) {
            Serial.printf("Sleep vector font: %s\n", vectorfont_error_string(vectorfont_last_error()));
            disp.fillScreen(15);
            if (utf8font_font_loaded(UTF8FONT_ASCII_60) ||
                !utf8font_select_font(UTF8FONT_BODY)) {
                draw_centered_ascii(disp, UTF8FONT_ASCII_60, wake, disp.height() / 2 - 30);
            } else {
                const int x = max(5, (disp.width() - utf8font_measure_text(wake)) / 2);
                utf8font_drawSingleLine_buf(wake, x, disp.height() / 2 - 50,
                    disp.width() - 5, 100, disp.currentBuffer(), disp.width(), disp.height());
            }
        }
    } else {
        char time_text[16];
        sysmode_format_rtc_time(time_text, sizeof(time_text));
        if (!utf8font_select_font(UTF8FONT_BODY)) {
            draw_centered_ascii(disp, UTF8FONT_ASCII_60, time_text, disp.height() / 2 - 60);
            draw_centered_ascii(disp, UTF8FONT_ASCII_40, "POWER OFF - PRESS ANY KEY", disp.height() / 2 + 20);
        } else {
            const char* message = "已关机 · 按任意键开机";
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
        }
    }
    vectorfont_close();
    const int rc = disp.fullUpdate(g_alarm_boot ? CLEAR_NONE : CLEAR_FAST, true);
    Serial.printf("sleep: shutdown screen fullUpdate rc=%d\n", rc);
    disp.backupPlane();
    const bool powered_off = power_down_sleep_screen(disp);
    t2_btn_capture_end();
    disp.setUpdateCallback(t2_btn_capture_update);
    return rc == BBEP_SUCCESS && powered_off && !g_sleep_screen_interrupted;
}

// ═══════════════════════════════════════════
//  电池电压（IO4 = ADC1_CH3，分压 2/3）
// ═══════════════════════════════════════════

int sysmode_read_battery_mv() {
    static bool adc_configured = false;
    if (!adc_configured) {
        analogSetPinAttenuation(4, ADC_11db);
        adc_configured = true;
    }
    // 高阻分压由外部电容稳定；只读取一次校准毫伏值，不做多次平均。
    const uint32_t adc_mv = analogReadMilliVolts(4);
    // 分压比 2/3 → 电池电压 = ADC × 3/2，四舍五入到毫伏。
    return (int)((adc_mv * 3U + 1U) / 2U);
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

// Read the entire calendar in one I2C transaction. The library ignores I2C
// failures, so it cannot distinguish stale buffer contents from a real clock.
static bool rtc_read_valid_datetime(RTC_Date& now) {
    if (!g_sys_rtc) return false;
    uint8_t data[7];
    Wire.beginTransmission(PCF8563_I2C_ADDR);
    Wire.write((uint8_t)0x02);
    if (Wire.endTransmission(false) != 0 || Wire.requestFrom(PCF8563_I2C_ADDR, (uint8_t)7) != 7) return false;
    for (unsigned i = 0; i < 7; ++i) data[i] = Wire.read();
    if (data[0] & 0x80) return false; // VL: oscillator supply was too low.
    const uint8_t masks[] = {0x7f, 0x7f, 0x3f, 0x3f, 0x07, 0x1f, 0xff};
    unsigned v[7];
    for (unsigned i = 0; i < 7; ++i) {
        const uint8_t b = data[i] & masks[i];
        if ((b & 15) > 9 || (b >> 4) > 9) return false;
        v[i] = (b >> 4) * 10 + (b & 15);
    }
    const int year = (data[5] & 0x80 ? 1900 : 2000) + v[6];
    if (year < 2020 || v[5] < 1 || v[5] > 12 || v[3] < 1 ||
        v[2] > 23 || v[1] > 59 || v[0] > 59) return false;
    static const uint8_t days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (v[3] > days[v[5]-1] + (v[5] == 2 && leap)) return false;
    now = RTC_Date(year, v[5], v[3], v[2], v[1], v[0]);
    return true;
}

void sysmode_format_rtc_time(char* out, size_t out_size) {
    if (!out || !out_size) return;
    RTC_Date now;
    if (!rtc_read_valid_datetime(now)) { snprintf(out, out_size, "--:--"); return; }
    snprintf(out, out_size, "%02u:%02u", (unsigned)now.hour, (unsigned)now.minute);
}

bool sysmode_rtc_needs_sync() {
    RTC_Date now;
    return !rtc_read_valid_datetime(now);
}

uint64_t sysmode_rtc_timestamp() {
    RTC_Date now;
    if (!rtc_read_valid_datetime(now)) return 0;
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
    if (!g_sys_rtc || year < 2020 || year > 2099 || month < 1 || month > 12 ||
        day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 ||
        minute > 59 || second < 0 || second > 59) return false;
    const uint64_t old_timestamp = sysmode_rtc_timestamp();
    g_sys_rtc->setDateTime((uint16_t)year, (uint8_t)month, (uint8_t)day,
                           (uint8_t)hour, (uint8_t)minute, (uint8_t)second);
    // External RTC is Beijing civil time; system/TLS use UTC and FAT converts
    // through the configured local timezone.
    const uint64_t timestamp = sysmode_rtc_timestamp();
    tm expected = {};
    expected.tm_year = year - 1900; expected.tm_mon = month - 1;
    expected.tm_mday = day; expected.tm_hour = hour;
    expected.tm_min = minute; expected.tm_sec = second; expected.tm_isdst = 0;
    const time_t expected_utc = mktime(&expected);
    const uint64_t expected_local = expected_utc > 0 ? static_cast<uint64_t>(expected_utc) + 8 * 3600ULL : 0;
    if (!expected_local || timestamp < expected_local || timestamp > expected_local + 2) {
        Serial.println("RTC: write verification failed"); return false;
    }
    g_alarm_armed = false; // Recompute after phone/network clock correction.
    reader_document_clock_changed(old_timestamp, timestamp);
    setenv("TZ", "CST-8", 1);
    tzset();
    bool system_ok = false;
    if (timestamp) {
        timeval tv = {};
        tv.tv_sec = (time_t)(timestamp - 8 * 3600ULL);
        system_ok = settimeofday(&tv, nullptr) == 0;
    }
    Serial.printf("RTC: time sync %04d-%02d-%02d %02d:%02d:%02d system=%d\n",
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
                              int x, int y, int right_x, int line_height) {
    utf8font_draw_footer_line(text, x, y, right_x, line_height,
        disp.currentBuffer(), disp.width(), disp.height(), warning);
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
    sysmode_alarm_dismiss();
    const bool shifted = app_is_shift();
    // Non-reader full pages may already include SHIFT in their footer.
    // Reading pages always paint it separately, preserving the future frame.
    reader_footer_overlay(disp, shifted ? "SHIFT" : "",
                          !shifted && !app_is_reader_mode() ? "SHIFT" : nullptr);
}

void sysmode_show_reader_action_indicator(FASTEPD& disp, const char* text) {
    sysmode_alarm_dismiss();
    reader_footer_overlay(disp, text);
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

void sysmode_alarm_reconfigure(){g_alarm_armed=false;g_alarm_notice_until=0;}
