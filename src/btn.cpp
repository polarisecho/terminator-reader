#include <Arduino.h>
#include <Wire.h>
#include "FastEPD.h"
#include "btn.h"

static const int SDA_PIN = 40;
static const int SCL_PIN = 39;


void t2_btn_init()
{
    Wire.begin(SDA_PIN, SCL_PIN);
    bbepPCA9535PinMode(10, INPUT); // BTN4
    bbepPCA9535PinMode(11, INPUT); // BTN3
    bbepPCA9535PinMode(12, INPUT); // BTN2
    bbepPCA9535PinMode(13, INPUT); // BTN1      按照电路图B号，顺序待定
    bbepPCA9535PinMode(SD_CD_PCA_PIN, INPUT); // SD-CD, PCA9535 P1.7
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

uint8_t t2_btnReadAll()
{
    uint8_t state = 0;
    for (uint8_t i = 1; i <= 4; i++) {
        state |= (btnRead(i) << (4 - i)); // BTN1->bit3, BTN2->bit2, BTN3->bit1, BTN4->bit0
    }
    return state;
}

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


/**
 * @brief  读取锂电池电压（经过 2/3 分压后连接到 ESP32-S3 的 ADC 引脚）
 * @param  adcPin  ADC 引脚编号，例如 4（对应 GPIO4）
 * @return 电池电压（单位：V）
 */
float readBatteryVoltage() {
  const float ADC_MAX = 4095.0;      // 12位 ADC 最大值
  const float V_REF  = 3.3;          // ADC 参考电压（衰减 11dB 时量程 ~3.3V）
  const float DIVIDER_RATIO = 2.0 / 3.0; // 分压比：V_adc = V_bat * (2/3)

  int raw = analogRead(4);
  float v_adc = (raw / ADC_MAX) * V_REF;
  float v_bat = v_adc / DIVIDER_RATIO;
  return v_bat;
}
