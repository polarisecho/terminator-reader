#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "utf8font.h"
#undef assert
#define assert(condition) do { if (!(condition)) { \
    fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#condition); std::exit(1); } } while (0)
using std::min;
using std::max;
static std::map<void*,size_t> allocations;
static size_t allocation_calls;
static int fail_after=-1;
static std::string test_directory;
static void* test_malloc(size_t bytes) {
    ++allocation_calls;
    if (fail_after==0) return nullptr;
    if (fail_after>0) --fail_after;
    void* p=std::malloc(bytes); assert(p); allocations[p]=bytes; return p;
}
static void test_free(void* p) {
    if (!p) return;
    assert(allocations.erase(p)==1); std::free(p);
}
static void* ps_malloc(size_t bytes) { return test_malloc(bytes); }
struct { template<class... T> void printf(const char*,T...) {} void println(const char*) {} } Serial;
constexpr int BBEP_SUCCESS=0;
class FASTEPD { public: int loadBMP(uint8_t*,int,int,int,int) { return BBEP_SUCCESS; } };
#define malloc test_malloc
#define free test_free
#include "font_under_test.inc"
#undef malloc
#undef free

static void fixture(int id) {
    FontIndexHeader header={0x0300,2,12,4,4};
    GlyphInfo glyphs[2]={{0x4e2d,0,7,2,3,9},{0x56fd,48,6,1,2,8}};
    const uint32_t end=84;
    auto& slot=g_fonts[id];
    slot.index_size=sizeof(header)+sizeof(glyphs)+sizeof(end);
    slot.index=static_cast<uint8_t*>(test_malloc(slot.index_size));
    memcpy(slot.index,&header,sizeof(header));
    memcpy(slot.index+sizeof(header),glyphs,sizeof(glyphs));
    memcpy(slot.index+sizeof(header)+sizeof(glyphs),&end,sizeof(end));
    slot.data=fopen((test_directory+"/font"+std::to_string(id)+".fnt").c_str(),"w+b"); assert(slot.data);
    std::vector<uint8_t> data(end);
    for(size_t i=0;i<data.size();++i) data[i]=uint8_t(i*37+id*113);
    // Trailing blank rows and odd-width padding exercise glyph_render_rows.
    memset(data.data()+40,0xff,8);
    assert(fwrite(data.data(),1,data.size(),slot.data)==data.size()); fflush(slot.data);
}
static int mode=3;
static int get_mode() { return mode; }
static uint64_t hash_value=1469598103934665603ULL;
static uint8_t render(int kind, uint8_t* pixels, int x=1, int y=2, uint16_t cp=0x4e2d) {
    if(kind==0) return utf8font_draw_glyph_4bpp(cp,x,y,pixels,40,32);
    if(kind==1) return utf8font_draw_glyph_buf_blended(cp,x,y,pixels,40,32);
    if(kind==2) return utf8font_draw_glyph_1bpp(cp,x,y,pixels,40,32);
    return utf8font_draw_glyph_inverted_buf(cp,x,y,pixels,40,32);
}
static void pixel_checks() {
    utf8font_set_mode_callback(get_mode);
    for(int id : {0,1}) for(int angle : {0,90,180,270}) for(int kind=0;kind<5;++kind)
      for(int x : {-3,1,35}) for(int y : {-2,2,28}) {
        assert(utf8font_select_font(id)); mode=(kind==2 || kind==4)?1:3;
        utf8font_set_display_rotation(angle,angle%180?32:40,angle%180?40:32);
        const size_t size=40*32/(mode==1?8:2);
        std::vector<uint8_t> storage(size+64,0xa5);
        auto pixels=storage.data()+32;
        for(size_t i=0;i<size;++i) pixels[i]=uint8_t(i*13+11);
        assert(render(kind,pixels,x,y)==9);
        for(size_t i=0;i<32;++i) assert(storage[i]==0xa5 && storage[32+size+i]==0xa5);
        for(size_t i=0;i<size;++i) { hash_value^=pixels[i]; hash_value*=1099511628211ULL; }
      }
}
static void lifetime_checks() {
    utf8font_select_font(0); mode=3; utf8font_set_display_rotation(0,40,32);
    for(int kind=0;kind<5;++kind) {
        mode=(kind==2 || kind==4)?1:3;
        utf8font_trim_glyph_cache(); const size_t indices=allocations.size();
        std::vector<uint8_t> pixels(40*32/2,0xff);
        allocation_calls=0;
        assert(render(kind,pixels.data())==9);
        const auto expected=pixels;
        assert(g_cache_bytes==48);
        if(TEST_BORROW) assert(allocation_calls==2); // bitmap + node, no duplicate
        for(int n=0;n<20;++n) {
            std::fill(pixels.begin(),pixels.end(),0xff); allocation_calls=0;
            if(TEST_BORROW) fail_after=0; // hits must work without allocatable heap
            assert(render(kind,pixels.data())==9 && pixels==expected);
            if(TEST_BORROW) assert(allocation_calls==0);
            fail_after=-1;
        }
        utf8font_trim_glyph_cache(); assert(allocations.size()==indices);
        if(TEST_BORROW) {
            std::fill(pixels.begin(),pixels.end(),0xff); fail_after=1;
            assert(render(kind,pixels.data())==9 && pixels==expected); // node OOM
            fail_after=-1; assert(allocations.size()==indices && !g_cache_bytes);
            fail_after=0; assert(render(kind,pixels.data())==0); fail_after=-1;
            assert(allocations.size()==indices);
        }
    }
    // A short data file must not publish a partially decoded glyph.
    utf8font_trim_glyph_cache(); FILE* real=g_font_data;
    g_font_data=fopen((test_directory+"/empty.fnt").c_str(),"w+b"); assert(g_font_data);
    std::vector<uint8_t> pixels(640,0xff); const size_t before=allocations.size();
    mode=3; assert(render(0,pixels.data())==0);
    assert(allocations.size()==before && !g_cache_bytes);
    fclose(g_font_data); g_font_data=real;
    uint8_t copy[48]; assert(!utf8font_read_glyph(0x4e2d,nullptr,48,nullptr));
    assert(!utf8font_read_glyph(0x4e2d,copy,47,nullptr));
    assert(utf8font_read_glyph(0x4e2d,copy,sizeof(copy),nullptr));
    // Eviction leaves the newest borrowed entry alive and the budget bounded.
    for(int i=0;i<20;++i) {
        auto data=static_cast<uint8_t*>(test_malloc(60000)); memset(data,i,60000);
        assert(glyph_cache_put(uint16_t(0x6000+i),data,60000));
        uint16_t size=0; assert(glyph_cache_get(uint16_t(0x6000+i),&size)==data && size==60000);
        assert(g_cache_bytes<=GLYPH_CACHE_MAX_BYTES);
    }
    utf8font_deinit(); assert(allocations.empty());
}
int main(int argc, char** argv) {
    assert(argc==2); test_directory=argv[1];
    fixture(0); fixture(1); pixel_checks(); lifetime_checks();
    printf("pixels=%llu\n",(unsigned long long)hash_value);
}
