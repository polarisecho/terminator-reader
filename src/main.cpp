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
#if PCB_VERSION == TERMINATOR2_2
    epaper.setKeepPowerAfterRefresh(true);
#endif
    t2_sys_init(epaper, rtc);
    power_manager_init();
    if (sysmode_alarm_boot()) power_request_deep_sleep();
    else sysmode_finish_boot();
}

void loop() {
    uint32_t refresh_serial = epaper.refreshSerial();
    while (1) {
        sysmode_alarm_poll();
        sysmode_handle_btn();
        app_process_captured_buttons();
        reader_document_poll();
        app_settings_poll();
        sysmode_alarm_update_footer();
        const uint32_t current = epaper.refreshSerial();
        if (current != refresh_serial || app_settings_log_refresh_active())
            power_note_display_activity();
        refresh_serial = current;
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


