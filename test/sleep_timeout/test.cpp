#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "power.h"
#include "sleep_timeout.h"

constexpr int ESP_OK=0, LOW=0, INPUT_PULLUP=2;
using esp_err_t=int;
using gpio_num_t=int;
constexpr int GPIO_NUM_1=1, ESP_EXT1_WAKEUP_ANY_LOW=0;
constexpr int ESP_PD_DOMAIN_VDDSDIO=0, ESP_PD_OPTION_ON=1, ESP_PD_OPTION_AUTO=2;
constexpr uint8_t PCF8563_STATUS2_REG=1, PCF8563_TIMER_CTRL_REG=14;
constexpr uint8_t PCF8563_TIMER_VALUE_REG=15;
constexpr uint8_t PCF8563_AF=8, PCF8563_TF=4, PCF8563_AIE=2, PCF8563_TIE=1;
struct { template<class... T> void printf(T...){} void println(const char*){} void flush(){} } Serial;
#define LED_OFF ((void)0)
static uint32_t clock_ms;
uint32_t millis(){return clock_ms;}
void delay(int ms){clock_ms+=ms;}
void pinMode(int,int){}
static uint8_t regs[16], buttons=15;
static bool cascade_low, stuck_low, rtc_stuck, captured, allowed, reader, open_book;
static bool reading_active, screen_ok, button_during_screen, screen_called;
static bool saved_auto, prefs_exist, fail_readback, tick_at_readback, alarm_during_write;
static bool button_on_arm, timer_on_ack;
static uint8_t saved_minutes;
static int fail_write_reg, fail_read_reg, wake_error, ram_error, sleep_error;
static int sleep_calls, arms, saves, pauses, resumes, redraws;
static bool save_failed;
static uint32_t deep_at;
static uint32_t p0_change_at, cd_change_at;
static bool sd_off, late_button, sd_readback_failed;
static int cloud_ticks, cloud_polls;
static bool cloud_stuck, button_during_upload;
struct Restart {};
void esp_restart(){ assert(sd_off); throw Restart{}; }
struct Wake { uint32_t advance; uint8_t flags=0, keys=15; bool capture=false; };
static std::vector<Wake> wakes;
static size_t next_wake;
static std::vector<uint8_t> armed_ticks, armed_controls;
struct DeepSleep {};

struct Preferences {
    bool begin(const char*,bool){return prefs_exist;}
    bool getBool(const char*,bool){return saved_auto;}
    uint8_t getUChar(const char*,uint8_t){return saved_minutes;}
    void end(){}
};
bool rtc_read_register(uint8_t reg,uint8_t* value){
    if(reg==fail_read_reg)return false;
    if(fail_readback && reg==PCF8563_TIMER_CTRL_REG && (regs[reg]&0x80))return false;
    if(tick_at_readback && reg==PCF8563_TIMER_VALUE_REG){
        --regs[reg];tick_at_readback=false;
    }
    *value=regs[reg];return true;
}
bool rtc_write_register(uint8_t reg,uint8_t value){
    if(reg==fail_write_reg)return false;
    if(reg==PCF8563_STATUS2_REG){
        if(alarm_during_write){regs[reg]|=8;alarm_during_write=false;}
        const uint8_t flags=regs[reg]&value&12; // Write zero clears; one preserves.
        regs[reg]=(value&~12)|flags;
    }else regs[reg]=value;
    if(reg==PCF8563_TIMER_CTRL_REG && (value&128)){
        ++arms;armed_ticks.push_back(regs[15]);armed_controls.push_back(value);
        if(button_on_arm)buttons=14;
    }
    cascade_low=true;
    return true;
}
int digitalRead(uint8_t){return cascade_low||stuck_low?LOW:1;}
uint8_t t2_pca9535_read_port0(){return p0_change_at && clock_ms>=p0_change_at?0xef:0xff;}
uint8_t t2_pca9535_read_port1(){
    if(timer_on_ack && (regs[14]&128)){
        regs[1]|=4;timer_on_ack=false;clock_ms+=50000;
    }
    cascade_low=false;
    uint8_t value=uint8_t((255&~60)|(buttons<<2));
    if(rtc_stuck || ((regs[1]&4)&&(regs[1]&1)) || ((regs[1]&8)&&(regs[1]&2)))value&=~64;
    if(cd_change_at && clock_ms>=cd_change_at)value&=~128;
    return value;
}
bool t2_btn_capture_pending(){return captured;}
bool app_deep_sleep_timeout_allowed(){return allowed;}
bool app_is_reader_mode(){return reader;}
static bool shift;
bool app_is_shift(){return shift;}
bool reader_document_is_open(){return open_book;}
void reader_document_set_reading_active(bool active){
    reading_active=active;
    if(active)++resumes;else ++pauses;
}
void reader_document_save_progress(){++saves;}
bool app_close_book_for_sleep(){
    assert(!reading_active);
    ++saves;
    if(save_failed)return false;
    open_book=false;
    return true;
}
static bool notice=false;
static uint32_t notice_deadline=0;
static uint64_t timer_us=0;
bool sysmode_alarm_pending(){return notice;}
uint64_t sysmode_alarm_notice_remaining_us(){return notice ? uint64_t(notice_deadline-clock_ms)*1000 : 0;}
constexpr int ESP_SLEEP_WAKEUP_TIMER=4;
void esp_sleep_enable_timer_wakeup(uint64_t us){timer_us=us;}
void esp_sleep_disable_wakeup_source(int){}
void sysmode_alarm_poll(){if(notice&&clock_ms>=notice_deadline)notice=false;}
void network_time_poll(){}
void t2_btn_capture_poll(){}
bool reader_cloud_pending(){return cloud_stuck || cloud_ticks>0;}
void reader_cloud_poll(){
    assert(!sd_off && !open_book && !screen_called);
    ++cloud_polls;
    if(cloud_ticks>0)--cloud_ticks;
    if(button_during_upload)captured=true;
}

