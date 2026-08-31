#include "power.h"
#include "btn.h"
#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_sleep.h>

namespace {

constexpr gpio_num_t PCA9535_INT_GPIO = GPIO_NUM_1;
constexpr uint32_t IDLE_SLEEP_MS = 10000;

bool g_initialized = false;
bool g_immediate_sleep = false;
bool g_auto_sleep_enabled = true;
uint32_t g_last_activity_ms = 0;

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

    if (!g_initialized)
        Serial.printf("sleep: init failed ext1=%d vddsdio=%d\n",
                      (int)wake_err, (int)ram_err);
}

void power_note_activity() {
    g_last_activity_ms = millis();
    g_immediate_sleep = false;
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
}

bool power_auto_sleep_enabled() { return g_auto_sleep_enabled; }

bool power_manager_poll() {
#if !READER_ENABLE_LIGHT_SLEEP
    return false;
#endif
    if (!g_initialized || !g_auto_sleep_enabled) return false;

    const uint32_t now = millis();
    const bool idle_due = (uint32_t)(now - g_last_activity_ms) >= IDLE_SLEEP_MS;
    if (!g_immediate_sleep && !idle_due) return false;

    // Reading port 1 clears any old PCA9535 interrupt. Do not sleep while a
    // button is held; otherwise the active-low wake source would wake at once.
    if ((t2_btnReadAll() & 0x0f) != 0x0f) {
        power_note_activity();
        return false;
    }
    delay(1);
    if (digitalRead((uint8_t)PCA9535_INT_GPIO) == LOW) {
        power_note_activity();
        return false;
    }

    g_immediate_sleep = false;
    Serial.flush();

    const esp_err_t err = esp_light_sleep_start();

    // millis() continues across light sleep. Start a fresh idle interval so a
    // wake event has time to be consumed before sleeping again.
    g_last_activity_ms = millis();
    if (err != ESP_OK)
        Serial.printf("sleep: light sleep failed err=%d\n", (int)err);
    return err == ESP_OK;
}
