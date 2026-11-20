#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "btn.h"
constexpr int INPUT=1, OUTPUT=0, BBEP_SUCCESS=0;
constexpr int SDA_PIN=40, SCL_PIN=39;
static uint8_t regs[8], ioRegs[24];
struct { void begin(int,int){} } Wire;
void delay(int){}
int bbepI2CReadRegister(unsigned char addr,unsigned char reg,unsigned char* out,int n){
    assert(addr==0x20&&reg+n<=8);memcpy(out,regs+reg,n);return n;
}
void bbepI2CWrite(int addr,const uint8_t* data,int n){
    assert(addr==0x20&&n==2);regs[data[0]]=data[1];
    // TPS controls must never be briefly driven high during initialization.
    assert((regs[2]&~regs[6]&0x0e)==0);
#if PCB_VERSION == TERMINATOR2_2
    // A card may ground CD throughout startup. Never enable a high output.
    assert((regs[3]&~regs[7]&0x80)==0);
#endif
}
int bbepI2CInit(uint8_t,uint8_t,int){return 0;}
void bbepPinMode(int,int){}
struct FASTEPDSTATE {
    struct { int ioSPV=1,ioCKV=2,ioSPH=3,ioLE=4,ioCL=5,ioSDA=40,ioSCL=39,bus_width=16; } panelDef;
    int bit_bang=0;
};
#include "pca.inc"
int main(){
    memset(regs,255,sizeof(regs));memset(ioRegs,0,sizeof(ioRegs));
    // Configuring a button alone must not silently enable SD or drive LED.
    bbepPCA9535PinMode(10,INPUT);assert(regs[7]==255&&regs[3]==255);
    t2_btn_init();
    const uint8_t expected_config=PCB_VERSION==TERMINATOR2_2 ? 0x7c :
                                  READER_HAS_SD_POWER_SWITCH ? 0xfc : 0xfd;
    const uint8_t expected_sd_latch=!READER_HAS_SD_POWER_SWITCH || READER_TEST_SD_POWER_OFF;
    assert(regs[7]==expected_config&&(regs[3]&3)==expected_sd_latch);
#if PCB_VERSION == TERMINATOR2_2
    assert((regs[3]&0x80)==0);
#endif
    const uint8_t port1_out=regs[3], port1_config=regs[7];
    FASTEPDSTATE state;assert(EPDiyV7IOInit(&state)==0);
    assert(regs[3]==port1_out&&regs[7]==port1_config);
    // A stale mirror must not turn a deliberately disabled card back on.
    bbepPCA9535DigitalWrite(8,1);memset(ioRegs,0,sizeof(ioRegs));
    bbepPCA9535DigitalWrite(9,1);assert((regs[3]&3)==3);
    bbepPCA9535PinMode(14,INPUT);assert(regs[7]==expected_config);
    puts("PCA: explicit active-low SD enable, port preservation, stale mirror and TPS glitch checks passed");
}
