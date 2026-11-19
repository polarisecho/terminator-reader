#pragma once

#include <stdint.h>

// Persist minutes, not the menu index, so choices can be reordered safely.
constexpr uint8_t SLEEP_TIMEOUT_MINUTES[] = {0, 1, 5, 10, 15, 30, 60};
constexpr int SLEEP_TIMEOUT_COUNT = sizeof(SLEEP_TIMEOUT_MINUTES);
constexpr uint8_t DEFAULT_SLEEP_TIMEOUT_MINUTES = 10;

inline uint8_t normalize_sleep_timeout(uint8_t minutes) {
    for (uint8_t choice : SLEEP_TIMEOUT_MINUTES)
        if (choice == minutes) return minutes;
    return DEFAULT_SLEEP_TIMEOUT_MINUTES;
}

inline uint32_t sleep_timeout_remaining_ms(uint32_t now, uint32_t activity,
                                          uint8_t minutes) {
    const uint32_t timeout = uint32_t(minutes) * 60000U;
    const uint32_t elapsed = now - activity; // millis() rollover is intentional.
    return elapsed < timeout ? timeout - elapsed : 0;
}
