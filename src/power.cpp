#include "power.h"
#include "btn.h"
#include "app_reader.h"
#include "reader_document.h"
#include "sysmode.h"
#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_sleep.h>

namespace {

constexpr gpio_num_t PCA9535_INT_GPIO = GPIO_NUM_1;
constexpr uint32_t IDLE_SLEEP_MS = 10000;
constexpr uint8_t TEST_DEEP_SLEEP_MINUTES = 1;
// Keep the completed RTC/deep-sleep path compiled but dormant until the two
// open-drain interrupt nets have external pull-ups fitted.
constexpr bool TEST_ENABLE_DEEP_SLEEP = false;
constexpr bool TEST_BYPASS_LIGHT_SLEEP = false;

bool g_initialized = false;
bool g_immediate_sleep = false;
bool g_auto_sleep_enabled = true;
uint32_t g_last_activity_ms = 0;
bool g_deep_timer_armed = false;
bool g_reader_paused_for_sleep = false;

void resume_reader_after_sleep() {
    if (!g_reader_paused_for_sleep) return;
    reader_document_set_reading_active(true);
    g_reader_paused_for_sleep = false;
}

void cancel_deep_timer() {
    if (g_deep_timer_armed) sysmode_rtc_timer_cancel();
    g_deep_timer_armed = false;
}

void enter_deep_sleep() {
    cancel_deep_timer();
    if (g_reader_paused_for_sleep && reader_document_is_open())
        reader_document_save_progress();

    LED_OFF;
    if (!sysmode_show_deep_sleep_screen()) {
        Serial.println("sleep-test: deep-sleep screen refresh failed; staying awake");
        resume_reader_after_sleep();
        g_last_activity_ms = millis();
        return;
    }

    // Clearing TF releases PCF8563 INT on port 1. Panel power-down also moves
    // PWR_GOOD/TPS_nINT on port 0. Both ports share the PCA9535 /INT output, so
    // acknowledge both banks after the display shutdown has fully settled.
    uint8_t port0 = 0xff;
    uint8_t port1 = 0xff;
    for (int i = 0; i < 3; ++i) {
        port0 = t2_pca9535_read_port0();
        port1 = t2_pca9535_read_port1();
        delay(5);
    }

    const int int_level = digitalRead((uint8_t)PCA9535_INT_GPIO);
    Serial.printf("sleep-test: final PCA P0=0x%02X P1=0x%02X ESP_INT=%d\n",
                  port0, port1, int_level);
    if (int_level == LOW) {
        Serial.println("sleep-test: PCA INT still low; refusing immediate-wake deep sleep");
        resume_reader_after_sleep();
        g_last_activity_ms = millis();
        return;
    }

    const uint64_t wake_mask = 1ULL << (uint8_t)PCA9535_INT_GPIO;
    const esp_err_t wake_err =
        esp_sleep_enable_ext1_wakeup(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW);
    // Light sleep retains external RAM; deep sleep is a cold-boot path and
    // must not keep the flash/PSRAM supply domain forced on.
    esp_sleep_pd_config(ESP_PD_DOMAIN_VDDSDIO, ESP_PD_OPTION_AUTO);
    Serial.printf("sleep: entering deep sleep after RTC countdown wake_cfg=%d\n",
                  (int)wake_err);
    Serial.flush();
    esp_deep_sleep_start();
}

} // namespace

