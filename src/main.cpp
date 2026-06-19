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

bool load_bmp_from_sd(FASTEPD& disp, const char* path, int x, int y, int fg, int bg) {
  if (!path || !path[0]) return false;
  FILE* f = fopen(path, "rb");
  if (!f) return false;
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (size <= 0) {
    fclose(f);
    return false;
  }
  uint8_t* buf = (uint8_t*)malloc((size_t)size);
  if (!buf) {
    fclose(f);
    return false;
  }
  size_t n = fread(buf, 1, (size_t)size, f);
  fclose(f);
  if (n != (size_t)size) {
    free(buf);
    return false;
  }
  int rc = disp.loadBMP(buf, x, y, fg, bg);
  free(buf);
  return rc == BBEP_SUCCESS;
}

static void print_glyph_debug(uint16_t cp) {
  const GlyphInfo* gi = utf8font_find_glyph(cp);
  if (!gi) {
    Serial.printf("glyph 0x%04X not found\n", cp);
    return;
  }
  Serial.printf("glyph 0x%04X: w=%u offx=%u offy=%u adv=%u data_off=%u size=%u\n",
                gi->codepoint, gi->glyph_width, gi->glyph_offset_width, gi->glyph_offset_height,
                gi->advance_width, (unsigned)gi->data_offset, gi->data_size);
  if (gi->data_size == 0) {
    Serial.println("glyph data empty");
    return;
  }
  uint8_t* buf = (uint8_t*)malloc(gi->data_size);
  if (!buf) {
    Serial.println("glyph buffer alloc failed");
    return;
  }
  GlyphInfo gi_copy;
  if (!utf8font_read_glyph(cp, buf, gi->data_size, &gi_copy)) {
    Serial.println("glyph read failed");
    free(buf);
    return;
  }
  Serial.print("glyph bytes:");
  for (uint16_t i = 0; i < gi->data_size; i++) {
    if ((i & 15) == 0) Serial.print("\n");
    Serial.printf("%02X ", buf[i]);
  }
  Serial.print("\n");
  free(buf);
}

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
  delay(1000);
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
}

void loop() {
  //print_glyph_debug('a');
  epaper.initPanel(BB_PANEL_EPDIY_V7_16); // 初始化电子纸面板，指定面板类型（BBEP_DISPLAY_ED1150C1）以设置正确的分辨率和参数
  epaper.setPanelSize(BBEP_DISPLAY_ED1150C1) ;
  //print_glyph_debug('a');
  t2_btn_init(); // 初始化按钮输入
  
  Serial.printf(" init: %lu ms\n", millis());
  // 固定使用 1bpp 做黑白测试，避免灰度波形干扰观察
  epaper.setMode(BB_MODE_1BPP);
  epaper.clearWhite(false); // 上电后先清屏并同步缓冲区
  Serial.printf(" clear: %lu ms\n", millis());
  epaper.setMode(BB_MODE_4BPP);
  epaper.fillScreen(0x0F);

  Serial.printf(" PNGst: %lu ms\n", millis());
  Serial.printf(" PNGed: %lu ms ok=%d\n", millis(), ok);
  const char* tt="极星回响-晨昏线";
  const char* line1 = "，。；：！？、…—～《》【】「」“”‘’（）·《》￥％＃＆＊＠『』〔〕…—－";
  const char* line2 = "Аа Бб Вв Гг Дд Aa Àà Ââ Ææ Çç Ee Aa Ää Bb Cc Dd Ee Ff";

  utf8font_drawSentance_4bpp(tt, 170, 180,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp(line1, 170, 300,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;
  utf8font_drawSentance_4bpp(line2, 170, 520,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;

  utf8font_drawSentance_4bpp("œ-ß-ñ-ã-õ-æ-ø-ð-þ-ř-ů-ł-ą-ő-ű-ğ-ı-ă-ț-ė-ų-ģ-ķ-ħ-ĉ-ŭ-ŵ-ŷ-ж-я-є-ї-ψ-ω", 50, 1000,2000,100, epaper.currentBuffer(), epaper.width(), epaper.height()) ;

  // utf8font_draw_glyph_4bpp(decode_utf8_to_codepoint("极", 3), 170, 580, epaper.currentBuffer(), epaper.width(), epaper.height());
  // utf8font_draw_glyph_4bpp(0x661F, 270, 780, epaper.currentBuffer(), epaper.width(), epaper.height());

  // utf8font_draw_glyph_4bpp(0x56DE, 370, 180, epaper.currentBuffer(), epaper.width(), epaper.height());
  // utf8font_draw_glyph_4bpp(0x54CD, 470, 180, epaper.currentBuffer(), epaper.width(), epaper.height());
  // 不再做额外 CLEAR_SLOW，避免刷新过程的灰乱/残影观感
  epaper.fullUpdate(false,false); // 全屏更新，更新完成后保持电源开启（true），不执行额外的清屏步骤（BBEP_CLEAR_NONE）
  Serial.printf(" full update: %lu ms\n", millis());
  delay(1000);
  //epaper.einkPower(0);
  // epaper.setMode(BB_MODE_4BPP);
  // epaper.fillScreen(0x0F); // 4bpp 模式下，0x0F 是全白
  // //print_glyph_debug('a');
  

  // epaper.fullUpdate(false,false); 
  LED_OFF;
  delay(3000);
  while (1) 
  {
    // // 在进入睡眠前使能唤醒源
    // esp_sleep_enable_ext0_wakeup((gpio_num_t)PCA9535_INT_GPIO, 0);
    // esp_light_sleep_start();
    // epaper.fillScreen(1);

    // btnState = t2_btnReadAll();
    // Serial.printf(" finish: %lu ms btn:%d\n", millis(),btnState);
    // epaper.fillScreen(1);
    // epaper.setCursor(170, 180);
    // epaper.setFont(Roboto_Black_40);
    // epaper.setTextColor(0);
    // epaper.print("btn:");
    // epaper.println(btnState);

    // epaper.setCursor(170, 280);
    // epaper.print("num:");
    // epaper.print(rnum);
    // rnum++;

    // float voltage = readBatteryVoltage();
    // epaper.setCursor(170, 380);
    // epaper.print("bat:");
    // epaper.print(voltage);

    // RTC_Date dateTime = rtc.getDateTime();
    // epaper.setCursor(170, 480);
    // epaper.print("time:");
    // epaper.print(dateTime.hour);
    // epaper.print(":");
    // epaper.print(dateTime.minute);
    // epaper.print(":");
    // epaper.print(dateTime.second);

    // epaper.fullUpdate(false,false);
    delay(1000);
  }
}

