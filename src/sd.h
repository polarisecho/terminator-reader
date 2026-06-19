#pragma once

#include <stdint.h>

bool sd_init(uint8_t clk, uint8_t cmd, uint8_t d0, uint32_t freq_khz);
void sd_deinit();
bool sd_reinit();
