#include "power.h"
#include "btn.h"
#include "app_reader.h"
#include "reader_document.h"
#include "reader_cloud.h"
#include "network_time.h"
#include "sysmode.h"
#include "sleep_timeout.h"
#include <Arduino.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_system.h>
#if PCB_VERSION == TERMINATOR2_2 && defined(CONFIG_IDF_TARGET_ESP32S3)
#include <hal/usb_serial_jtag_ll.h>
#endif

namespace {

constexpr gpio_num_t PCA9535_INT_GPIO = GPIO_NUM_1;
constexpr uint32_t IDLE_SLEEP_MS = 10000;

bool g_initialized = false;
bool g_immediate_sleep = false;
bool g_shutdown_requested = false;
bool g_auto_sleep_enabled = true;
uint8_t g_sleep_timeout_minutes = DEFAULT_SLEEP_TIMEOUT_MINUTES;
uint32_t g_last_activity_ms = 0;
uint32_t g_last_display_activity_ms = 0;
bool g_deep_timer_armed = false;
bool g_reader_paused_for_sleep = false;

bool immediate_reader_sleep_due() {
    return g_immediate_sleep && app_is_reader_mode() && !app_is_shift();
}

void resume_reader_after_sleep() {
    if (!g_reader_paused_for_sleep) return;
    reader_document_set_reading_active(true);
    g_reader_paused_for_sleep = false;
}

void cancel_deep_timer() {
    if (g_deep_timer_armed) sysmode_rtc_timer_cancel();
    g_deep_timer_armed = false;
}

void abort_deep_sleep() {
    resume_reader_after_sleep();
    app_restore_after_cancelled_sleep();
    power_note_activity();
}

bool settle_wake_inputs(uint8_t& port0, uint8_t& port1,
                        uint8_t& changed0, uint8_t& changed1,
                        uint32_t minimum_ms) {
    // PCA9535 has no per-input interrupt mask. TPS PG/nINT and SD-CD share
    // /INT with the RTC/buttons, so all input transitions must settle first.
    const uint32_t started = millis();
    uint32_t stable_since = started;
    port0 = t2_pca9535_read_port0();
    port1 = t2_pca9535_read_port1();
    changed0 = changed1 = 0;
    while ((uint32_t)(millis() - started) < 1500) {
        delay(5);
        const uint8_t next0 = t2_pca9535_read_port0();
        const uint8_t next1 = t2_pca9535_read_port1();
        const uint8_t delta0 = (next0 ^ port0) & 0x11; // TPS PG, nINT
        const uint8_t delta1 = (next1 ^ port1) & 0xfc; // buttons, RTC, SD-CD
        changed0 |= delta0;
        changed1 |= delta1;
        port0 = next0;
        port1 = next1;
        if (((port1 >> 2) & 0x0f) != 0x0f || t2_btn_capture_pending()) return false;
        if (delta0 || delta1 || !(port1 & 0x40) ||
            digitalRead((uint8_t)PCA9535_INT_GPIO) == LOW)
            stable_since = millis();
        if ((uint32_t)(millis() - started) >= minimum_ms &&
            (uint32_t)(millis() - stable_since) >= 100) return true;
    }
    return false;
}

void disconnect_usb_for_deep_sleep() {
#if PCB_VERSION == TERMINATOR2_2 && defined(CONFIG_IDF_TARGET_ESP32S3)
    usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
    usb_serial_jtag_ll_enable_pad(false);
#if CONFIG_RTC_CLOCK_BBPLL_POWER_ON_WITH_USB
    // IDF 4.4 retains BBPLL when the USB TX endpoint is writable. With the
    // PHY disconnected, a pending packet cannot be acknowledged by the host.
    if (usb_serial_jtag_ll_txfifo_writable()) {
        const uint8_t byte = 0;
        usb_serial_jtag_ll_write_txfifo(&byte, 1);
        usb_serial_jtag_ll_txfifo_flush();
    }
#endif
#endif
}

void enter_deep_sleep() {
    sysmode_alarm_poll();
    // Verify the actual registers, not just our armed flag.
    sysmode_rtc_timer_cancel();
    g_deep_timer_armed = false;
    if (!sysmode_rtc_timer_stopped()) {
        power_note_activity();
        return;
    }
    // A visible page remains reading time throughout light sleep. Pause only
    // when it is actually replaced by the shutdown screen.
    if (app_is_reader_mode() && reader_document_is_open()) {
        reader_document_set_reading_active(false);
        g_reader_paused_for_sleep = true;
    }
    if (reader_document_is_open()) {
        // Normal close saves statistics and may request automatic upload.
        // The closed book must never be resumed by cloud power_note_activity().
        if (!app_close_book_for_sleep()) {
            abort_deep_sleep();
            return;
        }
        g_reader_paused_for_sleep = false;
    }
    const uint32_t sync_started = millis();
    while (reader_cloud_pending()) {
        network_time_poll();
        reader_cloud_poll();
        sysmode_alarm_poll();
        t2_btn_capture_poll();
        const uint8_t keys = t2_pca9535_read_port1();
        if (((keys >> 2) & 0x0f) != 0x0f || t2_btn_capture_pending() ||
            (uint32_t)(millis() - sync_started) >= 60000) {
            // Keep SD mounted on user input or timeout. Any in-flight request
            // continues under the normal app loop; no worker is cut off.
            abort_deep_sleep();
            return;
        }
        delay(10);
    }

    LED_OFF;
    if (!sysmode_show_deep_sleep_screen()) {
        Serial.println("sleep: shutdown screen/power-down failed; staying awake");
        abort_deep_sleep();
        return;
    }

    // Clearing TF releases PCF8563 INT on port 1. Panel power-down also moves
    // PWR_GOOD/TPS_nINT on port 0. Both ports share the PCA9535 /INT output, so
    // acknowledge both banks after the display shutdown has fully settled.
    uint8_t port0 = 0xff;
    uint8_t port1 = 0xff;
    uint8_t changed0 = 0, changed1 = 0;
    const bool settled = settle_wake_inputs(port0, port1, changed0, changed1, 300);
    const int int_level = digitalRead((uint8_t)PCA9535_INT_GPIO);
    Serial.printf("sleep: final PCA P0=0x%02X P1=0x%02X ESP_INT=%d\n",
                  port0, port1, int_level);
    if (!settled || int_level == LOW || !(port1 & (1U << 6)) ||
        t2_btn_capture_pending() || !sysmode_rtc_timer_stopped()) {
        Serial.println("sleep: interrupt/button active; cancelling deep sleep");
        abort_deep_sleep();
        return;
    }

    const uint64_t wake_mask = 1ULL << (uint8_t)PCA9535_INT_GPIO;
    const esp_err_t wake_err =
        esp_sleep_enable_ext1_wakeup(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW);
    // Light sleep retains external RAM; deep sleep is a cold-boot path and
    // must not keep the flash/PSRAM supply domain forced on.
    const esp_err_t ram_err =
        esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_AUTO);
    if (wake_err != ESP_OK || ram_err != ESP_OK) {
        esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_ON);
        abort_deep_sleep();
        Serial.println("sleep: deep-sleep configuration failed; staying awake");
        return;
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    // Commit after every cancellable check: close, unmount, then cut power.
    if (!sysmode_shutdown_sd_for_deep_sleep()) {
        Serial.println("sleep: SD power-off readback failed; rebooting to restore SD");
        Serial.flush();
        esp_restart();
        return;
    }
    // Clear supply-related PCA changes. Late input takes the cold-boot wake
    // path; never return to UI rendering with closed SD handles.
    if (!settle_wake_inputs(port0, port1, changed0, changed1, 100)) {
        Serial.println("sleep: wake inputs changed after SD shutdown; rebooting");
        Serial.flush();
        esp_restart();
        return;
    }
    Serial.println("sleep: entering deep sleep");
    Serial.flush();
    disconnect_usb_for_deep_sleep();
    esp_deep_sleep_start();
}

} // namespace

