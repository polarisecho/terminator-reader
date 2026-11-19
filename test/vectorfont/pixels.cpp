#include <cstdio>
#include <cstring>
#include <vector>
#include <algorithm>
#include <utility>
#include <FastEPD.h>
#include "pixel_under_test.inc"

// The checked writer must agree with the established high-nibble-first
// framebuffer used by the bitmap font, images and the fast pixel writers.
int main() {
    int failures = 0;
    const int nw = 24, nh = 32, pitch = nw / 2;
    for (int rotation : {0, 90, 180, 270}) {
        FASTEPDSTATE state{};
        state.native_width = nw; state.native_height = nh;
        state.width = rotation == 90 || rotation == 270 ? nh : nw;
        state.height = rotation == 90 || rotation == 270 ? nw : nh;
        state.rotation = rotation;
        std::vector<uint8_t> actual(pitch * nh, 255), expected(actual), fast(actual);
        state.pCurrent = actual.data();
        for (int pattern = 0; pattern < 2; ++pattern) {
            std::fill(actual.begin(), actual.end(), 255);
            std::fill(expected.begin(), expected.end(), 255);
            std::fill(fast.begin(), fast.end(), 255);
            for (int y = 2; y < state.height - 2; ++y) for (int x = 3; x < state.width - 3; ++x) {
                const uint8_t level = pattern ? (x + y * 3) % 16 : 0;
                int nx=x, ny=y;
                if (rotation == 90) { nx=y; ny=state.width-1-x; }
                else if (rotation == 180) { nx=state.width-1-x; ny=state.height-1-y; }
                else if (rotation == 270) { nx=state.height-1-y; ny=x; }
                const int index = ny * pitch + nx / 2;
                if (nx & 1) expected[index] = (expected[index] & 0xf0) | level;
                else expected[index] = (expected[index] & 15) | (level << 4);
                state.pCurrent = actual.data();
                if (bbepSetPixel16Clr(&state, x, y, level) != BBEP_SUCCESS) return 2;
                state.pCurrent = fast.data();
                switch (rotation) {
                    case 90: bbepSetPixelFast16Clr_90(&state,x,y,level); break;
                    case 180: bbepSetPixelFast16Clr_180(&state,x,y,level); break;
                    case 270: bbepSetPixelFast16Clr_270(&state,x,y,level); break;
                    default: bbepSetPixelFast16Clr(&state,x,y,level); break;
                }
            }
            if (fast != expected) { std::fprintf(stderr,"fast writer mismatch rotation=%d\n",rotation); return 3; }
            if (actual != expected) {
                int before=0, after=0;
                for (size_t i=0;i<actual.size();++i) {
                    before += !(expected[i] >> 4); before += !(expected[i] & 15);
                    after += !(actual[i] >> 4); after += !(actual[i] & 15);
                }
                std::fprintf(stderr,"FAIL checked pixel writer rotation=%d pattern=%d pure-black pixels expected=%d actual=%d\n",rotation,pattern,before,after);
                ++failures;
            }
            state.pCurrent = actual.data();
            const auto saved = actual;
            for (auto xy : {std::pair<int,int>{-1,0}, {0,-1}, {state.width,0}, {0,state.height}})
                if (bbepSetPixel16Clr(&state, xy.first, xy.second, 0) != BBEP_ERROR_BAD_PARAMETER || actual != saved) return 4;
        }
    }
    if (failures) return 1;
    std::puts("PASS: production checked/fast 4bpp writers preserve black, all 16 levels, paired nibbles, bounds and four rotations");
}
