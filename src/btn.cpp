#include <Arduino.h>
#include <Wire.h>
#include "FastEPD.h"
#include "btn.h"
#include "loading_ui.h"
#include "sysmode.h"

static const int SDA_PIN = 40;
static const int SCL_PIN = 39;

extern int bbepI2CReadRegister(unsigned char addr, unsigned char reg,
                               unsigned char* data, int len);

static bool g_capture_active = false;
static uint8_t g_capture_stable = 0x0F;
static uint8_t g_capture_candidate = 0x0F;
static uint32_t g_capture_candidate_since = 0;
static constexpr uint32_t CAPTURE_DEBOUNCE_MS = 20;
static uint16_t g_capture_up = 0;
static uint16_t g_capture_down = 0;

// UI actions are release-triggered. A press may interrupt background work
// immediately, but it is queued only after the same key is released.
static void capture_released_edges(uint8_t old_state, uint8_t new_state)
{
    const uint8_t released = (uint8_t)~old_state & new_state & 0x0F;
    if ((released & 0x04) && g_capture_up != UINT16_MAX) ++g_capture_up;
    if ((released & 0x01) && g_capture_down != UINT16_MAX) ++g_capture_down;
}


void t2_btn_init()
{
    Wire.begin(SDA_PIN, SCL_PIN);
#if READER_HAS_SD_POWER_SWITCH
    // The output latch must be prepared before enabling the output driver.
    // Do not rely on unrelated button/LED register writes to power the card.
    bbepPCA9535DigitalWrite(SD_POWER_PCA_PIN, READER_TEST_SD_POWER_OFF ? 1 : 0);
    bbepPCA9535PinMode(SD_POWER_PCA_PIN, OUTPUT);
    delay(10);
#endif
    bbepPCA9535PinMode(10, INPUT); // BTN4
    bbepPCA9535PinMode(11, INPUT); // BTN3
    bbepPCA9535PinMode(12, INPUT); // BTN2
    bbepPCA9535PinMode(13, INPUT); // BTN1      按照电路图B号，顺序待定
    bbepPCA9535PinMode(RTC_INT_PCA_PIN, INPUT); // PCF8563 INT, PCA9535 P1.6
#if PCB_VERSION == TERMINATOR2_2
    // 2.2 has its CD pull-up removed. Latch low before enabling the driver,
    // including when the card-detect contact is already closed to ground.
    bbepPCA9535DigitalWrite(SD_CD_PCA_PIN, 0);
    bbepPCA9535PinMode(SD_CD_PCA_PIN, OUTPUT);
#else
    bbepPCA9535PinMode(SD_CD_PCA_PIN, INPUT);
#endif
    bbepPCA9535PinMode(9, OUTPUT); //指示灯，低有效
    LED_ON;
}

uint8_t btnRead(uint8_t btn)
{
    if (btn < 1 || btn > 4) {
        return -1; // Invalid button number
    }
    uint8_t pin = 10 + (4 - btn); // BTN1->13, BTN2->12, BTN3->11, BTN4->10
    return bbepPCA9535DigitalRead(pin);
}

static uint8_t read_pca9535_input_port(uint8_t port)
{
    uint8_t value = 0xFF;
    bbepI2CReadRegister(0x20, port, &value, 1);
    return value;
}

uint8_t t2_pca9535_read_port0() { return read_pca9535_input_port(0); }
uint8_t t2_pca9535_read_port1() { return read_pca9535_input_port(1); }
uint8_t t2_pca9535_read_config(uint8_t port) { return read_pca9535_input_port(6 + (port & 1)); }
uint8_t t2_pca9535_read_output(uint8_t port) { return read_pca9535_input_port(2 + (port & 1)); }

uint8_t t2_btnReadAll()
{
    // All four buttons are PCA9535 P1.2..P1.5. Reading the whole port also
    // acknowledges any cascaded RTC/SD input-change interrupt on this bank.
    const uint8_t port1 = t2_pca9535_read_port1();
    return (port1 >> 2) & 0x0F;
}

void t2_btn_capture_begin()
{
    const uint8_t raw = t2_btnReadAll();
    g_capture_stable = raw;
    g_capture_candidate = raw;
    g_capture_candidate_since = millis();
    g_capture_active = true;
}

void t2_btn_capture_poll()
{
    if (!g_capture_active) return;
    const uint8_t raw = t2_btnReadAll();
    const uint32_t now = millis();
    if (raw != g_capture_candidate) {
        g_capture_candidate = raw;
        g_capture_candidate_since = now;
        return;
    }
    if ((uint32_t)(now - g_capture_candidate_since) >= CAPTURE_DEBOUNCE_MS &&
        raw != g_capture_stable) {
        capture_released_edges(g_capture_stable, raw);
        g_capture_stable = raw;
    }
}

void t2_btn_capture_record_current()
{
    // Interrupts may abort rendering immediately, but must not bypass debounce
    // and turn contact bounce into another queued release.
    t2_btn_capture_poll();
}

void t2_btn_capture_end()
{
    if (g_capture_active) t2_btn_capture_poll();
    g_capture_active = false;
}

bool t2_btn_capture_pending()
{
    return g_capture_up != 0 || g_capture_down != 0;
}

void t2_btn_capture_take(uint16_t* up, uint16_t* down)
{
    if (up) *up = g_capture_up;
    if (down) *down = g_capture_down;
    g_capture_up = 0;
    g_capture_down = 0;
}

void t2_btn_capture_update(void* user)
{
    (void)user;
    t2_btn_capture_poll();
    loading_ui_poll();
}

#if READER_USE_SD_CD
bool t2_sd_card_present()
{
    // Debounce the mechanical card-detect contact. Boot only pays about 8 ms.
    uint8_t inserted_samples = 0;
    for (uint8_t i = 0; i < 5; ++i) {
        if (bbepPCA9535DigitalRead(SD_CD_PCA_PIN) == SD_CD_INSERTED_LEVEL) {
            ++inserted_samples;
        }
        if (i != 4) delay(2);
    }
    return inserted_samples >= 3;
}
#endif


/**
 * @brief  读取锂电池电压（经过 2/3 分压后连接到 ESP32-S3 的 ADC 引脚）
 * @return 电池电压（单位：V）
 */
float readBatteryVoltage() {
  return sysmode_read_battery_mv() / 1000.0f;
}
