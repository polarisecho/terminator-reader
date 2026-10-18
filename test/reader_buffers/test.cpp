#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "reader_page_buffer.h"
using std::min; using std::max;
#undef assert
#define assert(c) do { if (!(c)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); std::exit(1); } } while(0)
constexpr int BB_MODE_1BPP=1, BB_MODE_4BPP=3, BBEP_BLACK=0, BBEP_WHITE=15;
constexpr int BBEP_SUCCESS=0, CLEAR_FAST=1, CLEAR_EX_FAST=2;
struct {template<class... T> void printf(const char*,T...) {}} Serial;
static std::map<void*,size_t> allocations;
static bool fail_alloc;
static int trims;
static size_t largest_allocation;
static void* ps_malloc(size_t bytes) {
    if (fail_alloc) return nullptr;
    void* p=std::malloc(bytes); assert(p); allocations[p]=bytes;
    largest_allocation=max(largest_allocation,bytes); return p;
}
static void test_free(void* p) {
    if (p) { assert(allocations.erase(p)==1); std::free(p); }
}
static void utf8font_trim_glyph_cache() {++trims;}
class FASTEPD {
public:
    int w=80,h=64,rotation=90,mode=BB_MODE_4BPP,update_result=0,updates=0;
    std::vector<uint8_t> work=std::vector<uint8_t>(w*h/2,0xff), shown;
    int width(){return w;} int height(){return h;} int getRotation(){return rotation;}
    int getMode(){return mode;} void setMode(int m){mode=m;}
    uint8_t* currentBuffer(){return work.data();}
    void fillScreen(int c){std::fill(work.begin(),work.end(),uint8_t(c*17));}
    int prepareFastUpdate(){return 0;}
    int fullUpdate(int,bool){++updates;shown=work;return update_result;}
    void backupPlane(){}
};
#define free test_free
#include "page_buffer.inc"
#undef free
#include "screenshot_pixel.inc"