void power_manager_init() {
    // Load before the boot screen can sleep; settings UI initializes only
    // after the first button press. PCF8563 also survives an ESP reset.
    Preferences prefs;
    if (prefs.begin("reader", true)) {
        g_auto_sleep_enabled = prefs.getBool("auto_sleep", true);
        g_sleep_timeout_minutes = normalize_sleep_timeout(
            prefs.getUChar("sleep_minutes", DEFAULT_SLEEP_TIMEOUT_MINUTES));
        prefs.end();
    }
    sysmode_rtc_timer_cancel();
    t2_pca9535_read_port0();
    t2_pca9535_read_port1();
    g_last_display_activity_ms = millis();
    g_immediate_sleep = false;
#if !READER_ENABLE_LIGHT_SLEEP
    g_initialized = false;
    g_shutdown_requested = false;
    g_last_activity_ms = millis();
    return;
#endif
    pinMode((uint8_t)PCA9535_INT_GPIO, INPUT_PULLUP);

    // EXT1 has its own wake detector and does not change the normal GPIO
    // interrupt from FALLING to LOW_LEVEL. Sharing gpio_wakeup_enable() with
    // attachInterrupt() would otherwise create a continuous ISR storm.
    const uint64_t wake_mask = 1ULL << (uint8_t)PCA9535_INT_GPIO;
    const esp_err_t wake_err =
        esp_sleep_enable_ext1_wakeup(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW);

    // Flash and octal PSRAM share the external memory power domain. Keep it
    // powered so framebuffer, glyph cache and pre-rendered pages survive.
    const esp_err_t ram_err =
        esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_ON);

    g_shutdown_requested = false;
    g_initialized = (wake_err == ESP_OK && ram_err == ESP_OK);
    g_last_activity_ms = millis();
    g_deep_timer_armed = false;
    g_reader_paused_for_sleep = false;

    if (!g_initialized)
        Serial.printf("sleep: init failed ext1=%d vddsdio=%d\n",
                      (int)wake_err, (int)ram_err);
}

