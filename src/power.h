#pragma once

#include <stdint.h>

// Set to 0 in platformio.ini while developing over USB. This is a compile-
// time switch because the current board has no dedicated VBUS sense input.
#ifndef READER_ENABLE_LIGHT_SLEEP
#define READER_ENABLE_LIGHT_SLEEP 1
#endif

// Initialize GPIO1/PCA9535-INT as the light-sleep wake source.
void power_manager_init();

// Keep the CPU awake while background work is active.
void power_note_activity();
void power_note_user_activity();

// The panel has its own idle clock so background Wi-Fi can stay up.
void power_note_display_activity();
bool power_display_off_due();
// Request shallow sleep after pre-rendering a non-SHIFT reading page.
void power_request_light_sleep();

// Call from the main loop after input/application processing. Returns true
// only after the CPU has just resumed from light sleep.
bool power_manager_poll();

// Runtime setting layered on top of READER_ENABLE_LIGHT_SLEEP. Turning this
// off is useful while debugging over USB; the compile-time switch remains the
// hard upper bound.
void power_set_auto_sleep_enabled(bool enabled);
bool power_auto_sleep_enabled();

// Inactivity before the shutdown page/deep sleep. Zero disables this stage;
// the automatic-power-saving switch also suspends it while debugging.
void power_set_sleep_timeout_minutes(uint8_t minutes);
uint8_t power_sleep_timeout_minutes();

// Explicit power-off, independent of automatic sleep preferences.
void power_request_deep_sleep();
