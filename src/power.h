#pragma once

// Initialize GPIO1/PCA9535-INT as the light-sleep wake source.
void power_manager_init();

// Record user activity and restart the 10-second idle timeout.
void power_note_activity();

// Enter light sleep at the next safe main-loop idle point.
void power_request_light_sleep();

// Call from the main loop after input/application processing. Returns true
// only after the CPU has just resumed from light sleep.
bool power_manager_poll();
