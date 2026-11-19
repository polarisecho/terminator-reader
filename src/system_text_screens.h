#pragma once

class FASTEPD;

// Draw into an already-cleared display buffer using its current mode/rotation.
// The caller owns refresh and vectorfont_close(), including on failure.
bool system_draw_boot_title(FASTEPD& display);
bool system_draw_alarm_clock(FASTEPD& display, const char* time_text);
// Original three-ring mark and central cross, independent of SD fonts.
// top is the mark's bounding-box top; returns the exclusive bottom edge.
int system_draw_boot_mark(FASTEPD& display, int top);
