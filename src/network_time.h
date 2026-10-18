#pragma once
// Main-task polling; SNTP itself runs asynchronously in the network stack.
void network_time_poll();
bool network_time_pending();
