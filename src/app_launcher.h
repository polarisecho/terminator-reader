#pragma once

class FASTEPD;

enum AppLauncherItem {
    APP_LAUNCHER_READER = 0,
    APP_LAUNCHER_GALLERY,
    APP_LAUNCHER_FOLDER,
    APP_LAUNCHER_NETWORK,
    APP_LAUNCHER_SETTINGS,
    APP_LAUNCHER_COUNT,
};

void app_launcher_init(FASTEPD& disp);
void app_launcher_show();
void app_launcher_select_prev();
void app_launcher_select_next();
void app_launcher_move_selection(int delta);
AppLauncherItem app_launcher_selected();