void power_note_activity() {
    g_last_activity_ms = millis();
    g_immediate_sleep = false;
    cancel_deep_timer();
    resume_reader_after_sleep();
}

void power_note_display_activity() {
    g_last_display_activity_ms = millis();
}

void power_note_user_activity() {
    power_note_display_activity();
    power_note_activity();
}

bool power_display_off_due() {
    return immediate_reader_sleep_due() ||
           (uint32_t)(millis() - g_last_display_activity_ms) >= IDLE_SLEEP_MS;
}

void power_request_light_sleep() {
    if (g_initialized && g_auto_sleep_enabled) g_immediate_sleep = true;
}

void power_set_auto_sleep_enabled(bool enabled) {
    g_auto_sleep_enabled = enabled;
    g_immediate_sleep = false;
    g_last_activity_ms = millis();
    if (!enabled) {
        cancel_deep_timer();
        resume_reader_after_sleep();
    }
}

bool power_auto_sleep_enabled() { return g_auto_sleep_enabled; }

void power_set_sleep_timeout_minutes(uint8_t minutes) {
    g_sleep_timeout_minutes = normalize_sleep_timeout(minutes);
    power_note_activity();
}

uint8_t power_sleep_timeout_minutes() { return g_sleep_timeout_minutes; }

void power_request_deep_sleep() { g_shutdown_requested = true; }

