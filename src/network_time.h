#pragma once
// Main-task polling; SNTP itself runs asynchronously in the network stack.
void network_time_poll();
bool network_time_pending();

// True only after SNTP time was written to RTC during the current connection.
bool network_time_succeeded();
