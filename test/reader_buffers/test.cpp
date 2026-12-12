#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "app_settings.h"
#include "reader_page_buffer.h"
#include "reader_footer_overlay.h"
#include "vectorfont.h"
using std::min; using std::max;
#undef assert
#define assert(c) do { if (!(c)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#c); std::exit(1); } } while(0)
constexpr int BB_MODE_1BPP=1, BB_MODE_4BPP=3, BBEP_BLACK=0, BBEP_WHITE=15;
constexpr int BBEP_SUCCESS=0, CLEAR_FAST=1, CLEAR_EX_FAST=2;
struct {template<class... T> void printf(const char*,T...) {} void println(const char*) {}} Serial;
static std::map<void*,size_t> allocations;
static bool fail_alloc;
static int trims;
static size_t largest_allocation;
static size_t free_psram, trim_recovers;
static void* ps_malloc(size_t bytes) {
    if (fail_alloc) return nullptr;
    void* p=std::malloc(bytes); assert(p); allocations[p]=bytes;
    largest_allocation=max(largest_allocation,bytes); return p;
}
static void test_free(void* p) {
    if (p) { assert(allocations.erase(p)==1); std::free(p); }
}
static void utf8font_trim_glyph_cache() {++trims; free_psram += trim_recovers;}
class FASTEPD {
public:
    int w=80,h=64,rotation=90,mode=BB_MODE_4BPP,update_result=0,updates=0;
    int tracked_footer = 0;
    std::vector<uint8_t> work=std::vector<uint8_t>(w*h/2,0xff), shown;
    int width(){return w;} int height(){return h;} int getRotation(){return rotation;}
    int getMode(){return mode;} void setMode(int m){mode=m;}
    bool enableVisibleTracking(int footer){tracked_footer=footer; return true;}
    uint8_t* currentBuffer(){return work.data();}
    void fillScreen(int c){std::fill(work.begin(),work.end(),uint8_t(c*17));}
    int prepareFastUpdate(){return 0;}
    int fullUpdate(int,bool){++updates;shown=work;return update_result;}
    void einkPower(int on){assert(on==0);}
    void backupPlane(){}
    void servicePower(){}
};
#define free test_free
#include "page_buffer.inc"
#undef free
#include "screenshot_pixel.inc"

static ReaderPageBuffer g_current_frame;
static bool g_keep_current_frame;
static FASTEPD* g_frame_display;
static bool g_reading_screen;
static constexpr int MALLOC_CAP_SPIRAM = 1;
static size_t heap_caps_get_free_size(int) { return free_psram; }
static size_t heap_caps_get_largest_free_block(int) { return free_psram; }
static bool reader_txt_has_vector_styles() { return true; }
VectorFontMemory vectorfont_memory() { return {}; }
#include "current_frame_policy.inc"

