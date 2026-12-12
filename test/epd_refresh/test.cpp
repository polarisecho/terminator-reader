#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "FastEPD.h"
using std::min; using std::max;

struct Allocation { void* raw; size_t size; };
static std::map<void*, Allocation> allocations;
static int fail_after = -1;
static void check_guards() {
    for (const auto& entry : allocations) {
        auto p = static_cast<uint8_t*>(entry.first);
        for (int i = 1; i <= 32; ++i) assert(p[-i] == 0xa5);
        for (int i = 0; i < 32; ++i) assert(p[entry.second.size + i] == 0xa5);
    }
}
static void* checked_malloc(size_t size) {
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    void* raw = std::malloc(size + 96);
    assert(raw);
    auto p = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 47) & ~uintptr_t(15));
    memset(p - 32, 0xa5, size + 64);
    memset(p, 0xcd, size);
    allocations[p] = {raw, size};
    return p;
}
static void checked_free(void* p) {
    if (!p) return;
    check_guards();
    auto found = allocations.find(p);
    assert(found != allocations.end());
    std::free(found->second.raw);
    allocations.erase(found);
}
constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_DMA = 2, MALLOC_CAP_INTERNAL = 4;
static void* heap_caps_aligned_alloc(size_t align, size_t size, int) {
    assert(align == 16);
    return checked_malloc(size);
}
static void* heap_caps_malloc(size_t size, int) { return checked_malloc(size); }

using gpio_num_t = int;
using esp_err_t = int;
constexpr int ESP_OK = 0;
extern volatile bool dma_is_done;
static uint32_t now_us;
static bool stalled;
static int fail_tx = -1, submissions, power_calls;
static const uint8_t* pending;
static uint32_t pending_due;
static std::vector<uint8_t> pending_bytes;
static std::vector<std::vector<std::vector<uint8_t>>> frames;
static int scan_row;
static int neutral_transfers, skipped_rows;
static void finish_skipped_row() {
    if (frames.empty() || frames.back().size() != static_cast<size_t>(scan_row)) return;
    // No CL transaction: the source latch/register must BOTH already contain
    // neutral data. Simulate their retained output, not a fabricated blank.
    assert(neutral_transfers >= 2);
    assert(std::all_of(pending_bytes.begin(), pending_bytes.end(), [](uint8_t b){return b == 0;}));
    frames.back().push_back(pending_bytes);
    ++skipped_rows;
}
static uint32_t micros() { return now_us; }
static uint32_t millis() { return now_us / 1000; }
static void finish_dma() {
    assert(pending);
    // Detect writes to an in-flight payload OR its trailing padding bytes.
    assert(std::equal(pending_bytes.begin(), pending_bytes.end(), pending));
    assert(frames.back().size() == static_cast<size_t>(scan_row));
    frames.back().push_back(pending_bytes);
    neutral_transfers = std::all_of(pending_bytes.begin(), pending_bytes.end(),
        [](uint8_t b){return b == 0;}) ? neutral_transfers + 1 : 0;
    pending = nullptr;
    dma_is_done = true;
}
static void delayMicroseconds(uint32_t amount) {
    now_us += amount;
    if (pending && !stalled && static_cast<int32_t>(now_us - pending_due) >= 0)
        finish_dma();
}
static void gpio_set_level(gpio_num_t, int) {}
static int esp_lcd_panel_io_tx_color(int, int command, const void* data, size_t bytes) {
    assert(command == -1 && !pending);
    if (submissions++ == fail_tx) return -1;
    pending = static_cast<const uint8_t*>(data);
    assert((reinterpret_cast<uintptr_t>(pending) & 15) == 0);
    pending_bytes.assign(pending, pending + bytes);
    pending_due = now_us + 20;
    return ESP_OK;
}
static void bbepRowControl(FASTEPDSTATE*, int mode) {
    assert(!pending);
    finish_skipped_row();
    if (mode == ROW_START) { frames.emplace_back(); scan_row = 0; neutral_transfers = 0; }
    else if (mode == ROW_STEP) ++scan_row;
}
static int fake_power(void* arg, int on) {
    ++power_calls;
    static_cast<FASTEPDSTATE*>(arg)->pwr_on = on;
    return BBEP_SUCCESS;
}
static int bbepEinkPower(FASTEPDSTATE* state, int on) {
    return fake_power(state, on);
}

#include "refresh_under_test.inc"

