#include <Arduino.h>
#include "FastEPD.h"
#include "btn.h"
#include <Pcf8563.h>
#include "app_reader.h"
#include "sysmode.h"

#define PCA9535_INT_GPIO 1

FASTEPD epaper;
PCF8563_Class rtc;

void setup() {
    t2_sys_init(epaper, rtc);
}

void loop() {
    
    //sysmode_handle_btn();
    while (1) {
        sysmode_handle_btn();
        delay(10);
    }
}


