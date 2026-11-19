#include <cassert>
#include <cstdint>
#include <cstdio>
#include "btn.h"
constexpr int SD_CLK=42, SD_CMD=41, SD_D0=2, INPUT=1;
static bool g_sd_ready=true, g_sd_mount_attempted=true;
static int step=0;
void utf8font_deinit(){assert(step++==0);}
void sd_dir_close(){assert(step++==1);}
void sd_deinit(){assert(step++==2);}
void pinMode(int pin,int mode){
    assert(!g_sd_ready&&!g_sd_mount_attempted&&mode==INPUT);
    const int pins[]={SD_CLK,SD_CMD,SD_D0};assert(pin==pins[step++-3]);
}
void bbepPCA9535DigitalWrite(uint8_t pin,uint8_t value){assert(step++==6&&pin==8&&value==1);}
static struct {
    uint8_t reg=0, direction=0xfe, levels=1;
    bool nack=false, short_read=false;
    void beginTransmission(uint8_t address){assert(address==0x20&&step>=7);}
    void write(uint8_t value){reg=value;}
    int endTransmission(bool stop){assert(!stop);return nack ? 1 : 0;}
    int requestFrom(uint8_t address,uint8_t length){
        assert(address==0x20&&length==1);
        return short_read ? 0 : 1;
    }
    int read(){assert(reg==7||reg==1);return reg==7 ? direction : levels;}
} Wire;
static int mount_calls=0;
static bool card_present=false;
constexpr int SD_FREQ=20000, UTF8FONT_HEADING=1;
struct { template<class... T> void printf(T...){} void println(const char*){} } Serial;
void delay(int){}
bool t2_sd_card_present(){return card_present;}
bool sd_init(int,int,int,int){++mount_calls;return true;}
bool utf8font_init(const char*,const char*){return true;}
bool utf8font_load_font(int,const char*,const char*){return true;}
#include "shutdown.inc"
int main(){
#if READER_HAS_SD_POWER_SWITCH
    assert(sysmode_shutdown_sd_for_deep_sleep()&&step==7);
    step=0;Wire.levels=0;
    assert(!sysmode_shutdown_sd_for_deep_sleep());
    step=0;Wire.levels=1;Wire.direction=0xff;
    assert(!sysmode_shutdown_sd_for_deep_sleep());
    step=0;Wire.direction=0xfe;Wire.short_read=true;
    assert(!sysmode_shutdown_sd_for_deep_sleep());
    step=0;Wire.short_read=false;Wire.nack=true;
    assert(!sysmode_shutdown_sd_for_deep_sleep());
    puts("SD shutdown: close files, unmount, release bus, power off and verify PCA output passed");
#else
    assert(sysmode_shutdown_sd_for_deep_sleep()&&step==6);
    puts("SD shutdown: release bus without accessing an absent power switch passed");
#endif
#if READER_USE_SD_CD
    assert(!sys_try_init_sd()&&mount_calls==0);
    card_present=true;
#endif
    assert(sys_try_init_sd()&&mount_calls==1);
}
