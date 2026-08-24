#include <Arduino.h>
#include "FastEPD.h"
#include "btn.h"
#include <Pcf8563.h>
#include "app_reader.h"
#include "reader_document.h"
#include "sysmode.h"
#include "power.h"
#include "app_settings.h"

FASTEPD epaper;
PCF8563_Class rtc;

void setup() {
    t2_sys_init(epaper, rtc);
    power_manager_init();
}

void loop() {
    while (1) {
        sysmode_handle_btn();
        app_process_captured_buttons();
        reader_document_poll();
        app_settings_poll();
        epaper.servicePower();
        if (power_display_off_due()) epaper.einkPower(0);
        const bool epd_power_busy = epaper.servicePower();
        if (!epd_power_busy && power_manager_poll()) {
            // Consume the wake button immediately while PCA9535 INT is still
            // asserted and the mechanical button is likely still held.
            sysmode_handle_btn();
            app_process_captured_buttons();
        }
        delay(10);
    }
}


