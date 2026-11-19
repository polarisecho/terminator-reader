#include "reader_firmware.h"
#include <cassert>
#include <cstring>

int main(int argc, char** argv) {
    assert(argc == 2);
    assert(!strcmp(reader_firmware_tag(), argv[1]));
    assert(strlen(reader_firmware_tag()) <= 64);
    assert(!strstr(reader_firmware_tag(), "BBEP_"));
    assert(!strstr(reader_firmware_tag(), "BB_PANEL_"));
    assert(!strcmp(reader_firmware_display(BBEP_DISPLAY_EC060TC1), "EC060TC1"));
    assert(!strcmp(reader_firmware_display(BBEP_DISPLAY_EC060KD1), "EC060KD1"));
    assert(!strcmp(reader_firmware_display(BBEP_DISPLAY_ED0970TC1), "ED0970TC1"));
    assert(!strcmp(reader_firmware_display(BBEP_DISPLAY_ED103TC2), "ED103TC2"));
    assert(!strcmp(reader_firmware_display(BBEP_DISPLAY_ED052TC4), "ED052TC4"));
    assert(!strcmp(reader_firmware_display(BBEP_DISPLAY_ED115OC1), "ED115OC1"));
}