static void reset_io() {
    assert(!pending);
    frames.clear();
    submissions = power_calls = 0;
    neutral_transfers = skipped_rows = 0;
    fail_tx = -1;
    stalled = false;
    dma_is_done = true;
}
static FASTEPDSTATE make_state(int width, int flags, int height = 7) {
    FASTEPDSTATE s = {};
    s.iPanelType = BB_PANEL_TERMINATOR_2_0;
    s.mode = BB_MODE_1BPP;
    s.panelDef.iLinePadding = 16;
    s.panelDef.pGrayMatrix = u8ED115OC1Matrix;
    s.panelDef.iMatrixSize = sizeof(u8ED115OC1Matrix);
    if (width == 1872) {
        s.panelDef.pGrayMatrix = u8TenPointThreeMatrix;
        s.panelDef.iMatrixSize = sizeof(u8TenPointThreeMatrix);
    }
    s.pfnEinkPower = fake_power;
    s.iPartialPasses = 4;
    s.iFullPasses = 5;
    assert(bbepSetPanelSize(&s, width, height, flags, -1000) == BBEP_SUCCESS);
    s.pVisibleBW = static_cast<uint8_t*>(checked_malloc(width / 8 * height));
    s.visiblePitch = width / 8;
    s.visibleHeight = height;
    s.visibleKnownRightByte = width / 8;
    s.visibleKnownBottom = height;
    memset(s.pVisibleBW, 0x69, width / 8 * height);
    return s;
}
static void release(FASTEPDSTATE& s) {
    assert(!pending);
    checked_free(s.pCurrent);
    checked_free(s.dma_buf); checked_free(s.pVisibleBW);
    checked_free(pGrayLower); checked_free(pGrayUpper);
    pGrayLower = pGrayUpper = nullptr;
    s = {};
    assert(allocations.empty());
}
static int mono(const uint8_t* data, int pitch, int x, int y) {
    return (data[y * pitch + x / 8] >> (7 - x % 8)) & 1;
}
static int gray(const uint8_t* data, int pitch, int x, int y) {
    return (data[y * pitch + x / 2] >> (x % 2 ? 0 : 4)) & 15;
}
static int code(const std::vector<uint8_t>& row, int x) {
    return (row[x / 4] >> (6 - (x % 4) * 2)) & 3;
}
static void fill_pattern(FASTEPDSTATE& s) {
    for (int i = 0; i < s.native_width * s.native_height / 2; ++i)
        s.pCurrent[i] = static_cast<uint8_t>(i * 37 + i / 13);
}
static void partial_checks(int width, int flags) {
    auto s = make_state(width, flags);
    const int pitch = width / 8, height = s.native_height;
    const int spans[][2] = {{0,0},{0,1},{1,1},{1,2},{2,4},{5,5},{6,6},{0,6}};
    for (auto& span : spans) {
        reset_io(); fill_pattern(s);
        std::vector<uint8_t> old(s.pPrevious, s.pPrevious + pitch * height);
        std::vector<uint8_t> visible(s.pVisibleBW, s.pVisibleBW + pitch * height);
        assert(bbepPartialUpdate(&s, false, span[0], span[1]) == BBEP_SUCCESS);
        assert(frames.size() == 5);
        for (int pass = 0; pass < 5; ++pass) {
            assert(frames[pass].size() == static_cast<size_t>(height));
            for (int y = 0; y < height; ++y) {
                const int sy = flags & BB_PANEL_FLAG_MIRROR_Y ? height - 1 - y : y;
                for (int x = 0; x < width; ++x) {
                    const int sx = flags & BB_PANEL_FLAG_MIRROR_X ? width - 1 - x : x;
                    int expected = 0;
                    if (pass < 4 && sy >= span[0] && sy <= span[1]) {
                        int before = mono(old.data(), pitch, sx, sy);
                        int after = mono(s.pCurrent, pitch, sx, sy);
                        if (before != after) expected = after ? 2 : 1;
                    }
                    assert(code(frames[pass][y], x) == expected);
                }
                for (size_t b = width / 4; b < frames[pass][y].size(); ++b)
                    assert(frames[pass][y][b] == 0);
            }
        }
        for (int y = 0; y < height; ++y) for (int b = 0; b < pitch; ++b) {
            int i = y * pitch + b;
            bool changed_row = y >= span[0] && y <= span[1];
            assert(s.pPrevious[i] == (changed_row ? s.pCurrent[i] : old[i]));
            uint8_t changed = changed_row ? s.pCurrent[i] ^ old[i] : 0;
            assert(s.pVisibleBW[i] == ((visible[i] & uint8_t(~changed)) | (s.pCurrent[i] & changed)));
        }
        check_guards();
    }
    release(s);
}
static void region_checks(int width, int flags) {
    auto s = make_state(width, flags);
    s.mode = BB_MODE_4BPP;
    fill_pattern(s);
    const int pitch = width / 8, height = s.native_height;
    const std::vector<uint8_t> work(s.pCurrent, s.pCurrent + width * height / 2);
    // Include unaligned endpoints, single pixels, the final row/byte and
    // full-width overlays. No other pixel or framebuffer byte may change.
    for (const auto& rect : {BB_RECT{0,0,1,1}, BB_RECT{3,1,width-5,3},
                             BB_RECT{width-1,height-1,1,1}, BB_RECT{0,0,width,height}}) {
        for (bool masked : {false, true}) {
        const int stride = (rect.w + 7) / 8;
        std::vector<uint8_t> active(stride * rect.h);
        for (size_t i=0;i<active.size();++i) active[i]=uint8_t(i*59+0x81);
        const uint8_t* mask = masked ? active.data() : nullptr;
        std::vector<uint8_t> pixels(stride * rect.h);
        for (size_t i=0;i<pixels.size();++i) pixels[i]=uint8_t(i*37+83);
        const auto original_pixels = pixels;
        const std::vector<uint8_t> visible(s.pVisibleBW,s.pVisibleBW+pitch*height);
        reset_io();
        assert(bbepPartialUpdateRegion(&s,pixels.data(),rect.x,rect.y,rect.w,rect.h,false,mask)==BBEP_SUCCESS);
        assert(frames.size()==5 && s.mode==BB_MODE_4BPP);
        assert(std::equal(work.begin(),work.end(),s.pCurrent) && pixels==original_pixels);
        for (int pass=0;pass<5;++pass) for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
            const int sx=flags&BB_PANEL_FLAG_MIRROR_X ? width-1-x : x;
            const int sy=flags&BB_PANEL_FLAG_MIRROR_Y ? height-1-y : y;
            const bool in=sx>=rect.x && sx<rect.x+rect.w && sy>=rect.y && sy<rect.y+rect.h;
            const bool driven=in && (!mask || mono(mask,stride,sx-rect.x,sy-rect.y));
            const int pixel=driven ? mono(pixels.data(),stride,sx-rect.x,sy-rect.y) : mono(visible.data(),pitch,sx,sy);
            assert(code(frames[pass][y],x)==(pass<4 && driven ? (pixel ? 2 : 1) : 0));
            assert(mono(s.pVisibleBW,pitch,sx,sy)==pixel);
        }
        check_guards();
        const auto optimized=frames;
        s.iPanelType=BB_PANEL_TERMINATOR_2_0_8;
        reset_io();
        assert(bbepPartialUpdateRegion(&s,pixels.data(),rect.x,rect.y,rect.w,rect.h,false,mask)==BBEP_SUCCESS);
        assert(!skipped_rows && frames==optimized);
        s.iPanelType=BB_PANEL_TERMINATOR_2_0;
        }
    }
    reset_io();
    const uint8_t pixel=0;
    assert(bbepPartialUpdateRegion(&s,&pixel,-1,0,1,1,false,nullptr)==BBEP_ERROR_BAD_PARAMETER);
    assert(bbepPartialUpdateRegion(&s,&pixel,width-1,0,2,1,false,nullptr)==BBEP_ERROR_BAD_PARAMETER);
    assert(bbepPartialUpdateRegion(&s,nullptr,0,0,1,1,false,nullptr)==BBEP_ERROR_BAD_PARAMETER);
    assert(frames.empty() && std::equal(work.begin(),work.end(),s.pCurrent));
    const std::vector<uint8_t> visible(s.pVisibleBW,s.pVisibleBW+pitch*height);
    reset_io();fail_tx=3;
    assert(bbepPartialUpdateRegion(&s,&pixel,width-1,height-1,1,1,false,nullptr)==BBEP_IO_ERROR);
    assert(!s.pwr_on && std::equal(work.begin(),work.end(),s.pCurrent));
    assert(std::equal(visible.begin(),visible.end(),s.pVisibleBW));
    reset_io();stalled=true;
    assert(bbepPartialUpdateRegion(&s,&pixel,width-1,height-1,1,1,false,nullptr)==BBEP_IO_ERROR);
    assert(!s.pwr_on && std::equal(work.begin(),work.end(),s.pCurrent));
    assert(std::equal(visible.begin(),visible.end(),s.pVisibleBW));
    stalled=false;delayMicroseconds(1);assert(!pending);
    release(s);
}
static void full_checks(int width, int flags, int mode, bool clipped) {
    auto s = make_state(width, flags);
    s.mode = mode;
    fill_pattern(s); reset_io();
    BB_RECT rect = {width - 9, 1, 8, 4};
    const auto original = std::vector<uint8_t>(s.pCurrent, s.pCurrent + width * s.native_height / 2);
    assert(bbepFullUpdate(&s, CLEAR_NONE, false, clipped ? &rect : nullptr) == BBEP_SUCCESS);
    const int passes = mode == BB_MODE_1BPP ? 5 : s.panelDef.iMatrixSize / 16;
    assert(frames.size() == static_cast<size_t>(passes + 2));
    for (int pass = 0; pass < passes; ++pass) for (int y = 0; y < s.native_height; ++y) {
        int sy = flags & BB_PANEL_FLAG_MIRROR_Y ? s.native_height - 1 - y : y;
        for (int x = 0; x < width; ++x) {
            int sx = flags & BB_PANEL_FLAG_MIRROR_X ? width - 1 - x : x;
            bool in = !clipped || (sx >= rect.x && sx < rect.x + rect.w && sy >= rect.y && sy < rect.y + rect.h);
            int expected = 0;
            if (in) expected = mode == BB_MODE_1BPP
                ? (mono(original.data(), width / 8, sx, sy) ? 3 : 1)
                : s.panelDef.pGrayMatrix[gray(original.data(), width / 2, sx, sy) * passes + pass];
            assert(code(frames[pass + 1][y], x) == expected);
        }
    }
    check_guards(); release(s);
}
static void smooth_checks(int width, int flags, int mode, int base) {
    auto s = make_state(width, flags);
    s.mode = mode; fill_pattern(s); reset_io();
    auto original = std::vector<uint8_t>(s.pCurrent,s.pCurrent+width*s.native_height/2);
    assert(bbepSmoothUpdate(&s,false,base)==BBEP_SUCCESS);
    int passes=mode==BB_MODE_1BPP ? 5 : s.panelDef.iMatrixSize/16;
    assert(frames.size()==static_cast<size_t>(passes+6));
    for(int p=0;p<passes;++p) for(int y=0;y<s.native_height;++y) for(int x=0;x<width;++x) {
        int sx=flags&1 ? width-1-x : x;
        int sy=flags&2 ? s.native_height-1-y : y;
        int expected;
        if(mode==BB_MODE_1BPP) {
            int pixel=mono(original.data(),width/8,sx,sy);
            expected=base==BBEP_WHITE ? (pixel?3:1) : (pixel?2:0);
        } else {
            int pixel=gray(original.data(),width/2,sx,sy);
            if(base==BBEP_BLACK) pixel=15-pixel;
            expected=s.panelDef.pGrayMatrix[pixel*passes+p];
            if(base==BBEP_BLACK) expected^=3;
        }
        assert(code(frames[p+5][y],x)==expected);
    }
    check_guards(); release(s);
}
static void rectangle_checks() {
    auto s = make_state(24, 0, 16);
    for (int rotation : {0,90,180,270}) {
        s.rotation = rotation;
        s.width = rotation % 180 ? 16 : 24;
        s.height = rotation % 180 ? 24 : 16;
        for (int y = 0; y < s.height; ++y) for (int x = 0; x < s.width; ++x) {
            BB_RECT r = {x,y,1,1};
            int l,rr,t,b;
            assert(bbepFixRect(&s,&r,&l,&rr,&t,&b) == 0);
            int nx=x, ny=y;
            if (rotation == 90) { nx=y; ny=s.width-1-x; }
            if (rotation == 180) { nx=s.width-1-x; ny=s.height-1-y; }
            if (rotation == 270) { nx=s.height-1-y; ny=x; }
            assert(l == nx && rr == nx && t == ny && b == ny);
        }
    }
    s.rotation = 0; s.width = 24; s.height = 16;
    for (int flags : {0,1,2,3}) {
        s.iFlags = flags;
        for (int x=0; x<24; ++x) for (int width=1; width<=24-x; ++width) {
            BB_RECT r = {x,3,width,1}; reset_io();
            assert(bbepClear(&s, BB_CLEAR_DARKEN, 1, &r) == BBEP_SUCCESS);
            for(int y=0; y<16; ++y) for(int px=0; px<24; ++px) {
                int sx=flags & 1 ? 23-px : px, sy=flags & 2 ? 15-y : y;
                int expected=sy==3 && sx>=x && sx<x+width ? 1 : 3;
                assert(code(frames[0][y],px)==expected);
            }
        }
    }
    release(s);
}
static void fault_checks() {
    auto s=make_state(2760,0); fill_pattern(s);
    const int size=s.native_width/8*s.native_height;
    auto old=std::vector<uint8_t>(s.pPrevious,s.pPrevious+size);
    auto visible=std::vector<uint8_t>(s.pVisibleBW,s.pVisibleBW+size);
    reset_io(); fail_tx=3;
    assert(bbepPartialUpdate(&s,false,1,4)==BBEP_IO_ERROR);
    assert(!pending && dma_is_done && !s.pwr_on && submissions==4);
    assert(std::equal(old.begin(),old.end(),s.pPrevious));
    assert(std::equal(visible.begin(),visible.end(),s.pVisibleBW));
    reset_io(); stalled=true; now_us=UINT32_MAX-50000;
    assert(bbepPartialUpdate(&s,false,1,4)==BBEP_IO_ERROR);
    assert(pending && !dma_is_done && !s.pwr_on);
    assert(std::equal(old.begin(),old.end(),s.pPrevious));
    stalled=false; delayMicroseconds(1); assert(!pending);
    reset_io();
    assert(bbepPartialUpdate(&s,false,1,4)==BBEP_SUCCESS);
    reset_io();
    assert(bbepPartialUpdate(&s,false,9,2)==BBEP_ERROR_BAD_PARAMETER);
    BB_RECT bad={-20,0,2,2};
    assert(bbepFullUpdate(&s,CLEAR_FAST,false,&bad)==BBEP_ERROR_BAD_PARAMETER);
    assert(power_calls==0 && submissions==0);
    release(s);
}
static void allocation_checks() {
    for(int fail=0;fail<4;++fail) {
        FASTEPDSTATE s={}; s.iPanelType=BB_PANEL_TERMINATOR_2_0;
        s.panelDef.iLinePadding=16; s.panelDef.pGrayMatrix=u8ED115OC1Matrix;
        s.panelDef.iMatrixSize=sizeof(u8ED115OC1Matrix);
        fail_after=fail;
        assert(bbepSetPanelSize(&s,2760,7,0,-1000)==BBEP_ERROR_NO_MEMORY);
        assert(!s.pCurrent && !s.pPrevious && !s.pTemp && !s.dma_buf);
        assert(allocations.empty());
    }
    fail_after=-1;
    auto s=make_state(2760,0);
    auto old_lower=pGrayLower, old_upper=pGrayUpper;
    for(int fail : {0,1}) {
        fail_after=fail;
        assert(bbepSetCustomMatrix(&s,u8TenPointThreeMatrix,sizeof(u8TenPointThreeMatrix))==BBEP_ERROR_NO_MEMORY);
        assert(pGrayLower==old_lower && pGrayUpper==old_upper);
        assert(s.panelDef.pGrayMatrix==u8ED115OC1Matrix);
    }
    fail_after=-1; release(s);
    FASTEPDSTATE empty={}; empty.iPanelType=BB_PANEL_TERMINATOR_2_0;
    fail_after=0;
    assert(bbepSetDefinedPanel(&empty,BBEP_DISPLAY_ED115OC1)==BBEP_ERROR_NO_MEMORY);
    fail_after=-1; assert(allocations.empty());
}
static void arena_and_skip_checks() {
    // Full target sizes verify alignment overhead and actual PSRAM reduction.
    for (auto dimensions : {std::pair<int,int>{2760,2070}, {1872,1404}}) {
        auto s=make_state(dimensions.first,0,dimensions.second);
        const size_t mono_bytes=(size_t)s.native_width/8*s.native_height;
        const size_t stride=(mono_bytes+15)&~size_t(15);
        assert(s.pPrevious==s.pCurrent+stride && s.pTemp==s.pPrevious+stride);
        assert(allocations[s.pCurrent].size==2*stride+2*mono_bytes);
        assert((reinterpret_cast<uintptr_t>(s.pTemp)&15)==0);
        memset(s.pCurrent,0x39,4*mono_bytes); // 4bpp owns the whole arena
        bbepBegin1bppOverlay(&s,BBEP_WHITE,BBEP_WHITE);
        memset(s.pTemp,0x5a,2*mono_bytes);
        assert(std::all_of(s.pCurrent,s.pCurrent+mono_bytes,[](uint8_t b){return b==0xff;}));
        assert(std::all_of(s.pPrevious,s.pPrevious+mono_bytes,[](uint8_t b){return b==0xff;}));
        printf("arena %dx%d: %zu bytes saved\n",s.native_width,s.native_height,
            6*mono_bytes-allocations[s.pCurrent].size);
        release(s);
    }
    for (int flags=0;flags<4;++flags) {
        auto s=make_state(24,flags,31);
        for (auto span : {std::pair<int,int>{0,0},{15,15},{30,30}}) {
            bbepBegin1bppOverlay(&s,BBEP_WHITE,BBEP_WHITE);
            s.pCurrent[span.first*3]=0;
            reset_io();
            assert(bbepPartialUpdate(&s,false,span.first,span.second)==BBEP_SUCCESS);
            const auto optimized=frames;
            assert(skipped_rows>0 && submissions+skipped_rows==5*31);
            const int optimized_submissions=submissions;
            bbepBegin1bppOverlay(&s,BBEP_WHITE,BBEP_WHITE);
            s.pCurrent[span.first*3]=0;
            s.iPanelType=BB_PANEL_TERMINATOR_2_0_8; // existing transfer-every-row fallback
            reset_io();
            assert(bbepPartialUpdate(&s,false,span.first,span.second)==BBEP_SUCCESS);
            assert(!skipped_rows && submissions==5*31 && frames==optimized);
            assert(optimized_submissions<submissions);
            s.iPanelType=BB_PANEL_TERMINATOR_2_0;
            reset_io();
            assert(bbepPartialUpdate(&s,true,span.first,span.second)==BBEP_SUCCESS);
            assert(!submissions && !power_calls); // unchanged: no power-on
            s.pwr_on=1;
            assert(bbepPartialUpdate(&s,false,span.first,span.second)==BBEP_SUCCESS);
            assert(!submissions && power_calls==1 && !s.pwr_on);
        }
        // A full requested span retains all row timings/transfers.
        bbepBegin1bppOverlay(&s,BBEP_WHITE,BBEP_WHITE); s.pCurrent[0]=0;
        reset_io(); assert(bbepPartialUpdate(&s,false,0,30)==BBEP_SUCCESS);
        assert(!skipped_rows && submissions==5*31);
        release(s);
    }
}
struct TestDisplay : FASTEPD { FASTEPDSTATE& state() { return _state; } };

