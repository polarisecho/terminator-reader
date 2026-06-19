#include "sd.h"
#include <Arduino.h>
#include <SD_MMC.h>

static uint8_t g_sd_clk = 0;
static uint8_t g_sd_cmd = 0;
static uint8_t g_sd_d0 = 0;
static uint32_t g_sd_freq_khz = 0;

bool sd_init(uint8_t clk, uint8_t cmd, uint8_t d0, uint32_t freq_khz) {
    g_sd_clk = clk;
    g_sd_cmd = cmd;
    g_sd_d0 = d0;
    g_sd_freq_khz = freq_khz;
    if (!SD_MMC.setPins(clk, cmd, d0, -1, -1, -1)) {
        Serial.println("SD_MMC setPins failed");
        return false;
    }
    if (SD_MMC.begin("/sdcard", true, false, freq_khz)) {
        return true;
    }
    Serial.printf("SD_MMC init failed (freq %lu kHz)\n", (unsigned long)freq_khz);
    return false;
}

bool sd_reinit() {
    SD_MMC.end();
    delay(5);
    if (g_sd_freq_khz == 0) {
        Serial.println("SD_MMC reinit skipped (no saved pins)");
        return false;
    }
    return sd_init(g_sd_clk, g_sd_cmd, g_sd_d0, g_sd_freq_khz);
}

void sd_deinit() {
    SD_MMC.end();
}
