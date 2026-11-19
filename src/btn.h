#ifndef __BTN_H__
#define __BTN_H__

#include <stdint.h>
#include "pcb_version.h"

#define LED_ON bbepPCA9535DigitalWrite(9, 0) // 指示灯低有效
#define LED_OFF bbepPCA9535DigitalWrite(9, 1) // 指示灯高电平关闭

// PCA9535 P1.7 (linear pin 15) is connected to the SD card-detect switch.
// The socket pulls SD-CD low while a card is inserted.
#define SD_CD_PCA_PIN        15
#define SD_CD_INSERTED_LEVEL 0

// PCF8563 open-drain INT is cascaded through PCA9535 P1.6.
#define RTC_INT_PCA_PIN       14
#define RTC_INT_ACTIVE_LEVEL  0

// AO3401A high-side switch: P1.0 low enables SD_VCC (schematic 2026-10-20).
#define SD_POWER_PCA_PIN       8

// Diagnostic only: keep SD power off while still attempting the normal mount.
#ifndef READER_TEST_SD_POWER_OFF
#define READER_TEST_SD_POWER_OFF 0
#endif


int bbepI2CInit(uint8_t sda, uint8_t scl, int bb);
void bbepPCA9535PinMode(uint8_t pin, uint8_t mode);
void bbepPCA9535DigitalWrite(uint8_t pin, uint8_t value);
uint8_t bbepPCA9535DigitalRead(uint8_t pin);


void t2_btn_init();
uint8_t t2_pca9535_read_port0();
uint8_t t2_pca9535_read_port1();
uint8_t t2_pca9535_read_config(uint8_t port);
uint8_t t2_pca9535_read_output(uint8_t port);
uint8_t t2_btnReadAll();
#if READER_USE_SD_CD
bool t2_sd_card_present();
#endif
void t2_btn_capture_begin();
void t2_btn_capture_poll();
void t2_btn_capture_record_current();
void t2_btn_capture_end();
bool t2_btn_capture_pending();
void t2_btn_capture_take(uint16_t* up, uint16_t* down);
void t2_btn_capture_update(void* user);
float readBatteryVoltage();
#endif