static void cropped_footer_checks() {
    TestDisplay display;
    auto& s = display.state();
    s = make_state(160, 0, 144);
    const int pitch = s.native_width / 8;
    for (int rotation : {0, 90, 180, 270}) {
        s.rotation = rotation;
        assert(display.enableVisibleTracking());
        bbepClearVisible(&s, 0);
        assert(display.enableVisibleTracking(112));
        const bool sideways = rotation == 90 || rotation == 270;
        assert(s.visiblePitch == (sideways ? 14 : pitch));
        assert(s.visibleHeight == (sideways ? 144 : 112));
        assert(s.visibleLeftByte == (rotation == 90 ? 6 : 0));
        assert(s.visibleTop == (rotation == 0 ? 32 : 0));
        assert(allocations.at(s.pVisibleBW).size == (size_t)s.visiblePitch * s.visibleHeight);
        const int left = s.visibleLeftByte * 8, top = s.visibleTop;
        uint8_t copy = 0;
        assert(display.copyVisibleRegion(&copy, left + 1, top, 5, 1) && copy == 0x07);
        s.visibleKnownRightByte = s.visibleKnownBottom = 0;
        assert(!display.copyVisibleRegion(&copy, left + 1, top, 5, 1));
        s.mode = BB_MODE_4BPP;
        memset(s.pCurrent, 0xff, s.native_width * s.native_height / 2);
        s.pCurrent[(top * s.native_width + left) / 2] = 0xf0;
        bbepRememberVisible(&s, left, top, left + 7, top);
        assert(!display.copyVisibleRegion(&copy, left + 1, top, 5, 1));
        bbepRememberVisible(&s, 0, 0, s.native_width - 1, s.native_height - 1);
        assert(display.copyVisibleRegion(&copy, left + 1, top, 5, 1) && copy == 0x7f);
        assert(!display.copyVisibleRegion(&copy, left + s.visiblePitch * 8 - 3, top, 5, 1));
        const uint8_t white = 0xff, first_pixel = 0x80;
        reset_io();
        assert(bbepPartialUpdateRegion(&s, &white, left + 1, top, 8, 1, false, &first_pixel)
            == BBEP_SUCCESS);
        assert(display.copyVisibleRegion(&copy, left + 1, top, 5, 1) && copy == 0xff);
        s.mode = BB_MODE_1BPP;
        memset(s.pCurrent, 0xff, pitch * s.native_height);
        memset(s.pPrevious, 0xff, pitch * s.native_height);
        s.pCurrent[top * pitch + s.visibleLeftByte] = 0x7f;
        reset_io();
        assert(bbepPartialUpdate(&s, false, top, top) == BBEP_SUCCESS);
        assert(display.copyVisibleRegion(&copy, left, top, 8, 1) && copy == 0x7f);
        const auto* cropped = s.pVisibleBW;
        fail_after = 0;
        assert(!display.enableVisibleTracking() && s.pVisibleBW == cropped);
        fail_after = -1;
        assert(display.enableVisibleTracking() && s.visiblePitch == pitch);
        assert(display.copyVisibleRegion(&copy, left, top, 8, 1) && copy == 0x7f);
        assert(!display.copyVisibleRegion(&copy,
            rotation == 90 ? 0 : (rotation == 270 ? 152 : left),
            rotation == 0 ? 0 : (rotation == 180 ? 143 : top), 8, 1));
        check_guards();
    }
    // A black ink pixel and its 2px white halo leave the rest of the old frame idle.
    assert(display.enableVisibleTracking(112));
    memset(s.pCurrent, 0xff, pitch * s.native_height);
    s.pCurrent[40 * pitch + 3] = 0x7f; // Ink at x=24, crossing the byte boundary.
    display.apply1bppContrastMask();
    for (int y = 37; y <= 43; ++y) for (int x = 21; x <= 27; ++x) {
        const bool black = x == 24 && y == 40;
        const bool white = !black && abs(x - 24) <= 2 && abs(y - 40) <= 2;
        assert(mono(s.pCurrent, pitch, x, y) == !black);
        assert(mono(s.pPrevious, pitch, x, y) == !white);
    }
    assert(display.enableVisibleTracking());
    bbepClearVisible(&s, 0);
    memset(s.pCurrent, 0xff, pitch * s.native_height);
    s.pCurrent[40 * pitch + 3] = 0x7f;
    display.apply1bppContrastMask();
    assert(s.pPrevious[40 * pitch + 3] == 0x7f && s.pCurrent[40 * pitch + 3] == 0xff);
    release(s);
}
namespace focus_test {
enum Focus {FOCUS_BOOK,FOCUS_BACK,FOCUS_TAB};
static TestDisplay display;
static FASTEPD* g_disp=&display;
static Focus g_focus=FOCUS_TAB;
static int g_selected=0,g_page=0,g_tab=1,g_tab_cursor=1;
static const int kColumns=3,kPerPage=6,kMarginX=12,kCoverW=40,kCoverH=50,kGridY=30,
    kRowStep=80,kSelectionPad=3,kTitleH=10,kTimeH=10,kBackY=10,kBackH=24,
    kTabStripLeft=10,kTabStripTop=10,kTabH=40,kSelectionWidth=3;
#include "focus_under_test.inc"
static void check() {
    auto& s=display.state();
    s=make_state(240,0,160);
    BB_SET_PIXEL_FAST* writers[]={bbepSetPixelFast2Clr,bbepSetPixelFast2Clr_90,
                                bbepSetPixelFast2Clr_180,bbepSetPixelFast2Clr_270};
    for(int rotation:{0,90,180,270}) for(int tab=0;tab<3;++tab) for(int cursor=0;cursor<3;++cursor) {
        s.rotation=rotation;s.width=rotation%180?160:240;s.height=rotation%180?240:160;
        s.pfnSetPixelFast=writers[rotation/90];
        g_tab=tab;g_tab_cursor=cursor;
        const bool inverted=tab==cursor;
        const int x0=tab_left(cursor)+10,y0=kTabStripTop+8,w=tab_width(cursor)-20,h=kTabH-16;
        const uint8_t base=inverted?0:0xff;
        const size_t size=s.native_width/8*s.native_height;
        memset(s.pCurrent,base,size);memset(s.pPrevious,base,size);
        auto inside=[](int x,int y,int left,int top,int width,int height) {
            return x>=left && x<left+width && y>=top && y<top+height;
        };
        for(bool show:{true,false}) {
            draw_focus(focus_frame_color(show));
            reset_io();assert(bbepPartialUpdate(&s,false,0,s.native_height-1)==BBEP_SUCCESS);
            for(int y=0;y<s.height;++y)for(int x=0;x<s.width;++x) {
                bool stroke=inside(x,y,x0,y0,w,h) &&
                    !inside(x,y,x0+kSelectionWidth,y0+kSelectionWidth,w-2*kSelectionWidth,h-2*kSelectionWidth);
                bool expanded=inside(x,y,x0-1,y0-1,w+2,h+2) &&
                    !inside(x,y,x0+kSelectionWidth+1,y0+kSelectionWidth+1,w-2*kSelectionWidth-2,h-2*kSelectionWidth-2);
                const bool active=show?stroke:expanded;
                const bool white=show?inverted:!inverted;
                int nx=x,ny=y;
                if(rotation==90){nx=y;ny=s.width-1-x;}
                else if(rotation==180){nx=s.width-1-x;ny=s.height-1-y;}
                else if(rotation==270){nx=s.height-1-y;ny=x;}
                for(int pass=0;pass<5;++pass)
                    assert(code(frames[pass][ny],nx)==(active && pass<4 ? (white?2:1) : 0));
            }
        }
    }
    // Solid SHIFT underlines use the same erase rule on all three tabs:
    // seven black rows on appearance, nine white rows on removal, including
    // both end caps. Exercise the real renderer and the emitted drive codes.
    for(int rotation:{0,90,180,270}) for(int tab=0;tab<3;++tab) {
        s.rotation=rotation;s.width=rotation%180?160:240;s.height=rotation%180?240:160;
        s.pfnSetPixelFast=writers[rotation/90];
        const size_t size=s.native_width/8*s.native_height;
        memset(s.pCurrent,0xff,size);memset(s.pPrevious,0xff,size);
        for(bool show:{true,false}) {
            draw_tab_shift_line(tab,show?BBEP_BLACK:BBEP_WHITE);
            reset_io();assert(bbepPartialUpdate(&s,false,0,s.native_height-1)==BBEP_SUCCESS);
            const int pad=show?0:1;
            const int left=tab_left(tab)+20-pad,top=tab_strip_bottom()+8-pad;
            const int right=tab_left(tab)+tab_width(tab)-20+pad,bottom=tab_strip_bottom()+15+pad;
            for(int y=0;y<s.height;++y)for(int x=0;x<s.width;++x) {
                const bool active=x>=left && x<right && y>=top && y<bottom;
                int nx=x,ny=y;
                if(rotation==90){nx=y;ny=s.width-1-x;}
                else if(rotation==180){nx=s.width-1-x;ny=s.height-1-y;}
                else if(rotation==270){nx=s.height-1-y;ny=x;}
                for(int pass=0;pass<5;++pass)
                    assert(code(frames[pass][ny],nx)==(active && pass<4 ? (show?1:2) : 0));
            }
        }
    }
    release(s);
    puts("PASS: all three tabs, white/black focus and underline erasure halos, no halo on appearance, four rotations");
}
}
static void clear_waveform_checks(int mode, int dark, int light, int cycles, int prewhite = 0) {
    auto s = make_state(24, 0);
    s.mode = BB_MODE_4BPP;
    fill_pattern(s);
    const std::vector<uint8_t> original(s.pCurrent, s.pCurrent + s.native_width * s.native_height / 2);
    reset_io();
    assert(bbepFullUpdate(&s, mode, false, nullptr) == BBEP_SUCCESS);
    assert(std::equal(original.begin(), original.end(), s.pCurrent));

    const int cycle_passes = dark + light;
    const int clear_passes = prewhite + cycle_passes * cycles;
    const int image_passes = s.panelDef.iMatrixSize / 16;
    assert(frames.size() == static_cast<size_t>(clear_passes + image_passes + 2));
    for (int pass = 0; pass <= clear_passes; ++pass) {
        int expected = 0;
        if (pass < clear_passes)
            expected = pass >= prewhite && (pass - prewhite) % cycle_passes < dark ? 1 : 2;
        for (const auto& row : frames[pass])
            for (int x = 0; x < s.native_width; ++x) assert(code(row, x) == expected);
    }
    release(s);
}

