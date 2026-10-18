#pragma once
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <sys/stat.h>
#include "utf8font.h"
#include "ui_layout.h"
#include "ui_text.h"
#include "app_launcher.h"
#include "app_reader_txt_set.h"
#include "app_settings.h"
#include "loading_ui.h"
#include "reader_storage.h"
#include "epub_metadata.h"
#include "sd.h"
using std::min;
using std::max;
constexpr int BB_MODE_1BPP=1, BB_MODE_4BPP=3, BBEP_BLACK=0, BBEP_WHITE=15;
constexpr int BBEP_SUCCESS=0, CLEAR_FAST=0;
inline void* ps_malloc(size_t n) { return malloc(n); }
struct { template<class... T> void printf(T...) {} void println(const char*) {} } Serial;
inline float radians(float degrees) { return degrees * 3.14159265f / 180; }
static std::string capture_update_path;
class FASTEPD {
    int w_, h_;
    std::vector<uint8_t> data_;
    std::vector<uint8_t> overlay_base_;
public:
    FASTEPD(int w,int h):w_(w),h_(h),data_(w*h/2,255){}
    int width() const { return w_; } int height() const { return h_; }
    int getRotation() { return 90; }
    uint8_t* currentBuffer() { return data_.data(); }
    uint8_t* previousBuffer() { return data_.data(); }
    void setMode(int) {} // Render all host previews as grayscale.
    void fillScreen(int c) { std::fill(data_.begin(),data_.end(),c*17); }
    void pixel(int x,int y,int c) {
        if(x<0||x>=w_||y<0||y>=h_) return;
        auto& p=data_[y*(w_/2)+x/2];
        p=x%2?(p&240)|c:(p&15)|(c<<4);
    }
    void fillRect(int x,int y,int w,int h,int c) {
        for(int yy=max(0,y); yy<min(h_,y+h); ++yy)
            for(int xx=max(0,x); xx<min(w_,x+w); ++xx) pixel(xx,yy,c);
    }
    void drawRect(int x,int y,int w,int h,int c) {
        fillRect(x,y,w,1,c); fillRect(x,y+h-1,w,1,c);
        fillRect(x,y,1,h,c); fillRect(x+w-1,y,1,h,c);
    }
    void drawLine(int x,int y,int x1,int y1,int c) {
        int dx=abs(x1-x), sx=x<x1?1:-1, dy=-abs(y1-y), sy=y<y1?1:-1,e=dx+dy;
        for(;;){ pixel(x,y,c); if(x==x1&&y==y1)break; int e2=2*e;
            if(e2>=dy){e+=dy;x+=sx;} if(e2<=dx){e+=dx;y+=sy;} }
    }
    void fillCircle(int x,int y,int r,int c) {
        for(int yy=-r;yy<=r;++yy) for(int xx=-r;xx<=r;++xx)
            if(xx*xx+yy*yy<=r*r)pixel(x+xx,y+yy,c);
    }
    template<class... T> void seed1bppPreviousBlackFrameMask(T...) {}
    template<class... T> void seed1bppPreviousWhiteFrameMask(T...) {}
    template<class... T> void begin1bppOverlay(T...) {
        overlay_base_=data_; fillScreen(15);
    }
    void apply1bppContrastMask() {
        for(size_t i=0;i<data_.size();++i){
            const int base=overlay_base_.empty()?255:overlay_base_[i];
            const int high=(data_[i]>>4)<=5?((base>>4)<8?15:0):(base>>4);
            const int low=(data_[i]&15)<=5?((base&15)<8?15:0):(base&15);
            data_[i]=(high<<4)|low;
        }
    }
    template<class... T> void partialUpdate(T...) { if(!capture_update_path.empty())save(capture_update_path); }
    template<class... T> void fullUpdate(T...) {}
    void backupPlane() {}
    int loadBMP(uint8_t*,int,int,int,int) { return 0; }
    void save(const std::string& name) {
        FILE* f=fopen(name.c_str(),"wb"); assert(f);
        fprintf(f,"P5\n%d %d\n255\n",w_,h_);
        for(auto p:data_){fputc((p>>4)*17,f);fputc((p&15)*17,f);} fclose(f);
    }
};
inline int sysmode_read_battery_mv(){return 4100;}
inline void sysmode_format_footer_battery(char* s,size_t n,int){snprintf(s,n,"4.10V");}
inline void sysmode_format_rtc_time(char* s,size_t n){snprintf(s,n,"23:59");}
inline bool sysmode_begin_footer_warning(FASTEPD&,int,int){return false;}
inline bool sysmode_rtc_needs_sync(){return false;}
inline uint64_t sysmode_rtc_timestamp(){return 1800000000;}
inline void sysmode_draw_footer_text(FASTEPD& d,bool,const char* t,int x,int y,int r,int lh){
    utf8font_drawSentance_buf(t,x,y,r,lh,d.currentBuffer(),d.width(),d.height());
}
static bool host_shift=false;
inline bool app_is_shift(){return host_shift;}
inline void t2_btn_capture_begin(){} inline void t2_btn_capture_end(){} inline void t2_btn_capture_poll(){}
inline void loading_ui_poll(){}
inline bool power_auto_sleep_enabled(){return true;}
inline uint64_t reader_storage_total_time_load(){return 36000000;}
inline int reader_document_current_page(){return 12344;}
inline int reader_document_total_pages(){return 99999;}
inline int reader_document_bookmark_page(int i){return i==2?12344:98760+i;}
inline int reader_document_toc_count(){return 9999;}
inline int reader_document_toc_depth(int i){return i%6;}
inline int reader_document_toc_page(int i){return i*2;}
inline const char* reader_document_toc_title(int){return "很长的章节标题用于检查文字与页码边界以及深层级目录";}
inline const char* reader_document_name(){return "很长的书名用于检查页脚不能覆盖电量与时间.epub";}
inline int sd_dir_count(){return 99999;}
inline const char* sd_dir_path(){return "/sdcard/一个很长的目录名称/继续测试长目录路径不可覆盖右侧项目数量";}
inline const DirEntry* sd_dir_get(int i){
    static DirEntry e={}; strcpy(e.name,"一个很长的文件或文件夹名称用于边界检查.epub");
    e.is_dir=i%2;e.size=98765432;return &e;
}
inline int img_get_rotation(){return 90;}
inline void img_set_rotation(int){} inline void img_set_force_linear_gray(bool){}
inline void img_set_floyd_steinberg(bool){} inline void img_set_force_fullscreen(bool){}
inline void img_set_target_rect(int,int,int,int){} inline void img_clear_target_rect(){}
inline void img_set_cache_variant(const char*){}
inline bool img_show_png_cached(FASTEPD&,const char*){return false;}
inline bool img_show_jpg_cached(FASTEPD&,const char*){return false;}
inline void thumbnail_failure_store(const char*,const char*){}
inline bool app_settings_gallery_default_linear_gray(){return true;}
inline bool app_settings_gallery_floyd_steinberg(){return true;}
inline bool app_settings_gallery_show_filename(){return true;}
int host_gallery_mode=0;
inline int app_settings_gallery_display_type(){return host_gallery_mode;}
inline bool localtime_r(const time_t* t,tm* out){auto p=localtime(t);if(!p)return false;*out=*p;return true;}
using String=std::string;
struct IPAddress { std::string toString()const{return "192.168.100.200";} IPAddress(int,int,int,int){} };
struct { String SSID(){return "Very-long-WIFI-name-for-testing";} IPAddress localIP(){return {0,0,0,0};} } WiFi;
inline bool station_connected(){return true;}

// Only the rendering entry points are wrapped; metrics and pixels come from
// the firmware renderer and the local .fdx/.fnt files.
static std::string page_name;
static FILE* trace_file=nullptr;
inline void trace_text(const char* s,int x,int y,int right,int lh,bool single){
    if(trace_file)fprintf(trace_file,"%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\n",
        page_name.c_str(),x,y,right,lh,utf8font_measure_text(s),single?1:0,s);
}
inline void trace_single(const char* s,int x,int y,int r,int lh,uint8_t* b,int w,int h){
    trace_text(s,x,y,r,lh,true); utf8font_drawSingleLine_buf(s,x,y,r,lh,b,w,h);
}
inline void trace_sentence(const char* s,int x,int y,int r,int lh,uint8_t* b,int w,int h){
    trace_text(s,x,y,r,lh,false); utf8font_drawSentance_buf(s,x,y,r,lh,b,w,h);
}
