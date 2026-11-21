#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "FastEPD.h"

struct Event { uint64_t time; char kind; int key; int value; };
static std::vector<Event> events;
static uint64_t now_us, ready_us, down_us, discharged_us;
static bool starting, stopping;
static uint8_t regs[256], pins[16], reg_pointer;
static int fail_write_reg, short_reads, corrupt_reads, fail_addresses;
static int remaining_failures;
static bool fail_pg_read, wake_stuck_high, pgood_stuck_low, pca_config_fault;
static uint8_t pca_reg;

static int64_t esp_timer_get_time() { return now_us; }
static void delayMicroseconds(unsigned us) { now_us += us; }
static void vTaskDelay(unsigned ms) { now_us += ms * 1000ULL; }

// Model control/status timing only, not electrical voltage or discharge slopes.
static uint8_t power_good() {
    if (stopping && now_us < discharged_us) {
        return now_us < down_us + 3000 ? 0xfa : 0x20;
    }
    if (starting && now_us >= ready_us) return 0xfa;
    return 0;
}

static void reset_registers() {
    memset(regs, 0, sizeof(regs));
    regs[0x09] = 0xe4; regs[0x0a] = 0x55;
    regs[0x0b] = 0x1e; regs[0x0c] = 0xe0;
}

static void bbepPCA9535DigitalWrite(uint8_t pin, uint8_t value) {
    events.push_back({now_us, 'P', pin, value});
    if (pin == 3 && !value && wake_stuck_high) return;
    const bool changed = pins[pin] != value;
    pins[pin] = value;
    if (pin == 3 && changed && value) reset_registers();
    if (pin == 1 && changed) {
        if (value) {
            starting = true;
            ready_us = std::max(now_us, stopping ? discharged_us : now_us) + 30000;
        } else {
            starting = false; stopping = true; down_us = now_us;
            const uint8_t timing = regs[0x0c];
            const int delays[] = {6, 12, 24, 48};
            unsigned ms = (timing & 2) ? 6 : 3;
            for (int shift : {2, 4, 6})
                ms += delays[(timing >> shift) & 3] * ((timing & 1) ? 16 : 1);
            discharged_us = now_us + (ms + 100) * 1000ULL;
        }
    }
}

static uint8_t bbepPCA9535DigitalRead(uint8_t pin) {
    return pin == 0 ? !pgood_stuck_low && power_good() == 0xfa : pins[pin];
}

static int bbepI2CWrite(uint8_t addr, uint8_t* data, int length) {
    if (addr == 0x20) {
        assert(length == 1 && (data[0] == 0 || data[0] == 6));
        pca_reg = data[0];
        return 1;
    }
    assert(addr == 0x68);
    reg_pointer = data[0];
    if (length == 1) {
        if (reg_pointer == 9 && fail_addresses) return 0;
        return 1;
    }
    if (data[0] == fail_write_reg && remaining_failures != 0) {
        if (remaining_failures > 0) --remaining_failures;
        return 0;
    }
    for (int i = 1; i < length; ++i) {
        regs[data[0] + i - 1] = data[i];
        events.push_back({now_us, 'R', data[0] + i - 1, data[i]});
    }
    return 1;
}

static int bbepI2CRead(uint8_t addr, uint8_t* data, int length) {
    if (addr == 0x20) {
        assert(length == 1);
        if (pca_reg == 6) {
            data[0] = pca_config_fault ? 0x19 : 0x11;
        } else {
            data[0] = (pins[7] << 7) | (pins[5] << 5) | (pins[3] << 3) |
                      (pins[2] << 2) | (pins[1] << 1);
        }
        return 1;
    }
    assert(addr == 0x68);
    for (int i = 0; i < length; ++i)
        data[i] = reg_pointer + i == 0x0f ? power_good() : regs[reg_pointer + i];
    // Supply matching bytes even on a short read to catch stale-buffer acceptance.
    if (reg_pointer == 9 && length == 4) {
        if (corrupt_reads) data[3] ^= 1;
        if (short_reads) return 3;
    }
    if (reg_pointer == 0x0f && fail_pg_read) return 0;
    return length;
}