bool power_manager_poll() {
    if (g_shutdown_requested) {
        // Let the selecting key release before arming the active-low wake pin.
        if (((t2_pca9535_read_port1() >> 2) & 15) != 15 || t2_btn_capture_pending()) return false;
        g_shutdown_requested = false;
        enter_deep_sleep();
        return false;
    }
#if !READER_ENABLE_LIGHT_SLEEP
    return false;
#endif
    if (!g_initialized || !g_auto_sleep_enabled) return false;

    const uint32_t now = millis();
    const bool idle_due = (uint32_t)(now - g_last_activity_ms) >= IDLE_SLEEP_MS;
    if (!immediate_reader_sleep_due() && (!idle_due || !power_display_off_due())) return false;
    if (!sysmode_panel_power_off_verified()) {
        Serial.println("sleep: panel power-off unconfirmed; staying awake");
        power_note_activity();
        return false;
    }

    if (sysmode_rtc_interrupt_flags() & 0x08) {
        sysmode_alarm_poll();
        return true;
    }

    // Panel power-down changes inputs on port 0, while the buttons and RTC are
    // on port 1. Both banks share the PCA9535 /INT output, so acknowledge both
    // after the EPD power sequence has completely settled. Do not sleep while
    // a button is held; otherwise the active-low wake source would wake at once.
    t2_pca9535_read_port0();
    const uint8_t port1_before_sleep = t2_pca9535_read_port1();
    if (((port1_before_sleep >> 2) & 0x0f) != 0x0f || t2_btn_capture_pending()) {
        power_note_activity();
        return false;
    }
    delay(1);
    if (digitalRead((uint8_t)PCA9535_INT_GPIO) == LOW) {
        power_note_activity();
        return false;
    }

    const bool deep_timeout_allowed =
        g_sleep_timeout_minutes != 0 && app_deep_sleep_timeout_allowed();
    if (!deep_timeout_allowed) {
        cancel_deep_timer();
        resume_reader_after_sleep();
    }

    g_immediate_sleep = false;
    Serial.flush();

    while (true) {
        const bool had_notice=sysmode_alarm_pending();
        sysmode_alarm_poll();
        if(had_notice!=sysmode_alarm_pending()) return true;
        // Read PCF status before acknowledging the cascaded PCA interrupt.
        const uint8_t rtc_flags = sysmode_rtc_interrupt_flags();
        // A transition on either PCA9535 bank may have caused this wake. Read
        // both banks so a harmless panel-power transition cannot hold /INT low
        // and make esp_light_sleep_start() return immediately forever.
        t2_pca9535_read_port0();
        const uint8_t port1 = t2_pca9535_read_port1();
        const bool button_down = ((port1 >> 2) & 0x0f) != 0x0f ||
                                 t2_btn_capture_pending();

        // A button or a future calendar alarm is real activity. Other PCA
        // input changes are allowed to wake electrically but retain the same
        // absolute countdown and immediately return to light sleep.
        if (rtc_flags & 0x08) sysmode_alarm_poll();
        if (button_down) {
            power_note_activity();
            return true;
        }

        if (rtc_flags & 0x08) return true; // Refresh footer without resetting inactivity.

        if (deep_timeout_allowed) {
            const uint32_t remaining = sleep_timeout_remaining_ms(
                millis(), g_last_activity_ms, g_sleep_timeout_minutes);
            if (!remaining) {
                enter_deep_sleep();
                return false; // Normally a cold boot follows deep sleep.
            }
            if (!g_deep_timer_armed || (rtc_flags & 0x04)) {
                // Minute ticks can wake early. Always use the original
                // activity deadline; finish its remainder with second ticks.
                g_deep_timer_armed = sysmode_rtc_timer_arm_seconds(
                    static_cast<uint16_t>((remaining + 999) / 1000));
                if (!g_deep_timer_armed) {
                    sysmode_rtc_timer_cancel();
                    Serial.println("sleep: failed to arm RTC; retrying after idle");
                    power_note_activity();
                    return false;
                }
                // Clearing TF changes P1.6. Acknowledge that edge before sleep.
                const uint8_t after_arm = t2_pca9535_read_port1();
                if (((after_arm >> 2) & 0x0f) != 0x0f || t2_btn_capture_pending()) {
                    power_note_activity();
                    return true;
                }
            }
        }

        delay(1);
        // TF/AF may have arrived between the earlier status read and the PCA
        // acknowledgement. Read them again before sleeping without another
        // PCA acknowledgement, so an already-latched RTC event cannot be lost.
        const uint8_t pending_flags = sysmode_rtc_interrupt_flags();
        if ((pending_flags & 0x08) || (deep_timeout_allowed && (pending_flags & 0x04)))
            continue;
        if (digitalRead((uint8_t)PCA9535_INT_GPIO) == LOW) {
            // A newly asserted timer must be consumed before acknowledging
            // the cascade again. Other stuck inputs must not spin in sleep.
            if (sysmode_rtc_interrupt_flags() & 0x0c) continue;
            power_note_activity();
            return true;
        }
        const uint64_t notice_us=sysmode_alarm_notice_remaining_us();
        if(notice_us) esp_sleep_enable_timer_wakeup(notice_us);
        else esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
        const esp_err_t err = esp_light_sleep_start();
        if (err != ESP_OK) {
            Serial.printf("sleep: light sleep failed err=%d\n", (int)err);
            power_note_activity();
            return false;
        }
    }
}