void power_manager_init() {
#if !READER_ENABLE_LIGHT_SLEEP
    g_initialized = false;
    g_immediate_sleep = false;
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

    g_initialized = (wake_err == ESP_OK && ram_err == ESP_OK);
    g_last_activity_ms = millis();
    g_immediate_sleep = false;
    g_deep_timer_armed = false;
    g_reader_paused_for_sleep = false;
    if (!TEST_ENABLE_DEEP_SLEEP) {
        // PCF8563 survives an ESP reset, so explicitly stop a countdown left
        // by the diagnostic firmware while the feature is compiled dormant.
        sysmode_rtc_timer_cancel();
        t2_pca9535_read_port0();
        t2_pca9535_read_port1();
    }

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

bool power_display_off_due() {
    const uint32_t now = millis();
    return g_immediate_sleep ||
           (uint32_t)(now - g_last_activity_ms) >= IDLE_SLEEP_MS;
}

void power_request_light_sleep() {
#if !READER_ENABLE_LIGHT_SLEEP
    return;
#endif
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

bool power_manager_poll() {
#if !READER_ENABLE_LIGHT_SLEEP
    return false;
#endif
    if (!g_initialized || !g_auto_sleep_enabled) return false;

    if (TEST_BYPASS_LIGHT_SLEEP && g_deep_timer_armed) {
        const uint8_t rtc_flags = sysmode_rtc_interrupt_flags();
        if (rtc_flags & 0x04) {
            const uint8_t port1 = t2_pca9535_read_port1();
            Serial.printf("sleep-test: TF observed awake flags=0x%02X "
                          "P1=0x%02X ESP_INT=%d\n",
                          rtc_flags, port1,
                          digitalRead((uint8_t)PCA9535_INT_GPIO));
            enter_deep_sleep();
        } else if (rtc_flags & 0x08) {
            Serial.printf("sleep-test: AF observed awake flags=0x%02X\n",
                          rtc_flags);
            cancel_deep_timer();
            resume_reader_after_sleep();
            g_last_activity_ms = millis();
            return true;
        }
        return false;
    }

    const uint32_t now = millis();
    const bool idle_due = (uint32_t)(now - g_last_activity_ms) >= IDLE_SLEEP_MS;
    if (!g_immediate_sleep && !idle_due) return false;

    // Panel power-down changes inputs on port 0, while the buttons and RTC are
    // on port 1. Both banks share the PCA9535 /INT output, so acknowledge both
    // after the EPD power sequence has completely settled. Do not sleep while
    // a button is held; otherwise the active-low wake source would wake at once.
    t2_pca9535_read_port0();
    const uint8_t port1_before_sleep = t2_pca9535_read_port1();
    if (((port1_before_sleep >> 2) & 0x0f) != 0x0f) {
        power_note_activity();
        return false;
    }
    delay(1);
    if (digitalRead((uint8_t)PCA9535_INT_GPIO) == LOW) {
        power_note_activity();
        return false;
    }

    const bool deep_timeout_allowed =
        TEST_ENABLE_DEEP_SLEEP && app_deep_sleep_timeout_allowed();
    if (deep_timeout_allowed && !g_deep_timer_armed) {
        if (app_is_reader_mode() && reader_document_is_open()) {
            reader_document_set_reading_active(false);
            g_reader_paused_for_sleep = true;
        }
        g_deep_timer_armed =
            sysmode_rtc_timer_arm_minutes(TEST_DEEP_SLEEP_MINUTES);
        if (!g_deep_timer_armed)
            Serial.println("sleep: failed to arm PCF8563 countdown");
        else if (TEST_BYPASS_LIGHT_SLEEP)
            Serial.printf("sleep-test: light sleep bypassed; PCF8563 "
                          "countdown armed for %u minute\n",
                          TEST_DEEP_SLEEP_MINUTES);
        // Arming/clearing the RTC source can itself change PCA9535 P1.6.
        t2_pca9535_read_port1();
    } else if (!deep_timeout_allowed) {
        cancel_deep_timer();
        resume_reader_after_sleep();
    }

    g_immediate_sleep = false;
    Serial.flush();

    if (TEST_BYPASS_LIGHT_SLEEP) return false;

    while (true) {
        const esp_err_t err = esp_light_sleep_start();
        if (err != ESP_OK) {
            Serial.printf("sleep: light sleep failed err=%d\n", (int)err);
            cancel_deep_timer();
            resume_reader_after_sleep();
            return false;
        }

        // Read PCF status before acknowledging the cascaded PCA interrupt.
        const uint8_t rtc_flags = sysmode_rtc_interrupt_flags();
        // A transition on either PCA9535 bank may have caused this wake. Read
        // both banks so a harmless panel-power transition cannot hold /INT low
        // and make esp_light_sleep_start() return immediately forever.
        t2_pca9535_read_port0();
        const uint8_t port1 = t2_pca9535_read_port1();
        const bool button_down = ((port1 >> 2) & 0x0f) != 0x0f;

        if (g_deep_timer_armed && (rtc_flags & 0x04)) {
            enter_deep_sleep();
            return false; // esp_deep_sleep_start() normally never returns.
        }

        // A button or a future calendar alarm is real activity. Other PCA
        // input changes are allowed to wake electrically but retain the same
        // absolute countdown and immediately return to light sleep.
        if (button_down || (rtc_flags & 0x08)) {
            cancel_deep_timer();
            resume_reader_after_sleep();
            g_last_activity_ms = millis();
            return true;
        }

        delay(1);
        if (digitalRead((uint8_t)PCA9535_INT_GPIO) == LOW) {
            t2_pca9535_read_port0();
            t2_pca9535_read_port1();
        }
    }
}