static int bbepI2CReadRegister(uint8_t addr, uint8_t reg, uint8_t* data, int length) {
    bbepI2CWrite(addr, &reg, 1);
    bbepI2CRead(addr, data, length);
    return length;
}

#include "power_under_test.inc"

static FASTEPDSTATE panel(bool tc2, bool legacy = false) {
    fail_pg_read = wake_stuck_high = pgood_stuck_low = pca_config_fault = false;
    now_us = ready_us = down_us = discharged_us = 0;
    starting = stopping = false;
    memset(pins, 0, sizeof(pins)); reset_registers(); events.clear();
    fail_write_reg = -1; remaining_failures = -1;
    short_reads = corrupt_reads = fail_addresses = 0;
    FASTEPDSTATE state = {};
    state.native_width = legacy ? 1200 : tc2 ? 1872 : 2760;
    state.native_height = legacy ? 825 : tc2 ? 1404 : 2070;
    state.iVCOM = -1750;
    return state;
}

static const Event& find_event(char kind, int key, int value, size_t from = 0) {
    for (size_t i = from; i < events.size(); ++i) {
        const auto& e = events[i];
        if (e.kind == kind && e.key == key && e.value == value) return e;
    }
    assert(!"Missing event");
    return events[0];
}

static bool has_event(char kind, int key, int value) {
    for (const auto& e : events)
        if (e.kind == kind && e.key == key && e.value == value) return true;
    return false;
}

static void finish_shutdown(FASTEPDSTATE& state) {
    const uint64_t deadline = now_us + 1000000;
    while (EPDiyV7EinkPowerService(&state)) {
        assert(now_us < deadline);
        vTaskDelay(1);
    }
}

static void test_panel(bool tc2) {
    auto state = panel(tc2);
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_SUCCESS);
    assert(state.pwr_on);
    const uint8_t expected[] = {uint8_t(tc2 ? 0xe1 : 0xe4),
        uint8_t(tc2 ? 0xaa : 0x55), uint8_t(tc2 ? 0x1e : 0x1b),
        uint8_t(tc2 ? 0xe0 : 0x00)};
    for (int i = 0; i < 4; ++i) {
        assert(regs[9 + i] == expected[i]);
        assert(find_event('R', 9 + i, expected[i]).time < find_event('P', 1, 1).time);
    }
    // These compare event order/time against panel constraints, not source text.
    const uint64_t high_voltage = find_event('P', 1, 1).time;
    assert(find_event('P', 7, 0).time < high_voltage);
    assert(find_event('P', 5, 0).time < high_voltage);
    assert(find_event('R', 3, 175).time < high_voltage);
    assert(find_event('R', 4, 0).time < high_voltage);
    assert(high_voltage - find_event('R', 1, 0x20).time >= 100);
    const uint64_t vcom_on = find_event('P', 2, 1).time;
    assert(vcom_on >= ready_us + 100);
    assert(find_event('R', 1, 0x3f).time >= ready_us + 100);
    assert(find_event('P', 7, 1).time >= vcom_on + 1000);
    assert(find_event('P', 5, 1).time >= vcom_on + 1000);

    const size_t off_begin = events.size();
    assert(EPDiyV7EinkPower(&state, 0) == BBEP_SUCCESS);
    assert(!state.pwr_on && state.powerDownPhase != EPD_POWER_DOWN_IDLE);
    const uint64_t data_off = find_event('P', 7, 0, off_begin).time;
    assert(find_event('R', 1, 0x2f, off_begin).time >= data_off + 100);
    assert(find_event('P', 2, 0, off_begin).time >= data_off + 100);
    assert(find_event('P', 1, 0, off_begin).time >= data_off + 100);
    // The first lost PG must not immediately remove VDD or WAKEUP.
    vTaskDelay(6);
    assert(!bbepPCA9535DigitalRead(0));
    assert(EPDiyV7EinkPowerService(&state));
    assert(pins[3] && regs[1] == 0x2f);
    finish_shutdown(state);
    assert(find_event('R', 1, 0, off_begin).time >= discharged_us);
    assert(find_event('P', 3, 0, off_begin).time >= discharged_us);
    assert(!state.powerDownFault);
}