void app_restore_after_cancelled_sleep(){assert(!sd_off);++redraws;}
bool sysmode_shutdown_sd_for_deep_sleep(){
    assert(screen_called && saves==1 && !reading_active && !reader_cloud_pending());
    sd_off=true;
    if(late_button)captured=true;
    return !sd_readback_failed;
}
static bool panel_off_verified = true;
bool sysmode_panel_power_off_verified(){return panel_off_verified;}
bool sysmode_show_deep_sleep_screen(){
    assert(!reader_cloud_pending());
    screen_called=true;
    if(button_during_screen)captured=true;
    return screen_ok;
}
esp_err_t esp_sleep_enable_ext1_wakeup(uint64_t,int){return wake_error;}
esp_err_t esp_sleep_pd_config(int,int option){return option==ESP_PD_OPTION_AUTO?ram_error:0;}
esp_err_t esp_light_sleep_start(){
    assert(!sd_off);
    ++sleep_calls;
    // Keeping a visible page in light sleep must not lose reading time.
    if(reader&&open_book)assert(reading_active);
    if(sleep_error)return sleep_error;
    assert(next_wake<wakes.size());
    const auto e=wakes[next_wake++];clock_ms+=e.advance;
    regs[1]|=e.flags;buttons=e.keys;captured=e.capture;cascade_low=true;
    return 0;
}
void esp_deep_sleep_start(){
    assert(sd_off);
    deep_at=clock_ms;
    assert(screen_called && !cascade_low && !captured && buttons==15);
    assert(!(regs[14]&128) && !(regs[1]&5));
    throw DeepSleep{};
}

#include "production.inc"