static void vector_memory_priority_checks() {
    FASTEPD display;
    g_frame_display = &display;
    const size_t frame = display.work.size();
    const size_t need = frame + 2 * 1024 * 1024;
    free_psram = need - 100;
    trim_recovers = 99;
    const int previous_trims = trims;
    const auto next_frame = display.work;
    reader_document_set_reading_screen(true);
    assert(trims == previous_trims + 1 && !g_keep_current_frame && allocations.empty());
    assert(display.work == next_frame && display.tracked_footer == 0);
    trim_recovers = 100;
    free_psram = need - 100;
    reader_document_set_reading_screen(true);
    assert(g_keep_current_frame && allocations.size() == 1 &&
           display.tracked_footer == READER_VISIBLE_FOOTER_PX);
    assert(g_current_frame.capture(display, 2));
    const auto* retained = g_current_frame.get(display, 2);
    assert(retained);
    reader_document_set_reading_screen(false);
    assert(display.tracked_footer == 0 && g_keep_current_frame &&
           g_current_frame.get(display, 2) == retained);
    reader_document_set_reading_screen(true);
    assert(display.tracked_footer == READER_VISIBLE_FOOTER_PX &&
           g_current_frame.get(display, 2) == retained);
    assert(reader_document_release_current_frame() && !reader_document_release_current_frame());
    assert(allocations.empty() && display.work == next_frame && display.tracked_footer == 0);
    g_frame_display = nullptr;
    g_reading_screen = false;
    trim_recovers = 0;
}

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
static bool g_shift=false,g_footer_alternate_phase=false,g_skip_pre_render_once=false,pending=false;
static ReaderFooterCenterMode footer_mode = READER_FOOTER_CENTER_BOOK_PAGES;
static bool footer_percent = false;
static std::vector<int> toc_pages;
static bool g_txt_file=true,g_page_offsets=true;
static uint32_t g_last_turn_ms;
static int renders,pre_renders,saves;
static bool g_pre_abort=false,g_in_pre_render=false,save_result=true;
static bool g_pre_render_cancelled=false;
static uint32_t g_pre_power_service_ms=0,now=100;
static uint8_t keys=0x0f;
static uint8_t g_btn_prev=0x0f,synced_buttons=0x0f;
static bool screenshot_finished=false;
enum InterruptPhase { NO_INTERRUPT, DURING_BODY, AFTER_BODY };
static InterruptPhase interrupt_phase=NO_INTERRUPT;
static int external_page=-1;
static std::vector<uint8_t> exported;
constexpr int TXT_SET_RETURN=2;
constexpr int UTF8FONT_BODY=0;
static uint32_t millis(){return now;}
static void delay(unsigned ms){now+=ms;}
static void power_request_light_sleep(){}
static void utf8font_select_font(int){}
static void loading_ui_begin(){} static void loading_ui_end(){} static void loading_ui_take_shown(){}
static void t2_btn_capture_begin(){} static void t2_btn_capture_end(){}
static void t2_btn_capture_poll(){} static void t2_btn_capture_record_current(){}
static uint8_t t2_btnReadAll(){return keys;}
static void sysmode_sync_button_state(uint8_t state){synced_buttons=state;}
static bool t2_btn_capture_pending(){return pending;}
static bool app_is_shift(){return g_shift;}
static bool is_external_page(int p){return p==external_page;}
static bool pre_render_should_abort();
static void format_footer_center(char*, size_t, bool);
static void render_page_content(int p){
    if(g_in_pre_render){
        ++pre_renders;
        if(interrupt_phase==DURING_BODY)g_pre_abort=true;
        if(pre_render_should_abort())return;
    }else ++renders;
    std::fill(display.work.begin(),display.work.end(),uint8_t(p+10));
    if (footer_mode == READER_FOOTER_CENTER_ALTERNATE) {
        char label[32] = {};
        format_footer_center(label, sizeof(label), g_footer_alternate_phase);
        memcpy(display.work.data(), label, sizeof(label));
        if (!g_in_pre_render) g_footer_alternate_phase = !g_footer_alternate_phase;
    }
    // Model an interrupt arriving during footer drawing, after the renderer's
    // last cancellation hook. The page is complete at this point.
    if(g_in_pre_render && interrupt_phase==AFTER_BODY)g_pre_abort=true;
}
static void reader_txt_invalidate_pre_render(){g_pre_rendered_page=-1;}
static bool reader_document_is_open(){return true;}
static void reader_document_capture_current_frame(){buffer.capture(display,g_cur_page);}
static const uint8_t* reader_document_current_frame(){return buffer.get(display,g_cur_page);}
static bool reader_document_restore_current_frame(){return buffer.restore(display,g_cur_page);}
static int reader_document_current_page(){return g_cur_page;}
static const char* reader_document_title(){return "book";}
static void reader_document_render_screenshot(){render_page_content(g_cur_page);}
static void reader_txt_pre_render();
static void reader_document_pre_render(){
    assert(screenshot_finished && g_btn_prev==keys && synced_buttons==keys);
    screenshot_finished=false;
    reader_txt_pre_render();
}
static void reader_document_save_progress(){}
static void reset_view_state(){}
static void refresh_full(){display.setMode(BB_MODE_1BPP);display.fillScreen(0);}
static void sysmode_show_reader_action_indicator(FASTEPD&,const char*){}
static void sysmode_refresh_shift_indicator(FASTEPD&){++indicators;}
static void turn_page(int);
static void reader_txt_move_pages(int);
static int reader_document_total_pages(){return g_total_pages;}
static ReaderFooterCenterMode app_settings_footer_center_mode(){return footer_mode;}
static int reader_document_toc_count(){return static_cast<int>(toc_pages.size());}
static int reader_document_toc_page(int index){return toc_pages[index];}
static int reader_document_chapter_count(){return chapters;}
static void reader_document_move_pages(int delta){reader_txt_move_pages(delta);}
static bool reader_document_move_chapters(int delta){
    assert(g_shift);
    const int target=max(0,min(chapters-1,g_cur_page/12+delta))*12;
    if(target==g_cur_page)return false;
    g_skip_pre_render_once=true;g_pre_rendered_page=-1;turn_page(target);return true;
}
static bool page_screenshot_save(FASTEPD&,const uint8_t* frame,const char*,int,char*,unsigned){
    ++saves; exported.assign(frame,frame+display.work.size());
    screenshot_finished=true;return save_result;
}
#include "reader_actions.inc"
static void footer_page_label_checks() {
    toc_pages = {0, 12, 24};
    g_cur_page = 12;
    char label[32];
    format_footer_center(label, sizeof(label), false);
    assert(!strcmp(label, "13 / 48 B"));
    footer_percent = true;
    format_footer_center(label, sizeof(label), false);
    assert(!strcmp(label, "25% B"));
    footer_percent = false;
    footer_mode = READER_FOOTER_CENTER_CHAPTER_PAGES;
    format_footer_center(label, sizeof(label), true);
    assert(!strcmp(label, "1 / 12 C"));
    toc_pages.clear();
    format_footer_center(label, sizeof(label), false);
    assert(!strcmp(label, "13 / 48 C"));

    toc_pages = {0, 12, 13, 24};
    footer_percent = true;
    format_footer_center(label, sizeof(label), false);
    assert(!strcmp(label, "100% C"));

    toc_pages = {0, 12, 24};
    footer_mode = READER_FOOTER_CENTER_ALTERNATE;
    for (const bool percent : {false, true}) {
        footer_percent = percent;
        g_footer_alternate_phase = false;
        g_pre_rendered_page = -1;
        g_shift = pending = g_skip_pre_render_once = false;
        turn_page(12);
        assert(!strcmp(reinterpret_cast<const char*>(display.shown.data()), percent ? "0% C" : "1 / 12 C"));
        assert(g_pre_rendered_page == 13);
        const int before = renders;
        turn_page(13);
        assert(renders == before);
        assert(!strcmp(reinterpret_cast<const char*>(display.shown.data()), percent ? "27% B" : "14 / 48 B"));
        assert(g_pre_rendered_page == 14);
        turn_page(14);
        assert(renders == before);
        assert(!strcmp(reinterpret_cast<const char*>(display.shown.data()), percent ? "18% C" : "3 / 12 C"));
    }
    footer_percent = false;
    footer_mode = READER_FOOTER_CENTER_BOOK_PAGES;
    buffer.release();
}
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
    // OOM renders the screenshot first, then rebuilds the overwritten future.
    buffer.release();fail_alloc=true;g_shift=true;const int pre=pre_renders;
    save_reader_screenshot();assert(renders==before+1 && pre_renders==pre+1 && exported[0]==16);
    assert(g_pre_rendered_page==7 && display.work[0]==17);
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
static void screenshot_sequence_checks() {
    // Exercise the production pre-render routine, not a stub that always
    // creates a future frame. Each NEXT is a separate, ordinary page turn.
    for(int cache_case=0;cache_case<3;++cache_case)for(bool success:{true,false}){
        pending=false;g_shift=false;g_skip_pre_render_once=false;
        g_pre_rendered_page=-1;save_result=success;
        turn_page(4);
        assert(g_pre_rendered_page==5 && buffer.get(display,4)[0]==14);
        if(cache_case==1)reader_txt_invalidate_pre_render();
        if(cache_case==2){buffer.release();fail_alloc=true;}
        const int pre=pre_renders;
        g_shift=true;save_reader_screenshot();
        assert(!g_shift && !g_skip_pre_render_once && exported[0]==14);
        const int after_save=pre+(cache_case==0?0:1);
        assert(pre_renders==after_save);
        assert(g_pre_rendered_page==5 && display.work[0]==15);
        int draws=renders;
        reader_txt_next_page();
        assert(g_cur_page==5 && display.shown[0]==15);
        assert(renders==draws);
        assert(pre_renders==after_save+1 && g_pre_rendered_page==6 && display.work[0]==16);
        draws=renders;
        reader_txt_next_page();
        assert(g_cur_page==6 && display.shown[0]==16 && renders==draws);
        assert(pre_renders==after_save+2 && g_pre_rendered_page==7 && display.work[0]==17);
        fail_alloc=false;buffer.release();
    }
    save_result=true;
    puts("PASS: screenshot -> NEXT -> NEXT with preserved/invalidated/OOM cache, save success/failure");
}
static void screenshot_interrupted_pre_render_checks() {
    for(bool success:{true,false}){
        pending=false;g_shift=false;g_skip_pre_render_once=false;
        g_pre_rendered_page=-1;save_result=success;
        // Enter a page, then interrupt its unfinished pre-render with MID.
        interrupt_phase=DURING_BODY;keys=0x0d;
        turn_page(4);
        assert(g_cur_page==4 && g_pre_rendered_page==-1 && g_pre_render_cancelled);
        assert(buffer.get(display,4)[0]==14);
        interrupt_phase=NO_INTERRUPT;keys=0x0f;g_shift=true;
        g_btn_prev=synced_buttons=0x0d;
        const int pre=pre_renders,draws=renders;
        save_reader_screenshot();
        assert(exported[0]==14 && g_cur_page==4 && buffer.get(display,4)[0]==14);
        assert(!g_shift && !g_pre_render_cancelled && renders==draws);
        assert(pre_renders==pre+1 && g_pre_rendered_page==5 && display.work[0]==15);
        reader_txt_next_page();
        assert(g_cur_page==5 && renders==draws && display.shown[0]==15);
        assert(g_pre_rendered_page==6 && pre_renders==pre+2);
        buffer.release();
    }
    save_result=true;
    puts("PASS: screenshot after interrupted pre-render rebuilds future before NEXT, including failed save");
}
static void pre_render_interrupt_checks() {
    pending=false;g_shift=false;g_skip_pre_render_once=false;
    keys=0x0f;g_pre_rendered_page=-1;
    turn_page(4);g_shift=true;save_reader_screenshot();
    // No button press or queued input: a shared expander interrupt arrives
    // late while pre-rendering page 6 after the screenshot's first NEXT.
    interrupt_phase=AFTER_BODY;
    reader_txt_next_page();
    assert(g_cur_page==5 && display.shown[0]==15);
    assert(g_pre_rendered_page==6 && display.work[0]==16);
    interrupt_phase=NO_INTERRUPT;
    const int draws=renders;
    reader_txt_next_page();
    assert(g_cur_page==6 && renders==draws && g_pre_rendered_page==7);
    // A real button still cancels partial rendering. Releasing it and retrying
    // must reset the cancellation state and produce a usable frame.
    interrupt_phase=DURING_BODY;keys=0x0e;
    pre_render_next_page();assert(g_pre_rendered_page==-1);
    interrupt_phase=NO_INTERRUPT;keys=0x0f;
    reader_txt_pre_render();assert(g_pre_rendered_page==7);
    // A non-button interrupt encountered inside the body is ignored too.
    interrupt_phase=DURING_BODY;
    pre_render_next_page();assert(g_pre_rendered_page==7);
    interrupt_phase=NO_INTERRUPT;
    // Last/external pages intentionally have no future text frame.
    external_page=7;pre_render_next_page();assert(g_pre_rendered_page==-1);
    external_page=-1;g_cur_page=g_total_pages-1;
    pre_render_next_page();assert(g_pre_rendered_page==-1);
    buffer.release();assert(allocations.empty());
    puts("PASS: completed pre-render survives late IRQ; real cancellation and retry, last/external page exclusions");
}
}