static void memory_checks() {
    FASTEPD d; ReaderPageBuffer buffer;
    for(auto dims : {std::pair<int,int>{2070,2760},{1404,1872}}) {
        d.w=dims.first; d.h=dims.second; d.work.resize((size_t)d.w*d.h/2);
        for(size_t i=0;i<d.work.size();++i)d.work[i]=uint8_t(i*73+11);
        const auto original=d.work;
        assert(buffer.capture(d,3)); assert(allocations.size()==1);
        assert(allocations.begin()->second==d.work.size());
        d.mode=BB_MODE_1BPP; d.fillScreen(0); // menu/overlay destroys work arena
        const uint8_t* saved=buffer.get(d,3); assert(saved);
        assert(std::equal(original.begin(),original.end(),saved));
        assert(!buffer.get(d,4) && !buffer.restore(d,4));
        assert(buffer.restore(d,3) && d.work==original && d.mode==BB_MODE_4BPP);
        d.rotation=0; assert(!buffer.get(d,3)); d.rotation=90;
        buffer.invalidate(); assert(!buffer.get(d,3)); buffer.release(); assert(allocations.empty());
    }
    fail_alloc=true; assert(!buffer.capture(d,0) && !buffer.get(d,0));
    assert(trims>0 && allocations.empty()); fail_alloc=false;
    assert(buffer.capture(d,0)); buffer.release(); assert(allocations.empty());
    // PNG reads its explicit retained input even while the work plane is 1bpp.
    d.w=8;d.h=6;d.work.assign(24,0); d.mode=BB_MODE_1BPP;
    std::vector<uint8_t> saved(24);
    for(int rotation : {0,90,180,270}) {
        d.rotation=rotation;
        for(int y=0;y<d.h;++y)for(int x=0;x<d.w;++x) {
            int nx=x,ny=y,nw=d.w;
            if(rotation==90){nx=y;ny=d.w-1-x;nw=d.h;}
            if(rotation==180){nx=d.w-1-x;ny=d.h-1-y;}
            if(rotation==270){nx=d.h-1-y;ny=x;nw=d.h;}
            auto& b=saved[ny*nw/2+nx/2]; const int value=(x+y*3)&15;
            b=nx&1?(b&0xf0)|value:(b&15)|(value<<4);
        }
        for(int y=0;y<d.h;++y)for(int x=0;x<d.w;++x)
            assert(logical_gray4(d,saved.data(),x,y)==((x+y*3)&15));
    }
}
namespace actions {
static FASTEPD display,*g_disp=&display;
static ReaderPageBuffer buffer;
static int g_cur_page=0,g_pre_rendered_page=-1,g_select,g_select_prev;
static uint32_t g_total_pages=48;
static int chapters=0,indicators=0;
static bool g_shift=false,g_footer_show_rtc=false,g_skip_pre_render_once=false,pending=false;
static bool g_txt_file=true,g_page_offsets=true;
static uint32_t g_last_turn_ms;
static int renders,pre_renders,saves;
static std::vector<uint8_t> exported;
constexpr int TXT_SET_RETURN=2;
static uint32_t millis(){return 100;}
static void loading_ui_begin(){} static void loading_ui_end(){} static void loading_ui_take_shown(){}
static void t2_btn_capture_begin(){} static void t2_btn_capture_end(){}
static bool t2_btn_capture_pending(){return pending;}
static bool app_is_shift(){return g_shift;}
static bool is_external_page(int){return false;}
static void render_page_content(int p){++renders;std::fill(display.work.begin(),display.work.end(),uint8_t(p+10));}
static void pre_render_next_page(){++pre_renders;g_pre_rendered_page=g_cur_page+1;std::fill(display.work.begin(),display.work.end(),uint8_t(g_pre_rendered_page+10));}
static void reader_txt_invalidate_pre_render(){g_pre_rendered_page=-1;}
static bool reader_document_is_open(){return true;}
static void reader_document_capture_current_frame(){buffer.capture(display,g_cur_page);}
static const uint8_t* reader_document_current_frame(){return buffer.get(display,g_cur_page);}
static bool reader_document_restore_current_frame(){return buffer.restore(display,g_cur_page);}
static int reader_document_current_page(){return g_cur_page;}
static const char* reader_document_title(){return "book";}
static void reader_document_render_screenshot(){render_page_content(g_cur_page);}
static void reader_document_save_progress(){}
static void reset_view_state(){}
static void refresh_full(){display.setMode(BB_MODE_1BPP);display.fillScreen(0);}
static void sysmode_show_reader_action_indicator(FASTEPD&,const char*){}
static void sysmode_refresh_shift_indicator(FASTEPD&){++indicators;}
static void turn_page(int);
static void reader_txt_move_pages(int);
static int reader_document_total_pages(){return g_total_pages;}
static int reader_document_chapter_count(){return chapters;}
static void reader_document_move_pages(int delta){reader_txt_move_pages(delta);}
static bool reader_document_move_chapters(int delta){
    assert(g_shift);
    const int target=max(0,min(chapters-1,g_cur_page/12+delta))*12;
    if(target==g_cur_page)return false;
    g_skip_pre_render_once=true;g_pre_rendered_page=-1;turn_page(target);return true;
}
static bool page_screenshot_save(FASTEPD&,const uint8_t* frame,const char*,int,char*,unsigned){
    ++saves; exported.assign(frame,frame+display.work.size()); return true;
}
#include "reader_actions.inc"
static void check() {
    pending=false; turn_page(0); assert(renders==1 && pre_renders==1);
    assert(buffer.get(display,0)[0]==10 && display.work[0]==11);
    g_shift=true; save_reader_screenshot();
    assert(saves==1 && renders==1 && pre_renders==1 && !g_shift);
    assert(std::all_of(exported.begin(),exported.end(),[](uint8_t p){return p==10;}));
    assert(g_pre_rendered_page==1 && buffer.get(display,0)[0]==10 && display.work[0]==11);
    // Immediate NEXT after screenshot must consume the preserved frame.
    pending=true;turn_page(1);assert(renders==1 && buffer.get(display,1)[0]==11);
    pending=false;
    // MID consumes the future frame for its menu, then returns without layout.
    pre_render_next_page(); reader_txt_set_open(); assert(g_pre_rendered_page==-1);
    pending=true; reader_txt_show_current();
    assert(renders==1 && display.shown[0]==11 && buffer.get(display,1)[0]==11);
    // A jump must render the new page; a failed panel update must not commit.
    g_cur_page=5; reader_txt_show_current(); assert(renders==2 && buffer.get(display,5)[0]==15);
    display.update_result=-1;turn_page(6);assert(!buffer.get(display,6));display.update_result=0;
    // A pre-render hit is captured before the arena is reused again.
    g_cur_page=5;pending=false;pre_render_next_page();const int before=renders;
    turn_page(6);assert(renders==before && buffer.get(display,6)[0]==16 && display.work[0]==17);
    // OOM retains the existing screenshot path, with no future-page rerender.
    buffer.release();fail_alloc=true;g_shift=true;const int pre=pre_renders;
    save_reader_screenshot();assert(renders==before+1 && pre_renders==pre && exported[0]==16);
    fail_alloc=false;buffer.release();assert(allocations.empty());
}
static void navigation_checks() {
    g_cur_page=0;g_total_pages=48;g_skip_pre_render_once=false;
    chapters=0;pending=false;g_shift=true;g_pre_rendered_page=-1;
    int pre=pre_renders;
    move_reader_with_shift(1);assert(g_cur_page==10 && pre_renders==pre && g_pre_rendered_page==-1);
    move_reader_with_shift(2);assert(g_cur_page==30 && pre_renders==pre);
    move_reader_with_shift(2);assert(g_cur_page==47 && pre_renders==pre);
    int draws=renders;move_reader_with_shift(1);assert(g_cur_page==47 && renders==draws);
    move_reader_with_shift(-4);assert(g_cur_page==7);
    move_reader_with_shift(-1);assert(g_cur_page==0 && pre_renders==pre);
    // Wide arithmetic also covers coalesced/malformed large deltas safely.
    move_reader_with_shift(INT32_MAX);assert(g_cur_page==47);
    move_reader_with_shift(INT32_MIN);assert(g_cur_page==0);
    reader_txt_pre_render();assert(pre_renders==pre);
    g_shift=false;reader_txt_pre_render();assert(pre_renders==pre+1 && g_pre_rendered_page==1);
    const auto work=display.work;
    g_shift=true;reader_txt_pre_render();g_shift=false;reader_txt_pre_render();
    assert(pre_renders==pre+1 && display.work==work);
    chapters=4;g_shift=true;pre=pre_renders;
    move_reader_with_shift(1);assert(g_cur_page==12 && pre_renders==pre && g_pre_rendered_page==-1);
    move_reader_with_shift(2);assert(g_cur_page==36 && pre_renders==pre);
    g_shift=false;reader_txt_pre_render();assert(pre_renders==pre+1 && g_pre_rendered_page==37);
    pending=true;g_pre_rendered_page=-1;reader_txt_pre_render();assert(pre_renders==pre+1);
    buffer.release();assert(allocations.empty());
}
}
namespace footer {
struct FontPixels {int size;const char* text;int advance;std::vector<std::pair<int,int>> points;};
#include "font_pixels.inc"
static int font_size;
static bool shifted=true;
struct FontIndexHeader{int glyph_height;} header;
static const FontIndexHeader* utf8font_header(){header.glyph_height=font_size;return &header;}
static const FontPixels& glyphs(const char* text){for(const auto& f:fixtures)if(f.size==font_size && strcmp(f.text,text)==0)return f;std::abort();}
static int utf8font_measure_text(const char* text){return text[0] ? glyphs(text).advance : 0;}
static bool app_is_shift(){return shifted;}
static bool reader_mode=true;
static bool app_is_reader_mode(){return reader_mode;}
struct GlyphInfo {int glyph_offset_width,glyph_width;};
static int get_glyph_adv_width(uint16_t cp){char text[]={char(cp),0};return glyphs(text).advance;}
static const GlyphInfo* utf8font_find_glyph(uint16_t cp){
    static GlyphInfo result;char text[]={char(cp),0};int right=0;
    for(auto p:glyphs(text).points)right=max(right,p.first+1);
    result={0,right};return &result;
}
static uint8_t utf8font_draw_glyph(uint16_t cp,int x,int y,void(*pixel)(int,int,uint8_t)){
    char text[]={char(cp),0};for(auto p:glyphs(text).points)pixel(x+p.first,y+p.second,0);
    return glyphs(text).advance;
}
struct FASTEPD {
    int w=2070,h=2760,rot=90,mode=BB_MODE_4BPP;
    uint32_t serial=1;
    std::vector<uint8_t> current,previous,visible,driven;
    FASTEPD(int width,int height):w(width),h(height),current(w*h,1),previous(w*h,1),visible(w*h,1),driven(w*h,0){}
    uint32_t fullUpdateSerial(){return serial;}
    int width(){return w;}int height(){return h;}int getRotation(){return rot;}int getMode(){return mode;}
    void setMode(int m){mode=m;}uint8_t* currentBuffer(){return current.data();}
    void begin1bppOverlay(int,int){mode=BB_MODE_1BPP;std::fill(current.begin(),current.end(),1);std::fill(previous.begin(),previous.end(),1);}
    void rect(std::vector<uint8_t>& p,int x,int y,int rw,int rh,int c){
        for(int yy=max(0,y);yy<min(h,y+rh);++yy)for(int xx=max(0,x);xx<min(w,x+rw);++xx)p[yy*w+xx]=c;
    }
    void fillRect(int x,int y,int rw,int rh,int c){rect(current,x,y,rw,rh,c?1:0);}
    void seed1bppPreviousBlackRect(int x,int y,int rw,int rh){rect(previous,x,y,rw,rh,0);}
    void partialUpdate(bool,int start,int end){
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){int row=rot==90?w-1-x:y;
            const int i=y*w+x;if(row>=start && row<=end && current[i]!=previous[i])visible[i]=current[i];}
        previous=current;
    }
    int partialUpdateRegion(const uint8_t* pixels,int rx,int ry,int rw,int rh,bool,const uint8_t* mask){
        assert(rw>0 && rh>0);const int stride=(rw+7)/8;
        std::fill(driven.begin(),driven.end(),0);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            int nx=x,ny=y;
            if(rot==90){nx=y;ny=w-1-x;}
            else if(rot==180){nx=w-1-x;ny=h-1-y;}
            else if(rot==270){nx=h-1-y;ny=x;}
            nx-=rx;ny-=ry;
            if(nx>=0 && ny>=0 && nx<rw && ny<rh && (!mask || (mask[ny*stride+nx/8] & (0x80>>(nx&7))))) {
                visible[y*w+x]=(pixels[ny*stride+nx/8]>>(7-(nx&7)))&1;
                driven[y*w+x]=visible[y*w+x]?2:1;
            }
        }
        return BBEP_SUCCESS;
    }
};
static void utf8font_drawSentance_buf(const char* text,int x,int y,int,int,uint8_t* p,int w,int h){
    for(auto point:glyphs(text).points){const int px=x+point.first,py=y+point.second;if(px>=0 && px<w && py>=0 && py<h)p[py*w+px]=0;}
}
#define free test_free
void reader_footer_overlay(FASTEPD&,const char*,const char* = nullptr);
#include "footer_overlay.inc"
#undef free
#include "footer.inc"
static void check_strokes(const FASTEPD& d,const char* before,const char* after) {
    std::vector<uint8_t> expected(d.w*d.h,0);
    auto stamp=[&](const char* text,bool erase){
        if(!text[0])return;
        const int x=d.w*3/4-glyphs(text).advance/2,y=d.h-font_size-20;
        for(auto p:glyphs(text).points) for(int dy=erase?-1:0;dy<=(erase?1:0);++dy)
            for(int dx=erase?-1:0;dx<=(erase?1:0);++dx){
                int px=x+p.first+dx,py=y+p.second+dy;
                if(px>=0 && py>=0 && px<d.w && py<d.h)expected[py*d.w+px]=erase?2:1;
            }
    };
    stamp(before,true);stamp(after,false);
    assert(expected==d.driven);
}
static void check(){
    largest_allocation=0;
    for(auto dimensions:{std::pair<int,int>{2070,2760},{1404,1872}})
    for(int size:{40,60,80,100})for(int rot:{0,90,180,270}){
        font_size=size;FASTEPD d(dimensions.first,dimensions.second);d.rot=rot;
        const auto work=d.current;const auto history=d.previous;
        shifted=true;
        sysmode_refresh_shift_indicator(d);
        check_strokes(d,"","SHIFT");
        assert(std::count(d.visible.begin(),d.visible.end(),0)==(int)glyphs("SHIFT").points.size());
        sysmode_show_reader_action_indicator(d,"saving");
        check_strokes(d,"SHIFT","saving");
        assert(std::count(d.visible.begin(),d.visible.end(),0)==(int)glyphs("saving").points.size());
        sysmode_show_reader_action_indicator(d,"");
        check_strokes(d,"saving","");
        assert(std::all_of(d.visible.begin(),d.visible.end(),[](uint8_t p){return p==1;}));
        // Cover the OOM fallback which rebuilds a 4bpp page while saving.
        sysmode_show_reader_action_indicator(d,"saving");d.mode=BB_MODE_4BPP;
        sysmode_show_reader_action_indicator(d,"");
        assert(std::all_of(d.visible.begin(),d.visible.end(),[](uint8_t p){return p==1;}));
        sysmode_refresh_shift_indicator(d);shifted=false;sysmode_refresh_shift_indicator(d);
        check_strokes(d,"SHIFT","");
        assert(std::all_of(d.visible.begin(),d.visible.end(),[](uint8_t p){return p==1;}));
        // Full-page rendering retires the remembered label. A non-reader page
        // may itself have painted SHIFT; the erase fallback still follows ink.
        ++d.serial;reader_mode=false;sysmode_refresh_shift_indicator(d);
        check_strokes(d,"SHIFT","");reader_mode=true;
        fail_alloc=true;shifted=true;sysmode_refresh_shift_indicator(d);fail_alloc=false;
        assert(d.current==work && d.previous==history && d.mode==BB_MODE_4BPP);
        assert(allocations.empty());
    }
    assert(largest_allocation<16384);
    printf("reader footer: maximum temporary bitmap %zu bytes\n",largest_allocation);
}
}
int main(){memory_checks();actions::check();actions::navigation_checks();footer::check();puts("PASS: retained pages, MID restore, screenshot cache hit, SHIFT chapter/10-page jumps, OOM/failure, all rotations, real-font footer cleanup");}
