#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include "local_network.h"
#include "boot_cover.h"
#include "views.inc"
View g_view=VIEW_ROOT;
std::size_t g_daily_detail_index=0;
bool g_cover_alarm=false;
CoverPurpose g_cover_preview=CoverPurpose::Alarm;
int g_cover_preview_parent_row=4;
bool g_direct_section=false, radio=false, offline=false;
bool settings_open=true, cloud_busy=false;
constexpr int APP_MODE_SET=1;
int app_get_mode(){return settings_open ? APP_MODE_SET : 0;}
bool reader_cloud_busy(){return cloud_busy;}
local_network::Status g_portal_previous={};
int selected=0, cancelled=0,g_network_job=1,g_compare_index=0;
void end_sync_loading(){}
int conflict_choice=-1;void reader_cloud_resolve_conflict(int choice){conflict_choice=choice;}
void reader_cloud_cancel_binding(){++cancelled;}
bool reader_cloud_offline(){return offline;}
void reader_cloud_check_account(){}
namespace local_network { void close_ui(){radio=false;} void open_station(){radio=true;} }
void set_view(View v,int sel=0){g_view=v;selected=sel;}
void close_choice_panel(){g_view=VIEW_READER;}
#include "navigation.inc"
int main(){
    app_network_transfer_open();assert(g_view==VIEW_NETWORK&&!radio);
    assert(app_settings_back());
    for(auto v:{VIEW_ACCOUNT,VIEW_NETWORK_TRANSFER}){
        g_view=v;radio=true;assert(!app_settings_back());
        assert(g_view==VIEW_NETWORK&&!radio);
        assert(selected==(v==VIEW_ACCOUNT?5:1));
    }
    assert(cancelled==1);
    open_account_view();
    assert(g_view==VIEW_ACCOUNT&&radio);
    assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==5&&!radio);
    g_direct_section=false;offline=true;
    open_account_view();
    assert(g_view==VIEW_ACCOUNT&&!radio);
    assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==5&&!radio);
    assert(!app_settings_back()&&g_view==VIEW_ROOT&&selected==3);
    offline=false;
    g_direct_section=true;
    g_view=VIEW_SLEEP_TIMEOUT;assert(!app_settings_back());
    assert(g_view==VIEW_SYSTEM&&selected==2);
    assert(app_settings_back());
    g_direct_section=false;
    g_view=VIEW_COVER_SYNC;assert(!app_settings_back()&&g_view==VIEW_DEVICE_CLOUD&&selected==1);
    assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==7);
    g_view=VIEW_SCHEDULE;assert(!app_settings_back()&&g_view==VIEW_TIMING);
    assert(!app_settings_back()&&g_view==VIEW_SYSTEM&&selected==3);
    assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==6);
    g_view=VIEW_DEBUG_GRAYSCALE;
    assert(!app_settings_back()&&g_view==VIEW_DEBUG&&selected==1);
    g_view=VIEW_DEBUG_THIN_LINES;
    assert(!app_settings_back()&&g_view==VIEW_DEBUG&&selected==3);
    assert(!app_settings_back()&&g_view==VIEW_ROOT&&selected==4);
    g_view=VIEW_CARD_RESET;assert(!app_settings_back()&&g_view==VIEW_STORAGE);
    assert(!app_settings_back()&&g_view==VIEW_READER&&selected==7);
    assert(!app_settings_back()&&g_view==VIEW_ROOT&&selected==1);
    g_direct_section=true;
    g_view=VIEW_READING_DETAIL;g_daily_detail_index=6;
    assert(!app_settings_back()&&g_view==VIEW_READING_STATS&&selected==8);
    assert(!app_settings_back()&&g_view==VIEW_PRIVACY&&selected==1);
    assert(!app_settings_back()&&g_view==VIEW_READER&&selected==6);
    assert(app_settings_back());
    g_direct_section=false;
    g_view=VIEW_SYNC;assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==3);
    g_view=VIEW_RECENT_SYNC;assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==4);
    g_view=VIEW_SYNC_FULL_CONFIRM;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==3);
    assert(!app_settings_back()&&g_view==VIEW_SYNC&&selected==3);
    g_view=VIEW_SYNC_CONFLICT;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==2&&conflict_choice==0);
    g_view=VIEW_SYNC_DOWNLOAD_CONFIRM;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==4);
    g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_NETWORK);
    g_network_job=2;g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_SYNC&&selected==1);
    g_network_job=4;g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_TIMING&&selected==2);
    g_network_job=5;g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==4);
    g_direct_section=true;g_view=VIEW_READER;assert(app_settings_back());
    for(auto view:{VIEW_NETWORK_LOG,VIEW_COVER_SYNC,VIEW_ACCOUNT}){
        g_view=view;cloud_busy=true;assert(app_settings_log_refresh_active());
        cloud_busy=false;assert(!app_settings_log_refresh_active());
    }
    g_view=VIEW_NETWORK_TRANSFER;g_portal_previous.radio_enabled=true;
    assert(!app_settings_log_refresh_active());
    g_portal_previous.attempt=local_network::ConnectionAttempt::Connecting;
    assert(app_settings_log_refresh_active());
    g_portal_previous.attempt=local_network::ConnectionAttempt::Connected;
    g_portal_previous.transfer=local_network::TransferStage::Receiving;
    assert(app_settings_log_refresh_active());
    settings_open=false;assert(!app_settings_log_refresh_active());
    settings_open=true;g_portal_previous.transfer=local_network::TransferStage::Saved;
    assert(!app_settings_log_refresh_active());
    g_view=VIEW_SYNC_REPORT;cloud_busy=true;assert(!app_settings_log_refresh_active());
    puts("settings navigation: network entry, radio shutdown, timers, records and direct sections passed");
}
