#include "network_time.h"
#include "sysmode.h"
#include <Arduino.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <esp_timer.h>
#include <time.h>

namespace {
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
time_t received_utc = 0;
int64_t received_micros = 0;
bool received = false;
bool was_connected = false;
bool pending = false;
bool succeeded = false;
uint32_t started = 0;

void time_received(timeval* value) {
    // Network callback: no RTC/I2C, SD or display access here.
    portENTER_CRITICAL(&lock);
    received_utc = value->tv_sec;
    received_micros = esp_timer_get_time();
    received = true;
    portEXIT_CRITICAL(&lock);
}
}

void network_time_poll() {
    const bool connected = WiFi.status() == WL_CONNECTED && WiFi.localIP()[0];
    if (!connected) {
        if (was_connected) sntp_stop();
        was_connected = pending = false;
        succeeded = false;
        return;
    }
    if (!was_connected) {
        was_connected = pending = true;
        succeeded = false;
        started = millis();
        portENTER_CRITICAL(&lock);
        received = false;
        portEXIT_CRITICAL(&lock);
        sntp_set_time_sync_notification_cb(time_received);
        configTzTime("CST-8", "ntp.aliyun.com", "time.cloudflare.com", "pool.ntp.org");
    }
    if (!pending) return;
    time_t utc = 0;
    portENTER_CRITICAL(&lock);
    if (received) {
        utc = received_utc + (esp_timer_get_time() - received_micros) / 1000000;
        received = false;
    }
    portEXIT_CRITICAL(&lock);
    if (utc >= 1577836800) {
        // RTC stores local civil time; the ESP system clock remains UTC.
        const time_t local_seconds = utc + 8 * 3600;
        tm local = {};
        if (gmtime_r(&local_seconds, &local) &&
            sysmode_set_rtc_datetime(local.tm_year + 1900, local.tm_mon + 1,
                                    local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec)) {
            pending = false;
            succeeded = true;
            sntp_stop();
            Serial.println("RTC: network time synchronized");
        }
    }
    if (pending && millis() - started >= 15000) {
        pending = false;
        sntp_stop();
        Serial.println("RTC: network time unavailable; retaining RTC");
    }
}
bool network_time_pending() { return pending; }

bool network_time_succeeded() { return succeeded; }
