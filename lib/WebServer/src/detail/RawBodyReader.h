#pragma once
#include <stddef.h>
#include <stdint.h>

// Read only this request's remaining body, in bulk. Timeout measures lack of
// progress, not total upload duration. Clock/pause are injectable for host tests.
template<class Client, class Deliver, class Clock, class Pause>
bool readRawBody(Client& client, size_t remaining, uint8_t* buffer,
                 size_t capacity, uint32_t timeout, Deliver deliver,
                 Clock now, Pause pause) {
    uint32_t lastProgress = now();
    while (remaining) {
        const int available = client.available();
        if (available > 0) {
            size_t count = remaining < capacity ? remaining : capacity;
            if (count > static_cast<size_t>(available)) count = available;
            const int received = client.read(buffer, count);
            if (received < 0) return false;
            if (received > 0) {
                remaining -= received;
                lastProgress = now();
                deliver(static_cast<size_t>(received));
                continue;
            }
        }
        if (!client.connected() || uint32_t(now() - lastProgress) >= timeout)
            return false;
        pause();
    }
    return true;
}
