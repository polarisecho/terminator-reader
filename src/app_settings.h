#pragma once

#include <stdint.h>

class FASTEPD;

enum ReaderFooterRightMode : uint8_t {
    READER_FOOTER_RIGHT_ALTERNATE = 0,
    READER_FOOTER_RIGHT_CLOCK,
    READER_FOOTER_RIGHT_READING_TIME,
};

enum ReaderFooterCenterMode : uint8_t {
    READER_FOOTER_CENTER_ALTERNATE = 0,
    READER_FOOTER_CENTER_CHAPTER_PAGES,
    READER_FOOTER_CENTER_BOOK_PAGES,
};

enum AppSettingsSection : uint8_t {
    APP_SETTINGS_SYSTEM = 0,
    APP_SETTINGS_READER,
    APP_SETTINGS_GALLERY,
    APP_SETTINGS_FOLDER,
};

void app_settings_init(FASTEPD& disp, int x, int y, int max_w, int line_h);
void app_settings_open();
// Open one top-level section directly from the launcher. Its Return item and
// BACK key both return straight to the launcher instead of the settings root.
void app_settings_open_section(AppSettingsSection section);
// Open the Network hub; radio starts only when a network action is selected.
void app_network_transfer_open();
void app_settings_close();
void app_settings_refresh();
void app_settings_select_prev(bool page_only = false);
void app_settings_select_next(bool page_only = false);
void app_settings_move_selection(int delta);
// Returns true when the explicit root "return" item requests the launcher.
bool app_settings_enter();
// Returns true when the settings root requests returning to the launcher.
bool app_settings_back();
void app_settings_poll();
// Network-transfer and debug pages deliberately do not arm the deep-sleep
// inactivity timer. Normal settings pages return false.
bool app_settings_blocks_deep_sleep_timeout();
bool app_settings_log_refresh_active();

ReaderFooterRightMode app_settings_footer_right_mode();
ReaderFooterCenterMode app_settings_footer_center_mode();
int app_settings_reader_body_font_size();
int app_settings_reader_heading_font_size();
bool app_settings_reader_table_enhancement();
int app_settings_gallery_display_type(); // 0=text, 1=small, 2=large
bool app_settings_gallery_show_filename();
// Default gray mapping for gallery thumbnails and images without a per-image
// override. false=nonlinear gray scale 1, true=linear.
bool app_settings_gallery_default_linear_gray();
bool app_settings_gallery_default_fullscreen();
bool app_settings_gallery_floyd_steinberg();
// Default for the per-image "thumbnail cache" switch. False preserves the
// existing gallery thumbnails when image-specific display settings change.
bool app_settings_gallery_update_thumbnail_on_edit();
// Loads the selected reader font pair just before a document is opened.
// Existing page indexes carry a font-size signature and rebuild lazily.
bool app_settings_apply_reader_fonts();

// Disabling daily collection preserves existing records and total reading time.
bool app_settings_daily_stats_enabled();

// Disabling daily collection preserves existing records and total reading time.
bool app_settings_daily_stats_enabled();

bool app_settings_sync_enabled();

enum class ReaderSetting : uint8_t {
    Font, FooterRight, FooterCenter,
    GalleryLayout, GalleryLinear, GalleryFullscreen, GalleryNames, GalleryDither, GalleryRefreshThumbnails,
    DailyStats, HideShortRecords, AutoSync, AutoSleep, SleepMinutes, KeepBootCover, AlarmEnabled,
    Offline, SkipBootCover, FooterBattery, FooterCenterFormat,
};

enum class ReaderSettingResult { Saved, Invalid, Busy, StorageError };
uint8_t app_settings_value(ReaderSetting setting);
ReaderSettingResult app_settings_set(ReaderSetting setting, uint8_t value);
