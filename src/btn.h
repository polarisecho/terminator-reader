#ifndef __BTN_H__
#define __BTN_H__

#include <stdint.h>

#define LED_ON bbepPCA9535DigitalWrite(9, 0) // 指示灯低有效
#define LED_OFF bbepPCA9535DigitalWrite(9, 1) // 指示灯高电平关闭

// PCA9535 P1.7 (linear pin 15) is connected to the SD card-detect switch.
// The socket pulls SD-CD low while a card is inserted.
#define SD_CD_PCA_PIN        15
#define SD_CD_INSERTED_LEVEL 0

// PCF8563 open-drain INT is cascaded through PCA9535 P1.6.
#define RTC_INT_PCA_PIN       14
#define RTC_INT_ACTIVE_LEVEL  0


int bbepI2CInit(uint8_t sda, uint8_t scl, int bb);
void bbepPCA9535PinMode(uint8_t pin, uint8_t mode);
void bbepPCA9535DigitalWrite(uint8_t pin, uint8_t value);
uint8_t bbepPCA9535DigitalRead(uint8_t pin);


void t2_btn_init();
uint8_t t2_pca9535_read_port0();
uint8_t t2_pca9535_read_port1();
uint8_t t2_btnReadAll();
bool t2_sd_card_present();
void t2_btn_capture_begin();
void t2_btn_capture_poll();
void t2_btn_capture_record_current();
void t2_btn_capture_end();
bool t2_btn_capture_pending();
void t2_btn_capture_take(uint16_t* up, uint16_t* down);
void t2_btn_capture_update(void* user);
float readBatteryVoltage();
#endif
