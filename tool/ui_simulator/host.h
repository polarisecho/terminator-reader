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
#include "vectorfont.h"
#include "../host_flash_fonts.h"
#include "ui_layout.h"
#include "ui_text.h"
#include "app_launcher.h"
#include "app_reader_txt_set.h"
#include "app_settings.h"
#include "local_network.h"
#include "sleep_timeout.h"
#include "loading_ui.h"
#include "reader_storage.h"
#include "reader_alarm.h"
#include "reader_cloud.h"
#include "reader_cover_log.h"
#include "boot_cover.h"
#include "epub_metadata.h"
#include "sd.h"
using std::min;
using std::max;
constexpr int BB_MODE_1BPP=1, BB_MODE_4BPP=3, BBEP_BLACK=0, BBEP_WHITE=15;
constexpr int BBEP_SUCCESS=0, CLEAR_FAST=0;
inline void* ps_malloc(size_t n) { return malloc(n); }
inline const uint8_t* vectorfont_reader_glyph(uint32_t, int) { return nullptr; }
inline void vectorfont_close() {}
struct { template<class... T> void printf(T...) {} void println(const char*) {} } Serial;
inline float radians(float degrees) { return degrees * 3.14159265f / 180; }
static std::string capture_update_path;
class FASTEPD {
    int w_, h_;
    std::vector<uint8_t> data_;
    std::vector<uint8_t> overlay_base_;
    int visible_footer_px_ = 0;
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
    void drawPixelFast(int x,int y,uint8_t c) { pixel(x,y,c); }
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
    void enableVisibleTracking(int footer_px = 0) { visible_footer_px_ = footer_px; }
    void apply1bppContrastMask() {
        if (!visible_footer_px_) {
            for (size_t i = 0; i < data_.size(); ++i) {
                const int base = overlay_base_.empty() ? 255 : overlay_base_[i];
                const int high = (data_[i] >> 4) <= 5 ? ((base >> 4) < 8 ? 15 : 0) : (base >> 4);
                const int low = (data_[i] & 15) <= 5 ? ((base & 15) < 8 ? 15 : 0) : (base & 15);
                data_[i] = (high << 4) | low;
            }
            return;
        }
        const auto artwork = data_;
        if (!overlay_base_.empty()) data_ = overlay_base_;
        auto ink = [&](int x, int y) {
            const uint8_t pair = artwork[y * (w_ / 2) + x / 2];
            return (x & 1 ? pair & 15 : pair >> 4) <= 5;
        };
        for (int y = 0; y < h_; ++y) for (int x = 0; x < w_; ++x) {
            if (!ink(x, y)) continue;
            for (int py = max(0, y - 2); py <= min(h_ - 1, y + 2); ++py)
                for (int px = max(0, x - 2); px <= min(w_ - 1, x + 2); ++px)
                    if (!ink(px, py)) pixel(px, py, 15);
            pixel(x, y, 0);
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
void sysmode_format_footer_battery(char* out, size_t out_size, int mv);
inline void sysmode_format_rtc_time(char* s,size_t n){snprintf(s,n,"23:59");}
inline bool sysmode_begin_footer_warning(FASTEPD&,int,int){return false;}
inline bool sysmode_rtc_needs_sync(){return false;}
inline bool sysmode_keep_boot_cover(){return true;}
inline bool sysmode_skip_boot_cover(){return true;}
inline ReaderAlarmConfig reader_alarm_config(){return {1,420,true,true,1,{{420,true}}};}
inline bool reader_alarm_local_enabled(){return true;}
inline bool reader_alarm_test_enabled(){return false;}
inline bool reader_cloud_busy(){return false;}
inline bool reader_cloud_bound(){return true;}
inline const char* reader_cloud_account(){return "已绑定：测试账号";}
inline bool reader_cloud_offline(){return false;}
inline uint32_t reader_cloud_user_id(){return 1;}
inline const char* reader_cloud_message(){return "同步完成";}
inline const char* reader_cloud_conflict_title(){return "";}
inline bool reader_cloud_conflict_is_batch(){return false;}
inline size_t reader_cloud_report_count(){return 0;}
inline bool reader_cloud_report_item(size_t,ReaderCloudBookResult*){return false;}
static ReaderCoverLog host_cloud_log;
inline ReaderCoverLog& reader_cloud_cover_log(){return host_cloud_log;}
inline bool reader_storage_book_receipt(uint32_t,const char*,ReaderBookReceipt*){return false;}
inline int boot_cover_image_count(bool){return 0;}
inline bool boot_cover_image_options(bool,int,bool&,bool&,bool&){return false;}
inline uint64_t sysmode_rtc_timestamp(){return 1800000000;}
inline void sysmode_draw_footer_text(FASTEPD& d,bool warning,const char* t,int x,int y,int r,int lh){
    utf8font_draw_footer_line(t,x,y,r,lh,d.currentBuffer(),d.width(),d.height(),warning);
}
static bool host_shift=false;
inline bool app_is_shift(){return host_shift;}
inline void t2_btn_capture_begin(){} inline void t2_btn_capture_end(){} inline void t2_btn_capture_poll(){}
inline void loading_ui_poll(){}
static bool host_auto_sleep=true;
static uint8_t host_sleep_minutes=10;
inline bool power_auto_sleep_enabled(){return host_auto_sleep;}
inline uint8_t power_sleep_timeout_minutes(){return host_sleep_minutes;}
inline uint64_t reader_storage_book_updated(const char*){return 0;}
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
namespace local_network {
static Status preview_status{true,true,false,false,true,TransferStage::Waiting,
                             ConnectionAttempt::Idle,"192.168.100.200",
                             "Very-long-WIFI-name-for-testing",0,true,false};
inline Status status(){return preview_status;}
}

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
