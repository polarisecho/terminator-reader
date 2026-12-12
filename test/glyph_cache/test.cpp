#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "utf8font.h"
#include "vectorfont.h"
#ifdef TEST_BORROW
#include "workbench_cover.h"
#endif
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
// These cache tests exercise the bitmap path in isolation. Real fallback
// rendering is covered by test/vectorfont.
const uint8_t* vectorfont_reader_glyph(uint32_t, int) { return nullptr; }
void vectorfont_close() {}
#ifdef TEST_BORROW
static unsigned vector_measurements = 0, vector_draws = 0;
int vectorfont_glyph_advance(uint32_t, int em) { ++vector_measurements; return em; }
bool vectorfont_draw_glyph(uint32_t, int, int, int, const VectorFontSurface&) {
    ++vector_draws;
    return true;
}
static FILE* test_fopen(const char* path, const char* mode) {
    constexpr char prefix[] = "/sdcard/font/";
    if (!strncmp(path, prefix, sizeof(prefix) - 1))
        return fopen((test_directory + "/" + (path + sizeof(prefix) - 1)).c_str(), mode);
    return fopen(path, mode);
}
#define fopen test_fopen
#endif
#define malloc test_malloc
#define free test_free
#include "font_under_test.inc"
#undef fopen
#undef malloc
#undef free

