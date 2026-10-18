// Host test: g++ -std=c++11 -Itest/btn_capture -Isrc
//           test/btn_capture/test.cpp src/btn.cpp -o tmp/btn_capture_test.exe
#include <cassert>
#include <cstdio>
#include "Arduino.h"
#include "Wire.h"
#include "btn.h"

TestWire Wire;
static uint32_t now;
static uint8_t keys = 0x0F;
uint32_t millis() { return now; }
void delay(unsigned long ms) { now += ms; }
int analogRead(uint8_t) { return 0; }
int sysmode_read_battery_mv() { return 4000; }
void bbepPCA9535PinMode(uint8_t, uint8_t) {}
void bbepPCA9535DigitalWrite(uint8_t, uint8_t) {}
uint8_t bbepPCA9535DigitalRead(uint8_t) { return 1; }
int bbepI2CReadRegister(unsigned char, unsigned char, unsigned char* data, int) {
    *data = keys << 2;
    return 0;
}
void loading_ui_poll() {}

static void sample(uint32_t elapsed, uint8_t state, bool interrupt = false) {
    now += elapsed;
    keys = state;
    if (interrupt) t2_btn_capture_record_current();
    else t2_btn_capture_poll();
}

static void expect(uint16_t expected_up, uint16_t expected_down) {
    uint16_t up, down;
    t2_btn_capture_take(&up, &down);
    assert(up == expected_up && down == expected_down);
    assert(!t2_btn_capture_pending());
}

static void click(uint8_t state) {
    sample(1, state);
    sample(20, state);
    sample(30, 0x0F);
    sample(20, 0x0F);
}

int main() {
    keys = 0x0E;
    t2_btn_capture_begin();
    // Release bounce plus the immediate pre-render interrupt sample must not
    // produce an action before the release has actually settled.
    sample(1, 0x0F, true);
    sample(1, 0x0F);
    sample(1, 0x0E);
    sample(1, 0x0E);
    sample(1, 0x0F);
    sample(1, 0x0F);
    expect(0, 0);
    sample(19, 0x0F);
    expect(0, 1);
    t2_btn_capture_end();
    expect(0, 0);

    t2_btn_capture_begin();
    click(0x0E);
    click(0x0E);
    expect(0, 2);
    click(0x0B);
    expect(1, 0);

    sample(1, 0x0E, true);
    sample(20, 0x0E);
    sample(1000, 0x0E);
    expect(0, 0);
    sample(1, 0x0F);
    sample(20, 0x0F);
    expect(0, 1);
    t2_btn_capture_end();
    click(0x0E);
    expect(0, 0);

    now = UINT32_MAX - 10;
    keys = 0x0E;
    t2_btn_capture_begin();
    sample(1, 0x0F);
    sample(20, 0x0F);
    expect(0, 1);
    t2_btn_capture_end();
    puts("PASS: bounce, interrupt sampling, double click, up, hold, inactive, timer wrap");
}
