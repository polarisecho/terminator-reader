#pragma once

#include <stddef.h>
#include <stdint.h>

struct UiAsset {
    const uint8_t* data;
    size_t size;
};

// Read-only Flash mapping, retained for the lifetime of the firmware.
bool ui_assets_init();
UiAsset ui_asset_find(const char* name);