static void fixture(int id) {
    FontIndexHeader header={0x0300,2,12,4,4};
    GlyphInfo glyphs[2]={{0x4e2d,0,7,2,3,9},{0x56fd,48,6,1,2,8}};
    const uint32_t end=84;
    auto& slot=g_fonts[id];
    slot.index_size=sizeof(header)+sizeof(glyphs)+sizeof(end);
    auto* index=static_cast<uint8_t*>(test_malloc(slot.index_size));
    slot.index=index;
    memcpy(index,&header,sizeof(header));
    memcpy(index+sizeof(header),glyphs,sizeof(glyphs));
    memcpy(index+sizeof(header)+sizeof(glyphs),&end,sizeof(end));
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

static void flash_ascii_checks() {
    const FontIndexHeader header{0x0300, 94, 80, 4, 9};
    std::vector<GlyphInfo> glyphs;
    std::vector<uint8_t> pixels;
    for (uint16_t cp = 0x21; cp <= 0x7e; ++cp) {
        glyphs.push_back({cp, (uint32_t)pixels.size(), 2, 0, 0, uint8_t(cp % 8 + 5)});
        pixels.push_back(0x0f);
    }
    static std::vector<uint8_t> flash_index, flash_pixels;
    flash_pixels = pixels;
    auto index_bytes = [](FontIndexHeader hdr, const std::vector<GlyphInfo>& records,
                          uint32_t end) {
        std::vector<uint8_t> index(sizeof(hdr) + records.size() * sizeof(GlyphInfo) + sizeof(end));
        memcpy(index.data(), &hdr, sizeof(hdr));
        memcpy(index.data() + sizeof(hdr), records.data(), records.size() * sizeof(GlyphInfo));
        memcpy(index.data() + index.size() - sizeof(end), &end, sizeof(end));
        return index;
    };
    flash_index = index_bytes(header, glyphs, pixels.size());
    assert(!utf8font_register_flash_ascii(UTF8FONT_ASCII_80, flash_index.data(), flash_index.size(),
        flash_pixels.data(), flash_pixels.size() - 1));
    assert(utf8font_register_flash_ascii(UTF8FONT_ASCII_80, flash_index.data(), flash_index.size(),
        flash_pixels.data(), flash_pixels.size()));
    assert(utf8font_select_font(UTF8FONT_ASCII_80));
    assert(utf8font_measure_text("A A") == 21 && !utf8font_find_glyph(0x4e2d));
    uint8_t bitmap = 0;
    assert(utf8font_read_glyph('A', &bitmap, 1, nullptr) && bitmap == 0x0f);

    FontIndexHeader sd_header = header;
    ++sd_header.glyph_count;
    glyphs.push_back({0x4e2d, (uint32_t)pixels.size(), 2, 0, 0, 80});
    pixels.push_back(0x00);
    const auto sd_index = index_bytes(sd_header, glyphs, pixels.size());
    const std::string base = test_directory + "/mixed";
    auto write = [](const std::string& path, const std::vector<uint8_t>& data) {
        FILE* file = fopen(path.c_str(), "wb");
        assert(file && fwrite(data.data(), 1, data.size(), file) == data.size());
        assert(fclose(file) == 0);
    };
    write(base + ".fdx", sd_index);
    write(base + ".fnt", pixels);
    assert(utf8font_init((base + ".fdx").c_str(), (base + ".fnt").c_str()));
    assert(utf8font_font_loaded(UTF8FONT_ASCII_80) && g_fonts[UTF8FONT_BODY].ascii);
    assert(utf8font_measure_text(u8"A 中") == 95);
    assert(fseek(g_font_data, 0, SEEK_SET) == 0);
    allocation_calls = 0;
    std::vector<uint8_t> frame(640, 0xff);
    mode = 3;
    utf8font_set_display_rotation(0, 40, 32);
    assert(render(0, frame.data(), 0, 0, 'A') == 6 && frame[0] == 0x0f);
    assert(utf8font_read_glyph('A', &bitmap, 1, nullptr) && bitmap == 0x0f);
    assert(ftell(g_font_data) == 0 && allocation_calls == 0 && g_cache_bytes == 0);

    // Flash stays authoritative when a legacy SD font contains other pixels
    // and a different space advance.
    utf8font_deinit();
    pixels['A' - 0x21] = 0xf0;
    sd_header.space_advance = 12;
    write(base + ".fdx", index_bytes(sd_header, glyphs, pixels.size()));
    write(base + ".fnt", pixels);
    assert(utf8font_init((base + ".fdx").c_str(), (base + ".fnt").c_str()));
    assert(g_fonts[UTF8FONT_BODY].ascii);
    assert(utf8font_read_glyph('A', &bitmap, 1, nullptr) && bitmap == 0x0f);
    assert(utf8font_measure_text("A A") == 21);

    // The footer selects only 72px, even when 60px exists.
    FontIndexHeader footer_header = header;
    footer_header.glyph_height = 60;
    glyphs.pop_back();
    glyphs['A' - 0x21].advance_width = 11;
    static std::vector<uint8_t> footer_index, footer_pixels;
    footer_pixels.assign(flash_pixels.size(), 0x3f);
    footer_index = index_bytes(footer_header, glyphs, footer_pixels.size());
    assert(utf8font_register_flash_ascii(UTF8FONT_ASCII_60, footer_index.data(),
        footer_index.size(), footer_pixels.data(), footer_pixels.size()));
    assert(utf8font_footer_ascii_height() == 0);
    assert(utf8font_footer_height(40) == 40);
    assert(utf8font_measure_footer_text(u8"A中") == 86);
    assert(utf8font_measure_text(u8"A中") == 86);
    utf8font_set_display_rotation(0, 128, 96);
    footer_header.glyph_height = 72;
    glyphs['A' - 0x21].advance_width = 13;
    static std::vector<uint8_t> index72, pixels72;
    pixels72.assign(flash_pixels.size(), 0x4f);
    index72 = index_bytes(footer_header, glyphs, pixels72.size());
    assert(utf8font_register_flash_ascii(UTF8FONT_ASCII_72, index72.data(),
        index72.size(), pixels72.data(), pixels72.size()));
    assert(utf8font_footer_ascii_height() == 72 && utf8font_footer_height(40) == 72);
    assert(utf8font_measure_footer_text(u8"A中") == 93);
    assert(utf8font_measure_footer_text("A\xe4\xb8") == 13);
    frame.assign(128 * 96 / 2, 0xff);
    utf8font_draw_footer_line(u8"A中", 0, 0, 93, 80, frame.data(), 128, 96, false);
    assert(frame[6 * 64] == 0x4f && frame[17 * 64] == 0xff);
    assert((frame[6] & 0x0f) == 0 && (frame[7] >> 4) == 0);
    assert(utf8font_current_font() == UTF8FONT_BODY);
    utf8font_deinit();
    assert(allocations.empty());
    puts("PASS cover glyphs: exact TF size and per-character vector fallback");
}

static void paged_index_checks() {
    const PagedFontHeader header{{0x0400, 34, 80, 4, 20}, 2, 3};
    uint16_t directory[256];
    std::fill(directory, directory + 256, UINT16_MAX);
    directory[0x4e] = 0;
    directory[0xff] = 1;
    FontPage pages[2] = {};
    for (unsigned i = 0; i < 32; ++i) pages[0].present[i / 4] |= 1 << ((i * 2) % 8);
    pages[1].first_glyph = 32;
    pages[1].present[2] = 1;  // U+FF10.
    pages[1].present[6] = 2;  // U+FF31.
    const uint32_t offset = 30 * 3200 + 80 + 240;
    GlyphGroup groups[] = {{0, 0x80000001, 0}, {offset, 1, 2}};
    const GlyphException exceptions[] = {{1, 2, 3}, {5, 6, 7}, {7, 8, 9}};
    uint8_t y_offsets[34] = {};
    y_offsets[31] = 4;
    const std::string base = test_directory + "/paged";
    auto write_index = [&]() {
        FILE* f = fopen((base + ".fdx").c_str(), "wb");
        assert(f);
        for (auto part : {std::make_pair((const void*)&header, sizeof(header)),
                          std::make_pair((const void*)directory, sizeof(directory)),
                          std::make_pair((const void*)pages, sizeof(pages)),
                          std::make_pair((const void*)groups, sizeof(groups)),
                          std::make_pair((const void*)y_offsets, sizeof(y_offsets)),
                          std::make_pair((const void*)exceptions, sizeof(exceptions))})
            assert(fwrite(part.first, 1, part.second, f) == part.second);
        assert(fclose(f) == 0);
    };
    write_index();
    std::vector<uint8_t> pixels(offset + 320 + 3200, 0xff);
    pixels[80] = 0x56;
    pixels[offset + 320] = 0x78;
    FILE* f = fopen((base + ".fnt").c_str(), "wb");
    assert(f && fwrite(pixels.data(), 1, pixels.size(), f) == pixels.size() && fclose(f) == 0);
    auto load = [&]() { return utf8font_init((base + ".fdx").c_str(), (base + ".fnt").c_str()); };
    assert(load());
    GlyphInfo info{};
    assert(utf8font_find_glyph(0x4e00, &info) && info.glyph_width == 1 && info.glyph_offset_width == 2);
    assert(utf8font_find_glyph(0x4e02, &info) && info.data_offset == 80 && info.advance_width == 80);
    assert(utf8font_find_glyph(0x4e3e, &info) && info.data_offset == offset - 240 &&
        info.glyph_width == 5 && info.glyph_offset_height == 4 && info.advance_width == 7);
    assert(utf8font_find_glyph(0xff10, &info) && info.data_offset == offset && info.advance_width == 9);
    assert(!utf8font_find_glyph(0x4e01) && !utf8font_find_glyph(0x20087));
    assert(utf8font_read_glyph(0xff31, pixels.data(), pixels.size(), &info) &&
        info.data_offset == offset + 320 && pixels[0] == 0x78);
    assert(utf8font_read_glyph(0x4e02, pixels.data(), pixels.size(), nullptr) && pixels[0] == 0x56);
    assert(utf8font_measure_text(u8"A一．") == 89);  // Flash ASCII, exceptional Han, missing glyph.
    ++groups[1].data_offset;
    write_index();
    assert(!load());
    utf8font_deinit();
    assert(allocations.empty());
}

static void cover_bitmap_checks() {
    const auto base = test_directory + "/default_font_60";
    const FontIndexHeader header = {0x0300, 1, 60, 4, 20};
    const GlyphInfo glyph = {0x4e2d, 0, 2, 2, 3, 9};
    const uint32_t end = 1;
    FILE* file = fopen((base + ".fdx").c_str(), "wb");
    assert(file && fwrite(&header, sizeof(header), 1, file) == 1);
    assert(fwrite(&glyph, sizeof(glyph), 1, file) == 1 && fwrite(&end, sizeof(end), 1, file) == 1);
    assert(fclose(file) == 0);
    file = fopen((base + ".fnt").c_str(), "wb");
    assert(file && fputc(0x3a, file) == 0x3a && fclose(file) == 0);
    utf8font_prepare_cover_bitmap(60);
    assert(utf8font_font_height(UTF8FONT_COVER) == 60);
    assert(workbench_glyph(60, 0x4e2d, 0, 0, nullptr) == 9);
    assert(vector_measurements == 0 && vector_draws == 0);
    VectorFontSurface surface;
    surface.width = surface.height = 80;
    surface.span = [](void*, int x, int y, int length, uint8_t gray) {
        assert(length == 1 && y == 12);
        assert((x == 3 && gray == 3) || (x == 4 && gray == 10));
    };
    assert(workbench_glyph(60, 0x4e2d, 1, 60, &surface) == 9);
    assert(g_cache_bytes == 1 && vector_measurements == 0 && vector_draws == 0);
    utf8font_prepare_cover_bitmap(58);
    assert(workbench_glyph(58, 0x4e2d, 0, 60, &surface) == 58);
    assert(workbench_glyph(60, 0x20087, 0, 60, &surface) == 60);
    assert(vector_measurements == 2 && vector_draws == 2);
    assert(utf8font_current_font() == UTF8FONT_BODY);
    utf8font_deinit();
    assert(allocations.empty());
}

int main(int argc, char** argv) {
    assert(argc==2); test_directory=argv[1];
    fixture(0); fixture(1); pixel_checks(); lifetime_checks();
    if (TEST_BORROW) {
        flash_ascii_checks();
        paged_index_checks();
        cover_bitmap_checks();
    }
    printf("pixels=%llu\n",(unsigned long long)hash_value);
}