static void split_clear_checks() {
    TestDisplay display;
    auto& s=display.state(); s=make_state(2760,0); s.mode=BB_MODE_4BPP;
    fill_pattern(s);
    auto original=std::vector<uint8_t>(s.pCurrent,s.pCurrent+2760*7/2);
    reset_io();
    assert(display.prepareFastUpdate()==BBEP_SUCCESS);
    assert(frames.size()==4 && s.pwr_on && !pending);
    assert(std::equal(original.begin(),original.end(),s.pCurrent));
    for(size_t pass=0;pass<4;++pass) for(auto& row:frames[pass])
        for(int x=0;x<2760;++x) assert(code(row,x)==(pass<3?1:0));
    assert(bbepFullUpdate(&s,CLEAR_EX_FAST,false,nullptr)==BBEP_SUCCESS);
    assert(frames.size()==18 && !s.pwr_on && !pending);
    for(size_t pass=4;pass<8;++pass) for(auto& row:frames[pass])
        for(int x=0;x<2760;++x) assert(code(row,x)==2);
    release(s);
}

static void deferred_power_checks() {
    TestDisplay display;
    auto& s = display.state();
    s = make_state(24, 0);
    reset_io();
    assert(display.fullUpdate(CLEAR_NONE, false) == BBEP_SUCCESS && !s.pwr_on);
    display.setKeepPowerAfterRefresh(true);
    assert(display.fullUpdate(CLEAR_NONE, false) == BBEP_SUCCESS && s.pwr_on);
    const uint32_t completed = display.refreshSerial();
    s.pCurrent[0] ^= 0xff;
    assert(display.partialUpdate(false, 0, 6) == BBEP_SUCCESS && s.pwr_on);
    assert(display.refreshSerial() == completed + 1);
    release(s);
}

