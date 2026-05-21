#include <Arduino.h>
#include <Wire.h>
#include "FastEPD.h"
#include "Roboto_Black_40.h"
#include "btn.h"
#include <Pcf8563.h>
#include "mi.h"

#define PCA9535_INT_GPIO 1

FASTEPD epaper;
PCF8563_Class rtc;

static const int SDA_PIN = 40;
static const int SCL_PIN = 39;


uint8_t btnState = 0,rnum = 0;

void setup() {
  Serial.begin(115200);
  delay(1000);
  rtc.begin(); 
  Serial.printf("Boot time: %lu ms\n", millis());
}

void loop() {
  epaper.initPanel(BB_PANEL_EPDIY_V7_16); // 初始化电子纸面板，指定面板类型（BBEP_DISPLAY_ED1150C1）以设置正确的分辨率和参数
  epaper.setPanelSize(BBEP_DISPLAY_ED1150C1) ;

  t2_btn_init(); // 初始化按钮输入

  Serial.printf(" init: %lu ms\n", millis());
  // 固定使用 1bpp 做黑白测试，避免灰度波形干扰观察
  epaper.setMode(BB_MODE_1BPP);
  epaper.clearWhite(true); // 上电后先清屏并同步缓冲区
  Serial.printf(" clear: %lu ms\n", millis());
  // 单独测试加粗黑色 X
  epaper.fillScreen(0);
  epaper.loadG5Image(mi, 0, 0, BBEP_BLACK, BBEP_WHITE, 2.0f);

  epaper.setCursor(170, 180);
  epaper.setFont(Roboto_Black_40);
  epaper.setTextColor(1);
  epaper.println("PolarisEcho");
  epaper.println("");
  epaper.println("ED115OC1");
  epaper.println("2760*2070");

  // 通过平移多条线来加粗（3 像素）
  // epaper.drawLine(0, 0, epaper.width()-1, epaper.height()-1, 0);
  // epaper.drawLine(1, 0, epaper.width()-1, epaper.height()-2, 0);
  // epaper.drawLine(0, 1, epaper.width()-2, epaper.height()-1, 0);

  // epaper.drawLine(0, epaper.height()-1, epaper.width()-1, 0, 0);
  // epaper.drawLine(1, epaper.height()-1, epaper.width()-1, 1, 0);
  // epaper.drawLine(0, epaper.height()-2, epaper.width()-2, 0, 0);

  // epaper.fillRect(100, 100, 66, 100, 0);
  
  // 不再做额外 CLEAR_SLOW，避免刷新过程的灰乱/残影观感
  epaper.fullUpdate(false,false); // 全屏更新，更新完成后保持电源开启（true），不执行额外的清屏步骤（BBEP_CLEAR_NONE）
  Serial.printf(" full update: %lu ms\n", millis());
  LED_OFF;
  delay(3000);
  while (1) 
  {
    // 在进入睡眠前使能唤醒源
    esp_sleep_enable_ext0_wakeup((gpio_num_t)PCA9535_INT_GPIO, 0);
    esp_light_sleep_start();
    btnState = t2_btnReadAll();
    Serial.printf(" finish: %lu ms btn:%d\n", millis(),btnState);
    epaper.fillScreen(1);
    epaper.setCursor(170, 180);
    epaper.setFont(Roboto_Black_40);
    epaper.setTextColor(0);
    epaper.print("btn:");
    epaper.println(btnState);

    epaper.setCursor(170, 280);
    epaper.print("num:");
    epaper.print(rnum);
    rnum++;

    float voltage = readBatteryVoltage();
    epaper.setCursor(170, 380);
    epaper.print("bat:");
    epaper.print(voltage);

    RTC_Date dateTime = rtc.getDateTime();
    epaper.setCursor(170, 480);
    epaper.print("time:");
    epaper.print(dateTime.hour);
    epaper.print(":");
    epaper.print(dateTime.minute);
    epaper.print(":");
    epaper.print(dateTime.second);

    epaper.partialUpdate(false,false);
    delay(1000);
  }
}

