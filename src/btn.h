#ifndef __BTN_H__
#define __BTN_H__

#include <stdint.h>

#define LED_ON bbepPCA9535DigitalWrite(9, 0) // 指示灯低有效
#define LED_OFF bbepPCA9535DigitalWrite(9, 1) // 指示灯高电平关闭


int bbepI2CInit(uint8_t sda, uint8_t scl, int bb);
void bbepPCA9535PinMode(uint8_t pin, uint8_t mode);
void bbepPCA9535DigitalWrite(uint8_t pin, uint8_t value);
uint8_t bbepPCA9535DigitalRead(uint8_t pin);


void t2_btn_init();
uint8_t t2_btnReadAll();
float readBatteryVoltage();
#endif