namespace reader_test {
static std::vector<std::string> events;
struct Display {
    int prepare_result=BBEP_SUCCESS;
    void setMode(int) {}
    int prepareFastUpdate(){events.push_back("black");return prepare_result;}
    void fillScreen(int){events.push_back("canvas");}
    int fullUpdate(int mode,bool){events.push_back("update:"+std::to_string(mode));return BBEP_SUCCESS;}
    void einkPower(int on){assert(on==0);events.push_back("off");}
    void backupPlane(){}
} display, *g_disp=&display;
using FASTEPD = Display;
static int g_cur_page, g_pre_rendered_page=-1;
static unsigned long g_last_turn_ms;
static bool g_footer_alternate_phase, g_skip_pre_render_once=true, external;
struct {template<class... T> void printf(const char*,T...) {}} Serial;
static void loading_ui_begin(){} static void loading_ui_end(){}
static void loading_ui_take_shown(){} static void t2_btn_capture_begin(){}
static void t2_btn_capture_end(){} static bool t2_btn_capture_pending(){return false;}
static bool shift;
static bool app_is_shift(){return shift;}
static bool is_external_page(int){return external;}
static void render_page_content(int){events.push_back("render");}
static void pre_render_next_page(){}
static void reader_document_capture_current_frame(){}
#include "reader_turn_under_test.inc"
static void check() {
    events.clear(); turn_page(2);
    assert((events==std::vector<std::string>{"black","canvas","render","update:"+std::to_string(CLEAR_EX_FAST),"off"}));
    events.clear(); g_pre_rendered_page=3; turn_page(3);
    assert((events==std::vector<std::string>{"update:"+std::to_string(CLEAR_FAST),"off"}));
    events.clear(); external=true; turn_page(4);
    assert((events==std::vector<std::string>{"canvas","render","update:"+std::to_string(CLEAR_FAST),"off"}));
    events.clear(); external=false; display.prepare_result=BBEP_IO_ERROR; turn_page(5);
    assert((events==std::vector<std::string>{"black","canvas","render","update:"+std::to_string(CLEAR_FAST),"off"}));
    events.clear(); shift=true; g_pre_rendered_page=6; turn_page(6);
    assert((events==std::vector<std::string>{"update:"+std::to_string(CLEAR_FAST)}));
    shift=false;
}
}