uint8_t app_settings_value(ReaderSetting setting) {
    assert(setting == ReaderSetting::FooterCenterFormat);
    return actions::footer_percent;
}

namespace footer {
static int utf8font_footer_ascii_height() { return 0; }
static int utf8font_footer_height(int line_height) { return line_height; }
struct FontPixels {int size;const char* text;int advance;std::vector<std::pair<int,int>> points;};
#include "font_pixels.inc"
static int font_size;
static bool shifted=true;
struct FontIndexHeader{int glyph_height;} header;
static const FontIndexHeader* utf8font_header(){header.glyph_height=font_size;return &header;}
static const FontPixels& glyphs(const char* text){for(const auto& f:fixtures)if(f.size==font_size && strcmp(f.text,text)==0)return f;std::abort();}
static int utf8font_measure_footer_text(const char* text){return text[0] ? glyphs(text).advance : 0;}
static bool app_is_shift(){return shifted;}
static bool reader_mode=true;
static void sysmode_alarm_dismiss(){}
static bool app_is_reader_mode(){return reader_mode;}
static uint8_t utf8_char_length(uint8_t c){return c<128?1:(c<224?2:3);}
static uint16_t decode_utf8_to_codepoint(const char* p,uint8_t n){
    if(n==1)return uint8_t(*p);
    if(n==2)return ((uint8_t(p[0])&31)<<6)|(uint8_t(p[1])&63);
    return ((uint8_t(p[0])&15)<<12)|((uint8_t(p[1])&63)<<6)|(uint8_t(p[2])&63);
}
static uint8_t utf8font_draw_footer_glyph(uint16_t cp,int x,int y,int,void(*pixel)(int,int,uint8_t)){
    char text[4]={};
    if(cp<128)text[0]=char(cp);
    else if(cp<2048){text[0]=char(192|(cp>>6));text[1]=char(128|(cp&63));}
    else {text[0]=char(224|(cp>>12));text[1]=char(128|((cp>>6)&63));text[2]=char(128|(cp&63));}
for(auto p:glyphs(text).points)pixel(x+p.first,y+p.second,0);
    return glyphs(text).advance;
}
struct FASTEPD {
    int w=2070,h=2760,rot=90,mode=BB_MODE_4BPP;
    uint32_t serial=1;
    std::vector<uint8_t> current,previous,visible,driven;
    FASTEPD(int width,int height):w(width),h(height),current(w*h,1),previous(w*h,1),visible(w*h,1),driven(w*h,0){}
    bool copyVisibleRegion(uint8_t* pixels, int left, int top, int width, int height) {
        const int pitch = (width + 7) / 8;
        memset(pixels, 0xff, (size_t)pitch * height);
        for (int row=0; row<height; ++row) for (int col=0; col<width; ++col) {
            const int nx=left+col, ny=top+row;
            int x=nx, y=ny;
            if(rot==90){x=w-1-ny;y=nx;}
            else if(rot==180){x=w-1-nx;y=h-1-ny;}
            else if(rot==270){x=ny;y=h-1-nx;}
            if(y < h-READER_VISIBLE_FOOTER_PX || y >= h || x < 0 || x >= w) return false;
            if(!visible[y*w+x]) pixels[row*pitch+col/8]&=~(0x80>>(col&7));
        }
        return true;
    }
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
static void alarm_check(){
    font_size=80;
    for(int rot:{0,90,180,270}){
        FASTEPD d(1404,1872);d.rot=rot;
        const auto work=d.current, history=d.previous;
        assert(reader_alarm_footer_overlay(d,"4.1V","闹钟：07:05","07:06",true));
        std::vector<uint8_t> expected(d.w*d.h,1);
        std::fill(expected.begin()+(d.h-102)*d.w,expected.end(),0);
        const char* labels[]={"4.1V","闹钟：07:05","07:06","SHIFT"};
        const int positions[]={5,(d.w-glyphs(labels[1]).advance)/2,d.w-glyphs(labels[2]).advance-5,d.w*3/4-glyphs("SHIFT").advance/2};
        for(int i=0;i<4;++i)for(auto point:glyphs(labels[i]).points){
            int x=positions[i]+point.first,y=d.h-102+point.second;
            if(x>=0&&x<d.w&&y<d.h)expected[y*d.w+x]=1;
        }
        assert(d.visible==expected&&d.current==work&&d.previous==history);
        fail_alloc=true;assert(!reader_alarm_footer_overlay(d,"4.1V","闹钟：07:05","07:06",false));fail_alloc=false;
        assert(reader_alarm_footer_restore(d));
        assert(std::all_of(d.visible.begin(),d.visible.end(),[](uint8_t p){return p==1;}));
        assert(d.current==work&&d.previous==history);
        assert(allocations.empty());
    }
    puts("alarm footer: Chinese white-on-black, all rotations, body/frame preservation and OOM passed");
}
}
int main(){memory_checks();vector_memory_priority_checks();actions::check();actions::navigation_checks();actions::screenshot_sequence_checks();actions::screenshot_interrupted_pre_render_checks();actions::pre_render_interrupt_checks();actions::footer_page_label_checks();footer::check();footer::alarm_check();puts("PASS: retained pages, vector memory priority, screenshot cache, SHIFT navigation, OOM/failure and footer cleanup");}
