#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
constexpr uint8_t PCF8563_STATUS2_REG=1, PCF8563_AF=8, PCF8563_TF=4, PCF8563_AIE=2;
struct Display {uint32_t serial=1;uint32_t fullUpdateSerial(){return serial;}};
static Display display;
static Display* g_sys_epd=&display;
static bool g_epd_ready=true,g_sd_ready=true;
static int draws=0,restores=0;
constexpr int UTF8FONT_BODY=0;
constexpr int APP_MODE_IMAGE=5,APP_MODE_IMAGE_SET=9;
static int app_mode=0;
int app_get_mode(){return app_mode;}
bool app_is_reader_mode(){return true;}
bool app_is_shift(){return false;}
int sysmode_read_battery_mv(){return 4000;}
void sysmode_format_footer_battery(char*,size_t,int){}
void sysmode_format_rtc_time(char*,size_t){}
void utf8font_select_font(int){}
bool reader_alarm_footer_overlay(Display&,const char*,const char*,const char*,bool){++draws;return true;}
bool reader_alarm_footer_restore(Display&){++restores;return true;}
void reader_alarm_footer_discard(){}

static uint8_t regs[16];
static uint64_t wall;
static uint32_t clock_ms;
static int fail_reg=-1,writes=0;
uint32_t millis(){return clock_ms;}
uint64_t sysmode_rtc_timestamp(){return wall;}
bool rtc_read_register(uint8_t reg,uint8_t* v){*v=regs[reg];return true;}
bool rtc_write_register(uint8_t reg,uint8_t v){
    if(reg==fail_reg)return false;
    ++writes;
    if(reg==1)regs[reg]=(v&~12)|(regs[reg]&v&12);else regs[reg]=v;
    return true;
}
#include "reader_alarm.h"
static ReaderAlarmConfig cloud={};
static bool five_minute_test = false;
ReaderAlarmConfig reader_alarm_config(){return cloud;}
bool reader_alarm_test_enabled(){return five_minute_test;}
unsigned workbench_cover_checked = 0;
int workbench_refreshes = 0;
bool boot_cover_alarm_has_workbench(unsigned id){workbench_cover_checked = id;return id == 3;}
void reader_cloud_queue_workbench(){++workbench_refreshes;}
#include "alarm.inc"
int main(){
    wall=7*3600+2*60+30;regs[1]=5;
    assert(schedule_refresh_alarm());assert(regs[1]==5);
    cloud={1,425,true,true};
    assert(schedule_refresh_alarm());assert(regs[9]==5&&regs[10]==7&&regs[11]==1&&regs[12]==128);
    assert(regs[1]==7); // TF and TIE survive alarm setup.
    wall=23*3600+59*60+59;assert(schedule_refresh_alarm());assert(regs[9]==5&&regs[10]==7);
    wall=7*3600+5*60;assert(schedule_refresh_alarm());assert(regs[9]==5);
    regs[9]=5;regs[10]=7;regs[1]=15;wall=7*3600+5*60+30;
    sysmode_alarm_poll();assert(g_alarm_minutes==425&&regs[1]==7&&regs[9]==5);
    char label[32];assert(sysmode_alarm_format(label,sizeof(label))&&strstr(label,"07:05"));
    const int before=writes;clock_ms=100;sysmode_alarm_poll();assert(writes==before);
    clock_ms=300;wall=7*3600+6*60;sysmode_alarm_poll();
    assert(!sysmode_alarm_pending()&&!sysmode_alarm_format(label,sizeof(label)));
    fail_reg=10;assert(!schedule_refresh_alarm());assert(!(regs[1]&2));
    fail_reg=-1;clock_ms=600;g_alarm_armed=false;sysmode_alarm_poll();assert(g_alarm_armed);
    g_alarm_minutes=430;g_alarm_notice_until=99999;++g_alarm_notice_revision;
    g_alarm_notice_serial=display.serial;
    sysmode_alarm_update_footer();sysmode_alarm_update_footer();assert(draws==1);
    ++display.serial;sysmode_alarm_update_footer();assert(!sysmode_alarm_pending()&&restores==0);
    g_alarm_notice_until=99999;++g_alarm_notice_revision;g_alarm_notice_serial=display.serial;
    sysmode_alarm_update_footer();assert(draws==2);
    ++g_alarm_notice_revision;g_alarm_minutes=435;sysmode_alarm_update_footer();assert(draws==3);
    g_alarm_notice_until=0;sysmode_alarm_update_footer();assert(restores==1);
    sysmode_alarm_update_footer();assert(restores==1&&draws==3);
    for(int mode:{APP_MODE_IMAGE,APP_MODE_IMAGE_SET}) {
        app_mode=mode;g_alarm_notice_until=99999;++g_alarm_notice_revision;
        sysmode_alarm_update_footer();assert(!sysmode_alarm_pending()&&draws==3);
        app_mode=0;sysmode_alarm_update_footer();assert(draws==3);
    }
    cloud={1,7*60+17,true,true};wall=7*3600;assert(schedule_refresh_alarm());assert(regs[9]==0x17&&regs[10]==7);
    wall=23*3600;assert(schedule_refresh_alarm());assert(regs[9]==0x17&&regs[10]==7);
    cloud.enabled=false;regs[1]=15;assert(schedule_refresh_alarm());assert(regs[1]==5);
    cloud={};regs[1]=15;clock_ms=900;g_alarm_boot=true;sysmode_alarm_poll();assert(!g_alarm_boot&&!sysmode_alarm_pending()&&!(regs[1]&2));
    cloud={2,425,true,true,3,{{425,true},{720,true},{1080,false}}};
    wall=8*3600;assert(reader_alarm_next(cloud,wall)==12*3600);assert(reader_alarm_matches(cloud,720)&&!reader_alarm_matches(cloud,1080));
    wall=13*3600;assert(reader_alarm_next(cloud,wall)==86400+425*60);
    assert(schedule_refresh_alarm());assert(regs[9]==5&&regs[10]==7);
    // 2026-11-02 is Monday. Repeating alarms must skip unselected days.
    constexpr uint64_t monday=20759;
    cloud={3,420,true,true,1,{{420,true,1,0}}};
    wall=monday*86400+8*3600;assert(reader_alarm_next(cloud,wall)==(monday+7)*86400+420*60);
    assert(reader_alarm_matches_at(cloud,monday*86400+420*60));assert(!reader_alarm_matches_at(cloud,(monday+1)*86400+420*60));
    cloud.alarms[0]={420,true,0,(uint32_t)(monday+2),3};
    assert(reader_alarm_next(cloud,wall)==(monday+2)*86400+420*60);
    assert(reader_alarm_next(cloud,(monday+2)*86400+420*60)==0);
    assert(reader_alarm_matches_at(cloud,(monday+2)*86400+420*60));
    assert(reader_alarm_matching_cover(cloud,(monday+2)*86400+420*60)==3);
    assert(!reader_alarm_matches_at(cloud,(monday+3)*86400+420*60));
    assert(reader_alarm_day_of_month(monday)==2);
    // PCF8563 has no month comparator. An early monthly match must re-arm silently.
    clock_ms=1500;wall=monday*86400+420*60;regs[1]=15;regs[9]=0;regs[10]=7;g_alarm_boot=true;g_alarm_checkpoint_boot=false;
    sysmode_alarm_poll();assert(g_alarm_checkpoint_boot&&!g_alarm_boot&&!sysmode_alarm_pending());assert(sysmode_alarm_boot());
    // The debug switch schedules the next wall-clock multiple of five even
    // without any configured alarms. A normal alarm can still fire earlier.
    cloud = {};
    five_minute_test = true;
    wall = monday * 86400 + 23 * 3600 + 58 * 60;
    assert(schedule_refresh_alarm());
    assert(regs[9] == 0 && regs[10] == 0 && regs[11] == 3);
    wall = (monday + 1) * 86400 + 10;
    regs[1] |= PCF8563_AF;
    g_alarm_boot = true;
    g_alarm_checkpoint_boot = false;
    clock_ms += 300;
    sysmode_alarm_poll();
    assert(g_alarm_boot && sysmode_alarm_pending() && g_alarm_minutes == 0);
    assert(regs[9] == 5 && regs[10] == 0 && regs[11] == 3);
    cloud = {4, 3, true, true};
    assert(schedule_refresh_alarm() && regs[9] == 3);
    wall = (monday + 1) * 86400 + 3 * 60;
    regs[1] |= PCF8563_AF;
    clock_ms += 300;
    sysmode_alarm_poll();
    assert(sysmode_alarm_pending() && g_alarm_minutes == 3 && regs[9] == 5);
    five_minute_test = false;
    cloud = {};
    assert(schedule_refresh_alarm() && !(regs[1] & PCF8563_AIE));
    cloud={1,420,true,true,1,{{420,true,127,0,3}}};
    wall=monday*86400+420*60;clock_ms+=400;regs[1]|=PCF8563_AF;regs[9]=0;regs[10]=7;
    g_alarm_boot=false;g_sd_ready=true;sysmode_alarm_poll();
    assert(g_alarm_cover_id==3&&workbench_cover_checked==3&&workbench_refreshes==1);
    puts("five-minute alarm test: aligned wake, midnight, normal alarm priority and disabling passed");
    puts("weekly/once alarms: weekday skip, exact date, expiration, silent monthly checkpoint passed");
    puts("multiple alarms: next enabled time, disabled entries, midnight wrap passed");
    puts("cloud alarm: daily time, next-day schedule, disable clears AF/AIE and preserves TF/TIE passed");
    puts("alarm notice: one-shot, replaced page, later alarm and expiry restore passed");
    puts("alarm: no default periodic wake, daily schedule, midnight, AF consumption, TF preservation and retry passed");
}
