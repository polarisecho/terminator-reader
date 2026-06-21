#include <Arduino.h>
#include <Wire.h>
#include <stdio.h>
#include "FastEPD.h"
#include "Roboto_Black_40.h"
#include "btn.h"
#include <Pcf8563.h>

#include "utf8font.h"
#include "sd.h"
#include <JPEGDEC.h>
#include <PNGdec.h>

#include "img.h"
#include "app_reader.h"
#include "app_reader_menu.h"
#include "sysmode.h"


#define PCA9535_INT_GPIO 1

FASTEPD epaper;
PCF8563_Class rtc;

static const int SDA_PIN = 40;
static const int SCL_PIN = 39;
static const int SD_CLK_PIN = 42;
static const int SD_CMD_PIN = 41;
static const int SD_D0_PIN = 2;
static const uint32_t SD_FREQ_KHZ = 200000; 


uint8_t btnState = 0,rnum = 0;
static bool g_font_ready = false;

void draw_dabin()
{
  epaper.fillRect(150, 150, epaper.width()/2-300-150, epaper.height()-300-150, 0x00);
  epaper.fillRect(155, 155, epaper.width()/2-305-155, epaper.height()-305-155, 0x0F);

  epaper.fillRect( epaper.width()/2+300, 150, epaper.width()/2-300-150, epaper.height()-300-150, 0x00);
  epaper.fillRect( epaper.width()/2+305, 155, epaper.width()/2-305-155, epaper.height()-305-155, 0x0F);
  
  utf8font_drawSentance_4bpp("池东1", 170, 25,epaper.width()/2-300-150,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("电池供电中 95%", 1800, 25,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;


  utf8font_drawSentance_4bpp("传感器数据--", 170, 170,epaper.width()/2-300-150,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("水温1:20.1度", 170, 300,epaper.width()/2-300-150,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("水温2:19.8度", 170, 400,epaper.width()/2-300-150,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("PH:7.0", 170, 550,epaper.width()/2-300-150,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("溶解氧:4mg/L(!)过低", 170, 650,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  
  utf8font_drawSentance_4bpp("天气信息--",  epaper.width()/2+320, 170,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("2026.5.23-星期六",  epaper.width()/2+320, 300,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;

  utf8font_drawSentance_4bpp("晴，22-31度",  epaper.width()/2+320, 400,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("暂无降水",  epaper.width()/2+320, 500,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;

  epaper.fillRect(epaper.width()/2+325, 1200, epaper.width()/2-305-155-20,3, 0);
  utf8font_drawSentance_4bpp("今日投喂1次", epaper.width()/2+320, 1250,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("*已启动增氧", epaper.width()/2+320, 1400,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;

  utf8font_drawSentance_4bpp("上次刷新",epaper.width()/2-200, 200,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("11:10",epaper.width()/2-100, 300,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("下次刷新",epaper.width()/2-200, 400,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("11:20",epaper.width()/2-100, 500,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  
  utf8font_drawSentance_4bpp("系统状态",epaper.width()/2-200, 900,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp("正常",epaper.width()/2-100, 1100,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;

  utf8font_drawSentance_4bpp("立即刷新",epaper.width()/2-200,1900,10000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  
}


void setup() {
  Serial.begin(115200);
  delay(100);
  Wire.begin(SDA_PIN, SCL_PIN);
  rtc.begin(); 
  Serial.printf("Boot time: %lu ms\n", millis());
  if (sd_init(SD_CLK_PIN, SD_CMD_PIN, SD_D0_PIN, SD_FREQ_KHZ)) {
    if (!utf8font_init("/sdcard/default_font_100.fdx", "/sdcard/default_font_100.fnt")) {
      Serial.println("utf8font init failed");
    } else {
      g_font_ready = true;
    }
  }
  t2_btn_init(); // 初始化按钮输入
  epaper.initPanel(BB_PANEL_EPDIY_V7_16); // 初始化电子纸面板，指定面板类型（BBEP_DISPLAY_ED1150C1）以设置正确的分辨率和参数
  epaper.setPanelSize(BBEP_DISPLAY_ED1150C1) ;
  epaper.setRotation(90); // 设置屏幕旋转角度，确保内容正确显示
  utf8font_set_display_rotation(90, 2760, 2070); 
  utf8font_set_mode_callback([]() { return epaper.getMode(); });
}

void loop() {

  Serial.printf(" init: %lu ms\n", millis());
  // 固定使用 1bpp 做黑白测试，避免灰度波形干扰观察
  epaper.setMode(BB_MODE_1BPP);

  epaper.clearWhite(false); // 上电后先清屏并同步缓冲区
  Serial.printf(" clear: %lu ms\n", millis());
  epaper.setMode(BB_MODE_1BPP);

  //epaper.fillScreen(0x0f);

  // const char* tt="极星回响-晨昏线";
  // const char* line1 = "，。；：！？、…—～《》【】「」“”‘’（）·《》￥％＃＆＊＠『』〔〕…—－";
  // const char* line2 = "Аа Бб Вв Гг Дд Aa Àà Ââ Ææ Çç Ee Aa Ää Bb Cc Dd Ee Ff";

  // utf8font_drawSentance_buf(tt, 170, 180,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  // utf8font_drawSentance_buf(line1, 170, 300,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  // utf8font_drawSentance_buf(line2, 170, 520,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;

  // utf8font_drawSentance_buf("œ-ß-ñ-ã-õ-æ-ø-ð-þ-ř-ů-ł-ą-ő-ű-ğ-ı-ă-ț-ė-ų-ģ-ķ-ħ-ĉ-ŭ-ŵ-ŷ-ж-я-є-ї-ψ-ω", 50, 1000,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  // epaper.fullUpdate(false,false); // 全屏更新，更新完成后保持电源开启（true），不执行额外的清屏步骤（BBEP_CLEAR_NONE）
  // Serial.printf(" full update: %lu ms\n", millis());
  // delay(1000);
  // LED_OFF;

  app_set_mode(APP_MODE_READER);


  app_reader_init(epaper);
  menu_reader_init(epaper, 40, 20, epaper.width() - 40, 100);
  if(!menu_reader_is_1bpp())
  {
    menu_reader_toggle_mode();
  }
  menu_reader_open("/");
  sysmode_handle_btn();
  LED_OFF;
  epaper.fullUpdate(false,false);
  epaper.fillRect(0, 0, epaper.width(), epaper.height()/2, 0x01); // 
  epaper.fullUpdate(false,false); 
  while (1) 
  {
    // // 在进入睡眠前使能唤醒源
    // esp_sleep_enable_ext0_wakeup((gpio_num_t)PCA9535_INT_GPIO, 0);
    // esp_light_sleep_start();
    sysmode_handle_btn();
    delay(10);
  }
    //
}