int main() {
    for(int width : {24,1448,1872,2760}) for(int flags : {0,1,2,3}) {
        partial_checks(width,flags);
        region_checks(width,flags);
        for(int mode : {BB_MODE_1BPP,BB_MODE_4BPP}) for(bool clip : {false,true})
            full_checks(width,flags,mode,clip);
        for(int mode : {BB_MODE_1BPP,BB_MODE_4BPP}) for(int base : {BBEP_BLACK,BBEP_WHITE})
            smooth_checks(width,flags,mode,base);
    }
    rectangle_checks(); fault_checks(); allocation_checks(); arena_and_skip_checks();
    clear_waveform_checks(CLEAR_FAST, 3, 4, 1);
    clear_waveform_checks(CLEAR_FAST_PREWHITE, 3, 4, 1, 4);
    clear_waveform_checks(CLEAR_SLOW, 4, 8, 1);
    clear_waveform_checks(CLEAR_SLOW_DOUBLE, 4, 8, 2);
    split_clear_checks(); deferred_power_checks(); cropped_footer_checks();
    reader_test::check(); focus_test::check();
    puts("PASS: row tails, exact partial bounds, all mirrors, rectangle masks/rotations,");
    puts("      delayed DMA ownership, submission/timeout faults, OOM rollback, split reader clearing");
}
