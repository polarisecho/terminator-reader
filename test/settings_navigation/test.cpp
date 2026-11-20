#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include "views.inc"
View g_view=VIEW_ROOT,g_sync_parent=VIEW_NETWORK,g_local_connection_parent=VIEW_NETWORK;
View g_account_parent=VIEW_CONNECTION;
int g_account_parent_selection=2,g_select=0;
bool g_cover_alarm=false;
bool g_direct_section=false, radio=false, offline=false;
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
        assert(g_view==(v==VIEW_NETWORK_TRANSFER?VIEW_NETWORK:VIEW_CONNECTION)&&!radio);
        assert(selected==(v==VIEW_ACCOUNT?2:1));
    }
    g_view=VIEW_NETWORK_TRANSFER;g_local_connection_parent=VIEW_CONNECTION;radio=true;
    assert(!app_settings_back()&&g_view==VIEW_CONNECTION&&selected==1&&!radio);
    assert(cancelled==1);
    g_view=VIEW_NETWORK;g_select=5;
    open_account_view();
    assert(g_view==VIEW_ACCOUNT&&radio);
    assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==5&&!radio);
    g_view=VIEW_CONNECTION;g_select=2;offline=true;
    open_account_view();
    assert(g_view==VIEW_ACCOUNT&&!radio);
    assert(!app_settings_back()&&g_view==VIEW_CONNECTION&&selected==2&&!radio);
    offline=false;
    g_view=VIEW_SLEEP_TIMEOUT;assert(!app_settings_back());
    assert(g_view==VIEW_SYSTEM&&selected==2);
    assert(app_settings_back());
    g_view=VIEW_COVER_SYNC;assert(!app_settings_back()&&g_view==VIEW_DEVICE_CLOUD&&selected==1);
    g_view=VIEW_SCHEDULE;assert(!app_settings_back()&&g_view==VIEW_TIMING);
    g_direct_section=false;
    g_view=VIEW_CARD_RESET;assert(!app_settings_back()&&g_view==VIEW_STORAGE);
    g_view=VIEW_STORAGE;assert(!app_settings_back()&&g_view==VIEW_DEBUG&&selected==2);
    assert(!app_settings_back()&&g_view==VIEW_ROOT);
    g_view=VIEW_READING_STATS;assert(!app_settings_back()&&g_view==VIEW_PRIVACY);
    g_view=VIEW_SYNC;assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==3);
    g_sync_parent=VIEW_PRIVACY;g_view=VIEW_SYNC;assert(!app_settings_back()&&g_view==VIEW_PRIVACY&&selected==4);
    g_sync_parent=VIEW_NETWORK;
    g_view=VIEW_RECENT_SYNC;assert(!app_settings_back()&&g_view==VIEW_NETWORK&&selected==4);
    g_view=VIEW_SYNC_FULL_CONFIRM;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==3);
    assert(!app_settings_back()&&g_view==VIEW_SYNC&&selected==3);
    g_view=VIEW_SYNC_CONFLICT;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==2&&conflict_choice==0);
    g_view=VIEW_SYNC_DOWNLOAD_CONFIRM;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==4);
    g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_NETWORK);
    g_view=VIEW_CONNECTION;assert(!app_settings_back()&&g_view==VIEW_ROOT&&selected==6);
    g_view=VIEW_DEVICE_CLOUD;assert(!app_settings_back()&&g_view==VIEW_ROOT&&selected==7);
    g_network_job=2;g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_SYNC&&selected==1);
    g_network_job=4;g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_TIMING&&selected==2);
    g_network_job=5;g_view=VIEW_NETWORK_LOG;assert(!app_settings_back()&&g_view==VIEW_SYNC_ADVANCED&&selected==4);
    g_direct_section=true;g_view=VIEW_READER;assert(app_settings_back());
    puts("settings navigation: network entry, radio shutdown, timers, records and direct sections passed");
}
