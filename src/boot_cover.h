#pragma once
#include <stddef.h>
class FASTEPD;
struct cJSON;

// Save a fully validated cloud envelope into an inactive, checksummed SD slot.
// A failed download never replaces the last usable local configuration.
bool boot_cover_accept(const cJSON* envelope, const char* token, int width, int height,
                       char* error, size_t error_size, bool alarm = false);
// Paint only; caller owns the full EPD update. False falls back to built-in cover.
bool boot_cover_draw(FASTEPD& display, bool alarm = false);
bool boot_cover_preview_local_alarm(FASTEPD& display);

int boot_cover_cached_revision(const char* token,int width,int height,bool alarm = false);

// Returns the requested saved version without exposing binding credentials.
cJSON* boot_cover_version(bool local,bool alarm,int width,int height,int& revision);
bool boot_cover_save_local(const cJSON* document,int expected_revision,int width,int height,
                           char* error,size_t error_size,bool alarm = false);
bool boot_cover_uses_local(bool alarm = false);
bool boot_cover_select_source(bool local);

bool boot_cover_download_assets(const cJSON* envelope, const char* origin, const char* authorization, char* error, size_t error_size);

int boot_cover_image_count(bool alarm);
bool boot_cover_image_options(bool alarm,int image,bool& fs,bool& linear);
bool boot_cover_toggle_image_option(bool alarm,int image,bool fs);
void boot_cover_reset_image_options(bool alarm);