void reset(uint8_t minutes=1){
    cloud_ticks=cloud_polls=0;cloud_stuck=button_during_upload=false;
    notice=false;notice_deadline=0;timer_us=0;
    g_shutdown_requested=false;
    clock_ms=0;memset(regs,0,sizeof(regs));buttons=15;
    cascade_low=stuck_low=rtc_stuck=captured=false;
    allowed=reader=open_book=reading_active=screen_ok=panel_off_verified=true;
    shift=false;
    button_during_screen=screen_called=false;
    saved_auto=prefs_exist=true;saved_minutes=minutes;
    fail_readback=tick_at_readback=alarm_during_write=false;
    button_on_arm=timer_on_ack=false;
    fail_write_reg=fail_read_reg=-1;wake_error=ram_error=sleep_error=0;
    sleep_calls=arms=saves=pauses=resumes=redraws=0;deep_at=0;
    save_failed=false;
    p0_change_at=cd_change_at=0;sd_off=late_button=sd_readback_failed=false;
    wakes.clear();armed_ticks.clear();armed_controls.clear();next_wake=0;
    power_manager_init();
}
void expect_deep(){
    bool slept=false;
    try{power_manager_poll();}catch(DeepSleep&){slept=true;}
    assert(slept && deep_at>=uint32_t(saved_minutes)*60000);
    assert(saves==1 && pauses==1 && !reading_active);
}
int main(){
    reset();save_failed=true;power_request_deep_sleep();
    assert(!power_manager_poll()&&open_book&&reading_active&&saves==1);
    assert(!screen_called&&!sd_off&&redraws==1);
    // Register programming, failure cleanup and preservation of independent AF/AIE.
    reset();regs[1]=14;
    assert(sysmode_rtc_timer_arm_seconds(50));assert(regs[1]==11&&regs[14]==0x82&&regs[15]==50);
    sysmode_rtc_timer_cancel();assert(regs[1]==10&&regs[14]==3);
    assert(sysmode_rtc_timer_arm_seconds(590));assert(regs[14]==0x83&&regs[15]==9);
    sysmode_rtc_timer_cancel();
    assert(!sysmode_rtc_timer_arm_seconds(0)&&!sysmode_rtc_timer_arm_seconds(15301));
    reset();alarm_during_write=true;
    assert(sysmode_rtc_timer_arm_seconds(50));assert(regs[1]&8);
    reset();alarm_during_write=true;sysmode_rtc_timer_cancel();assert(regs[1]&8);
    reset();tick_at_readback=true;assert(sysmode_rtc_timer_arm_seconds(50));
    reset();fail_readback=true;assert(!sysmode_rtc_timer_arm_seconds(50));
    assert(regs[14]==3&&!(regs[1]&5));
    reset();fail_write_reg=15;assert(!sysmode_rtc_timer_arm_seconds(50));
    assert(regs[14]==3&&!(regs[1]&5));
    reset();regs[1]=5;regs[14]=0x83;power_manager_init();assert(!(regs[1]&5)&&regs[14]==3);
    assert(sleep_timeout_remaining_ms(0x1000,0xfffff000,1)==60000-8192);
    assert(normalize_sleep_timeout(254)==10);
    for(auto m:SLEEP_TIMEOUT_MINUTES)assert(normalize_sleep_timeout(m)==m);
    reset();saved_auto=false;power_manager_init();clock_ms=100;
    power_request_deep_sleep();
    bool manual_off=false;try{power_manager_poll();}catch(DeepSleep&){manual_off=true;}
    assert(manual_off&&sd_off&&deep_at<60000);
    reset();
#if !READER_ENABLE_LIGHT_SLEEP
    clock_ms=60000;assert(!power_manager_poll()&&sleep_calls==0);
    puts("sleep: RTC register checks and compile-time sleep disable passed");return 0;
#endif
    reset();clock_ms=9999;assert(!power_manager_poll()&&sleep_calls==0);
    clock_ms=10000;wakes={{50000,4}};expect_deep();assert(armed_ticks[0]==50);
    // Early minute interrupt then seconds remainder; no premature shutdown.
    reset(10);clock_ms=10000;wakes={{480000,4},{110000,4}};expect_deep();
    assert(arms==2&&armed_controls[0]==0x83&&armed_ticks[0]==9&&armed_ticks[1]==110);
    // Spurious PCA power transition does not restart the deadline or RTC timer.
    reset();clock_ms=10000;wakes={{20000,0},{30000,4}};expect_deep();assert(arms==1);
    // Count panel idleness from the end of the last refresh, even during a
    // burst with no key input. Deep sleep retains its original deadline.
    reset();clock_ms=8000;power_note_display_activity();
    clock_ms=17999;assert(!power_display_off_due()&&!power_manager_poll());
    clock_ms=18000;wakes={{42000,4}};expect_deep();assert(armed_ticks[0]==42);
    reset();clock_ms=8000;power_note_user_activity();
    clock_ms=17999;assert(!power_display_off_due()&&!power_manager_poll());
    clock_ms=18000;wakes={{50000,4}};expect_deep();
    reset();clock_ms=10000;power_note_activity();
    assert(power_display_off_due()&&!power_manager_poll()); // Wi-Fi keeps CPU awake.
    reset();clock_ms=10000;panel_off_verified=false;
    assert(!power_manager_poll()&&sleep_calls==0&&!sd_off);
    reset();power_request_light_sleep();power_note_display_activity();
    assert(power_display_off_due());
    wakes={{60000,4}};expect_deep();assert(armed_ticks[0]==60);
    reset();reader=false;power_request_light_sleep();
    assert(!power_display_off_due()&&!power_manager_poll()&&sleep_calls==0);
    reset();shift=true;power_request_light_sleep();
    assert(!power_display_off_due()&&!power_manager_poll()&&sleep_calls==0);
    reset();power_request_light_sleep();power_note_activity();
    assert(!power_display_off_due()&&!power_manager_poll()&&sleep_calls==0);
    reset();clock_ms=10000;wakes={{50000,4,14}};assert(power_manager_poll());
    assert(!screen_called&&saves==0&&!(regs[1]&5)); // button wins over simultaneous TF.
    buttons=15;clock_ms+=10000;wakes.push_back({50000,4});expect_deep();
    reset();clock_ms=10000;wakes={{1,0,15,true}};assert(power_manager_poll()&&!screen_called);
    reset();clock_ms=10000;button_on_arm=true;
    assert(power_manager_poll()&&sleep_calls==0&&!screen_called);
    reset();clock_ms=10000;timer_on_ack=true;expect_deep();assert(sleep_calls==0);
    reset(0);clock_ms=10000;wakes={{700000,0,14}};assert(power_manager_poll()&&arms==0);
    reset();saved_auto=false;power_manager_init();clock_ms=60000;
    assert(!power_manager_poll()&&sleep_calls==0);
    reset();allowed=false;clock_ms=10000;wakes={{60000,0,14}};
    assert(power_manager_poll()&&arms==0);
    reset();clock_ms=10000;fail_readback=true;
    assert(!power_manager_poll()&&sleep_calls==0&&pauses==0&&!(regs[1]&5));
    reset();clock_ms=10000;sleep_error=1;assert(!power_manager_poll()&&!(regs[1]&5));
    reset();stuck_low=true;clock_ms=10000;assert(!power_manager_poll()&&arms==0);
    reset();buttons=14;clock_ms=10000;assert(!power_manager_poll()&&sleep_calls==0);
    reset();clock_ms=60000;screen_ok=false;assert(!power_manager_poll());
    assert(deep_at==0&&!open_book&&resumes==0&&redraws==1);
    reset();clock_ms=60000;button_during_screen=true;assert(!power_manager_poll());
    assert(deep_at==0&&!open_book&&redraws==1);
    reset();clock_ms=60000;rtc_stuck=true;assert(!power_manager_poll()&&deep_at==0);
    reset();clock_ms=60000;ram_error=1;assert(!power_manager_poll()&&!open_book&&!sd_off);
    reset();clock_ms=60000;wake_error=1;assert(!power_manager_poll()&&!open_book&&!sd_off);
    reset();g_deep_timer_armed=true;regs[14]=0x83;regs[1]=5;
    power_set_sleep_timeout_minutes(30);assert(regs[14]==3&&regs[1]==0);
    assert(power_sleep_timeout_minutes()==30);
    reset(255);assert(power_sleep_timeout_minutes()==10);
    reset();clock_ms=60000;p0_change_at=60280;cd_change_at=60310;
    expect_deep();assert(deep_at>=60510);
    reset();clock_ms=60000;fail_write_reg=14;regs[14]=0x83;
    assert(!power_manager_poll()&&!screen_called&&deep_at==0);
    reset();clock_ms=60000;late_button=true;
    bool restarted=false;try{power_manager_poll();}catch(Restart&){restarted=true;}
    assert(restarted&&sd_off&&redraws==0);
    reset();clock_ms=60000;sd_readback_failed=true;
    restarted=false;try{power_manager_poll();}catch(Restart&){restarted=true;}
    assert(restarted&&sd_off&&deep_at==0&&redraws==0);
    reset();clock_ms=60000;cloud_ticks=25;expect_deep();
    assert(cloud_polls==25 && !open_book);
    reset();clock_ms=60000;cloud_stuck=true;
    assert(!power_manager_poll()&&!sd_off&&!screen_called&&redraws==1);
    assert(clock_ms>=120000);
    reset();clock_ms=60000;cloud_ticks=25;button_during_upload=true;
    assert(!power_manager_poll()&&!sd_off&&!screen_called&&redraws==1);
    reset(10);clock_ms=10000;wakes={{290000,8}};
    assert(power_manager_poll()&&!screen_called&&reading_active);
    assert(g_last_activity_ms==0);
    reset(10);clock_ms=10000;notice=true;notice_deadline=60000;wakes={{50000,0}};
    assert(power_manager_poll()&&!notice&&!screen_called&&g_last_activity_ms==0);
    assert(timer_us>49000000&&timer_us<=50000000);
    puts("sleep: register, deadline, wake priority, settings, statistics and failure checks passed");
}
