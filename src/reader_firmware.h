#pragma once

#include <FastEPD.h>
#include "sysmode.h"
#include <stdio.h>

// These are enum values, so use C++ comparisons rather than preprocessor #if.
inline const char* reader_firmware_board(int board) {
    switch (board) {
    case BB_PANEL_TERMINATOR_2_0_8:
    case BB_PANEL_TERMINATOR_2_0: return "TERMINATORv2";
    case BB_PANEL_TERMINATOR_2_1_2: return "TERMINATORv2.1/2.2";
    case BB_PANEL_M5PAPERS3: return "M5PAPERS3";
    case BB_PANEL_INKPLATE6PLUS: return "INKPLATE6PLUS";
    case BB_PANEL_INKPLATE5V2: return "INKPLATE5V2";
    case BB_PANEL_V7_RAW: return "V7_RAW";
    case BB_PANEL_LILYGO_T5PRO: return "LILYGO_T5PRO";
    case BB_PANEL_LILYGO_T5P4: return "LILYGO_T5P4";
    case BB_PANEL_TRMNL_X: return "TRMNL_X";
    case BB_PANEL_EPDINKY_P4: return "EPDINKY_P4";
    case BB_PANEL_EPDINKY_P4_16: return "EPDINKY_P4_16";
    case BB_PANEL_EPDIY_V7: return "EPDIY_V7";
    case BB_PANEL_EPDIY_V7_16: return "EPDIY_V7_16";
    case BB_PANEL_CUSTOM: return "CUSTOM";
    case BB_PANEL_VIRTUAL: return "VIRTUAL";
    default: return "UNKNOWN";
    }
}

inline const char* reader_firmware_display(int display) {
    switch (display) {
    case BBEP_DISPLAY_EC060TC1: return "EC060TC1";
    case BBEP_DISPLAY_EC060KD1: return "EC060KD1";
    case BBEP_DISPLAY_ED0970TC1: return "ED0970TC1";
    case BBEP_DISPLAY_ED103TC2: return "ED103TC2";
    case BBEP_DISPLAY_ED052TC4: return "ED052TC4";
    case BBEP_DISPLAY_ED115OC1: return "ED115OC1";
    default: return "UNKNOWN";
    }
}

inline const char* reader_firmware_tag() {
    struct Tag {
        char value[65];
        Tag() {
            snprintf(value, sizeof(value), "%s,%s",
                     reader_firmware_display(READER_DISPLAY_PANEL),
                     reader_firmware_board(READER_PANEL_BOARD));
        }
    };
    static const Tag tag;
    return tag.value;
}
