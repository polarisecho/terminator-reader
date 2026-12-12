#pragma once
#include <stddef.h>
class FASTEPD;
struct cJSON;
enum class CoverPurpose { Boot, Standby, Alarm };
inline CoverPurpose boot_cover_alarm_purpose(unsigned id) {
    return static_cast<CoverPurpose>(static_cast<unsigned>(CoverPurpose::Alarm) + id);
}
inline bool boot_cover_is_alarm(CoverPurpose purpose) { return purpose >= CoverPurpose::Alarm; }
inline unsigned boot_cover_alarm_id(CoverPurpose purpose) {
    return boot_cover_is_alarm(purpose) ? static_cast<unsigned>(purpose) - static_cast<unsigned>(CoverPurpose::Alarm) : 0;
}

// Save a fully validated cloud envelope into an inactive, checksummed SD slot.
// A failed download never replaces the last usable local configuration.
bool boot_cover_accept(const cJSON* envelope, const char* token, int width, int height,
                       char* error, size_t error_size, bool alarm = false, unsigned cover_id = 0);
// Paint only; caller owns the full EPD update. False falls back to built-in cover.
bool boot_cover_draw(FASTEPD& display, bool alarm = false, unsigned cover_id = 0);
bool boot_cover_draw_standby(FASTEPD& display);
bool boot_cover_has_workbench_layers();
bool boot_cover_alarm_has_workbench(unsigned cover_id);

int boot_cover_cached_revision(const char* token,int width,int height,bool alarm = false,unsigned cover_id = 0);
cJSON* boot_cover_alarm_names(bool local);

// Returns the requested saved version without exposing binding credentials.
cJSON* boot_cover_version(bool local,CoverPurpose purpose,int width,int height,int& revision);
bool boot_cover_save_local(const cJSON* document,int expected_revision,int width,int height,
                           char* error,size_t error_size,CoverPurpose purpose);
bool boot_cover_uses_local(bool alarm = false);
bool boot_cover_select_source(bool local);

bool boot_cover_download_assets(const cJSON* envelope, const char* origin, const char* authorization, char* error, size_t error_size);

int boot_cover_image_count(bool alarm);
enum class CoverImageOption { Dither, LinearGray, ThinLines, Count };
bool boot_cover_image_options(bool alarm,int image,bool& fs,bool& linear,bool& thin_lines);
bool boot_cover_toggle_image_option(bool alarm,int image,CoverImageOption option);
void boot_cover_reset_image_options(bool alarm);