static void test_shutdown_failure(bool tc2, int failure) {
    auto state = panel(tc2);
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_SUCCESS);
    assert(EPDiyV7EinkPower(&state, 0) == BBEP_SUCCESS);
    fail_pg_read = failure == 0;
    wake_stuck_high = failure == 1;
    if (failure == 2) {
        fail_write_reg = 1;
        remaining_failures = 1;
    }
    finish_shutdown(state);
    assert(state.powerDownFault && state.powerDownPhase == EPD_POWER_DOWN_IDLE);
}

static void test_restart(bool tc2) {
    auto state = panel(tc2);
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_SUCCESS);
    assert(EPDiyV7EinkPower(&state, 0) == BBEP_SUCCESS);
    const uint64_t old_discharge = discharged_us;
    events.clear();
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_SUCCESS);
    assert(state.pwr_on && state.powerDownPhase == EPD_POWER_DOWN_IDLE);
    if (tc2) {
        // TC2 must finish its VDD-off tail before its retained cold-start reset.
        assert(find_event('R', 1, 0).time >= old_discharge);
        assert(find_event('P', 1, 1).time > old_discharge);
        assert(has_event('R', 9, 0xe1));
    } else {
        // Preserve OC1 rapid refresh: queue a restart without dropping VDD.
        assert(!has_event('R', 1, 0));
        assert(!has_event('P', 3, 0));
        assert(!has_event('R', 9, 0xe4));
    }
    assert(find_event('P', 2, 1).time >= ready_us + 100);
}

static void test_sequence_failure(bool tc2, int failure) {
    auto state = panel(tc2);
    if (failure == 0) fail_write_reg = 0x0b;
    if (failure == 1) fail_write_reg = 0x0c;
    if (failure == 2) corrupt_reads = 1;
    if (failure == 3) short_reads = 1;
    if (failure == 4) fail_addresses = 1;
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_IO_ERROR);
    assert(!state.pwr_on && !pins[3]);
    assert(!has_event('P', 1, 1) && !has_event('P', 2, 1));
    assert(!has_event('P', 7, 1) && !has_event('P', 5, 1));
}

static void test_retry() {
    auto state = panel(true);
    fail_write_reg = 0x0c; remaining_failures = 1;
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_SUCCESS);
    assert(regs[0x0c] == 0xe0 && state.pwr_on);
}

static void test_oc1_startup_timeout() {
    auto state = panel(false);
    pgood_stuck_low = true;
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_IO_ERROR);
    assert(!state.pwr_on && state.powerDownPhase == EPD_POWER_DOWN_IDLE);
    assert(!state.powerDownFault && bbepEPDiyV7OutputsOff() && regs[1] == 0);
    pgood_stuck_low = false;
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_SUCCESS);
    pca_config_fault = true;
    assert(EPDiyV7EinkPower(&state, 0) == BBEP_SUCCESS);
    finish_shutdown(state);
    assert(state.powerDownFault && !bbepEPDiyV7OutputsOff());
}

static void test_legacy() {
    auto state = panel(false, true);
    assert(EPDiyV7EinkPower(&state, 1) == BBEP_SUCCESS);
    assert(!has_event('R', 9, 0xe4));
    assert(find_event('P', 7, 1).time <= find_event('P', 1, 1).time);
    assert(EPDiyV7EinkPower(&state, 0) == BBEP_SUCCESS);
    assert(state.powerDownPhase == EPD_POWER_DOWN_IDLE);
}

int main() {
    for (bool tc2 : {false, true}) {
        test_panel(tc2);
        for (int fault = 0; fault < 3; ++fault) test_shutdown_failure(tc2, fault);
        test_restart(tc2);
        for (int fault = 0; fault < 5; ++fault) test_sequence_failure(tc2, fault);
    }
    test_retry(); test_legacy();
    test_oc1_startup_timeout();
    puts("TPS power: sequencing, startup timeout recovery and shutdown checks passed");
}
