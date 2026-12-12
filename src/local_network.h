#pragma once

#include <stdint.h>

namespace local_network {

enum class TransferStage { Waiting, Receiving, Interrupted, Saved, Failed, Cancelled };
enum class ConnectionAttempt { Idle, Connecting, Connected, TimedOut, SaveFailed };

struct Status {
    bool radio_enabled;
    bool portal_ready;
    bool portal_pending;
    bool start_error;
    bool connected;
    TransferStage transfer;
    ConnectionAttempt attempt;
    char station_ip[16];
    char ssid[33];
    uint8_t hotspot_channel;
    bool has_saved_wifi;
    bool transfer_starting;
};

void init();
void open_portal(bool hotspot_only = false);
void open_station();
void close_ui();
void acquire_cloud_wifi();
bool can_use_saved_station();
void release_cloud_wifi();
Status status();
// Runs on the Arduino loop task. True when the device UI needs a refresh.
bool poll();

}  // namespace local_network
