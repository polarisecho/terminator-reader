#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "utf8font.h"
#include "vectorfont.h"
using std::max;
constexpr int BB_MODE_1BPP=1, BB_MODE_4BPP=3, BBEP_WHITE=1, BBEP_BLACK=0, CLEAR_NONE=0, CLEAR_FAST_PREWHITE=8, BBEP_SUCCESS=0;
constexpr int FONT_12x16=0, BUILTIN_FONT=-1;
static uint32_t now;
static bool g_alarm_boot=false,g_alarm_checkpoint_boot=false,keep_cover=false;
static bool g_sd_ready=true,g_epd_ready=true,skip_cover=true;
enum SysMode { SYSMODE_INIT, SYSMODE_APP_READER, SYSMODE_SET };
static SysMode g_sys_mode;
static uint8_t g_button_candidate=15,g_button_stable=15,g_button_same=2;
static bool g_init_button_down,g_ignore_wake_release;
static uint64_t g_alarm_notice_until;
bool sysmode_keep_boot_cover(){return keep_cover;}
bool sysmode_skip_boot_cover(){return skip_cover;}
bool sysmode_alarm_boot(){return g_alarm_boot||g_alarm_checkpoint_boot;}
void sysmode_set(SysMode mode){g_sys_mode=mode;}
void sysmode_sync_button_state(uint8_t keys){g_button_candidate=g_button_stable=keys;g_button_same=2;}
void power_note_user_activity(){}
void loading_ui_begin(){}
void loading_ui_end(){}
bool sys_try_init_sd(){return g_sd_ready=true;}
constexpr int ESP_RST_DEEPSLEEP=1;
int esp_reset_reason(){return ESP_RST_DEEPSLEEP;}
static uint16_t g_alarm_minutes=425;
static unsigned g_alarm_cover_id=0, drawn_alarm_cover=0;
static bool wake_label=false;
static bool large_font_ok=true, body_font=true, flash_fonts=false;
static uint8_t active_font=UTF8FONT_BODY;
struct TextDraw {
    std::string text;
    int font, x, y, height;
};
static std::vector<TextDraw> text_draws;
static void record_text(const char* text, int font, int x, int y, int height) {
    text_draws.push_back({text,font,x,y,height});
}
static void expect_text(const TextDraw& expected, size_t index=0) {
    const auto& draw=text_draws.at(index);
    assert(draw.text==expected.text&&draw.font==expected.font);
    assert(draw.x==expected.x&&draw.y==expected.y&&draw.height==expected.height);
}
static char large_time[16];
static int font_closes;
static bool capture, held, tap, busy_forever, power_fault;
static int update_rc, capture_ends;
static int boot_draws, standby_draws, app_inits, app_button_calls;
static bool standby_available;
uint32_t millis(){return now;}
void delay(int ms){now+=ms;}
void t2_btn_capture_begin(){capture=true;}
void t2_btn_capture_end(){capture=false;++capture_ends;}
void t2_btn_capture_update(void*){assert(capture);}
uint8_t t2_btnReadAll(){return held?14:15;}
bool utf8font_font_loaded(uint8_t id){
    return id==UTF8FONT_BODY ? body_font :
           flash_fonts && (id==UTF8FONT_ASCII_40 || id==UTF8FONT_ASCII_60);
}
bool utf8font_select_font(uint8_t id){
    if(!utf8font_font_loaded(id)) return false;
    active_font=id;
    return true;
}
uint8_t utf8font_current_font(){return active_font;}
int utf8font_font_height(uint8_t id){return id==UTF8FONT_ASCII_40?40:60;}
int utf8font_measure_text(const char*){return 400;}
void utf8font_drawSingleLine_buf(const char* text,int x,int y,int,int height,uint8_t*,int,int){
    record_text(text,active_font,x,y,height);
}
void vectorfont_close(){++font_closes;}
VectorFontError vectorfont_last_error(){return VECTORFONT_FILE_ERROR;}
const char* vectorfont_error_string(VectorFontError){return "font unavailable";}
void sysmode_format_rtc_time(char* out,size_t n){snprintf(out,n,"07:00");}
struct { template<class... T> void printf(T...){} } Serial;
struct FASTEPD {
    void (*callback)(void*)=t2_btn_capture_update;
    uint8_t pixel=0;
    void setUpdateCallback(void (*cb)(void*)){callback=cb;}
    int power_down_calls=0;int einkPower(int on){assert(on==0);++power_down_calls;return update_rc;}
    int mode=BB_MODE_1BPP;
    void setMode(int value){mode=value;}
    void setFont(int font){assert(font==FONT_12x16);}
    void setTextColor(int color){assert(color==BBEP_BLACK);}
    void drawString(const char* text,int x,int y){record_text(text,BUILTIN_FONT,x,y,16);}
    void fillScreen(int color){assert(color==(mode==BB_MODE_1BPP?BBEP_WHITE:15));}
    int clearWhite(bool keep_power){assert(keep_power);return update_rc;}
    void backupPlane(){}
    int width(){return 1404;} int height(){return 1872;}
    uint8_t* currentBuffer(){return &pixel;}
    int fullUpdate(int clear_mode,bool keep_power){
        assert(keep_power==capture&&font_closes==1);
        assert(clear_mode==(capture?CLEAR_FAST_PREWHITE:CLEAR_NONE));
        if(capture){held=tap;callback(nullptr);held=false;callback(nullptr);}
        return update_rc;
    }
    bool servicePower(){return busy_forever||now<15;}
    bool powerOffVerified() {return !power_fault && !servicePower();}
};
static FASTEPD display;
static FASTEPD* g_sys_epd=&display;
void app_reader_init(FASTEPD&){++app_inits;}
void app_handle_btn(uint8_t){++app_button_calls;}
static void draw_startup_cover(FASTEPD&){++boot_draws;}
bool boot_cover_draw_standby(FASTEPD&){++standby_draws;return standby_available;}
bool system_draw_alarm_clock(FASTEPD&,const char* text){
    assert(capture&&display.mode==BB_MODE_4BPP);
    snprintf(large_time,sizeof(large_time),"%s",text);
    wake_label=!strcmp(text,"07:05");
    return large_font_ok;
}
bool custom_cover=false;
bool boot_cover_draw(FASTEPD&,bool alarm,unsigned cover_id){assert(alarm);drawn_alarm_cover=cover_id;return custom_cover;}
#include "screen.inc"
void reset(){
    g_sys_mode=SYSMODE_INIT;keep_cover=g_alarm_checkpoint_boot=false;display.power_down_calls=0;
    g_sd_ready=g_epd_ready=skip_cover=true;
    g_init_button_down=g_ignore_wake_release=standby_available=false;
    sysmode_sync_button_state(15);
    boot_draws=standby_draws=app_inits=app_button_calls=0;
    now=0;capture=held=tap=busy_forever=power_fault=g_alarm_boot=wake_label=flash_fonts=false;
    body_font=true;active_font=UTF8FONT_BODY;text_draws.clear();
    update_rc=capture_ends=font_closes=0;large_font_ok=true;large_time[0]=0;g_alarm_minutes=425;
}
int main(){
    reset();keep_cover=true;assert(sysmode_show_deep_sleep_screen()&&display.power_down_calls==1&&font_closes==1);
    assert(boot_draws==1&&standby_draws==0);
    reset();standby_available=true;assert(sysmode_show_deep_sleep_screen());
    assert(boot_draws==0&&standby_draws==1);
    reset();assert(sysmode_show_deep_sleep_screen());
    assert(boot_draws==1&&standby_draws==1);
    reset();g_alarm_checkpoint_boot=true;assert(sysmode_show_deep_sleep_screen()&&display.power_down_calls==1&&font_closes==0);

    reset();assert(sysmode_show_deep_sleep_screen()&&now>=15);
    assert(!capture&&capture_ends==1&&display.callback==t2_btn_capture_update);
    reset();tap=true;assert(!sysmode_show_deep_sleep_screen());
    assert(!held&&!capture&&display.callback==t2_btn_capture_update);
    reset();busy_forever=true;assert(!sysmode_show_deep_sleep_screen()&&now==1000);
    reset();update_rc=1;assert(!sysmode_show_deep_sleep_screen());
    reset();power_fault=true;assert(!sysmode_show_deep_sleep_screen());
    reset();g_alarm_boot=true;assert(sysmode_show_deep_sleep_screen()&&wake_label);
    reset();g_alarm_boot=true;custom_cover=true;g_alarm_cover_id=4;
    assert(sysmode_show_deep_sleep_screen()&&!wake_label&&drawn_alarm_cover==4);custom_cover=false;g_alarm_cover_id=0;
    reset();g_alarm_boot=true;large_font_ok=false;
    assert(sysmode_show_deep_sleep_screen()&&text_draws.size()==1);
    expect_text({"07:05",UTF8FONT_BODY,502,886,100});
    reset();g_alarm_boot=true;large_font_ok=false;flash_fonts=true;
    assert(sysmode_show_deep_sleep_screen()&&text_draws.size()==1);
    expect_text({"07:05",UTF8FONT_ASCII_60,502,906,60});
    assert(active_font==UTF8FONT_BODY);
    reset();g_alarm_boot=true;large_font_ok=body_font=false;
    assert(sysmode_show_deep_sleep_screen()&&text_draws.size()==1);
    expect_text({"07:05",BUILTIN_FONT,672,906,16});
    reset();g_alarm_boot=true;g_alarm_minutes=0xffff;
    assert(sysmode_show_deep_sleep_screen()&&!strcmp(large_time,"07:00"));

    reset();held=true;sysmode_finish_boot();
    assert(g_sys_mode==SYSMODE_APP_READER&&app_inits==1&&boot_draws==0);
    sysmode_handle_btn();held=false;sysmode_handle_btn();sysmode_handle_btn();
    assert(!g_ignore_wake_release&&app_button_calls==0);
    held=true;sysmode_handle_btn();assert(app_button_calls==1);
    reset();skip_cover=false;sysmode_finish_boot();
    assert(g_sys_mode==SYSMODE_INIT&&boot_draws==1&&app_inits==0);
    reset();g_sd_ready=false;sysmode_finish_boot();
    assert(g_sys_mode==SYSMODE_INIT&&boot_draws==1);
    held=true;sysmode_handle_btn();sysmode_handle_btn();
    held=false;sysmode_handle_btn();sysmode_handle_btn();
    assert(g_sd_ready&&g_sys_mode==SYSMODE_APP_READER&&app_inits==1);
    reset();g_alarm_boot=true;sysmode_finish_boot();
    assert(g_sys_mode==SYSMODE_INIT&&boot_draws==0&&app_inits==0);
    g_sys_epd=nullptr;assert(!sysmode_show_deep_sleep_screen());
    puts("startup and standby: cover selection, wake-key debounce, alarm clock fallback and panel power-down passed");
}
