#pragma once
#include <stdint.h>
#include <string.h>
#include "reader_cloud_protocol.h"

enum CoverKind { COVER_TEXT, COVER_LINE, COVER_RECT, COVER_CIRCLE, COVER_IMAGE };
struct CoverElement {
    CoverKind kind;
    int x, y, x2, y2, width, height, radius, stroke, font_size, font;
    int rotation, text_width, align;
    int paint; // -1 invert existing pixel, otherwise 0..15 grayscale
    bool floyd_steinberg, linear_gray;
    bool vertical;
    bool fill;
    int time_style; // 0 static, 1 HH:MM, 2 Chinese digits
    char asset[65];
    char text[193];
};
struct BootCover {
    int width, height, count;
    bool enabled;
    CoverElement elements[32];
};
inline bool boot_cover_geometry_valid(const BootCover& c) {
    if (c.width < 100 || c.height < c.width || c.height > 4096 || c.count < 0 || c.count > 32) return false;
    for (int i=0; i<c.count; ++i) {
        const CoverElement& e=c.elements[i];
        if (e.x < -16384 || e.y < -16384 || e.x > 16384 || e.y > 16384) return false;
        if(e.paint < -1 || e.paint > 15)return false;
        switch(e.kind) {
        case COVER_IMAGE:
            if(e.width<1||e.height<1||e.width>8192||e.height>8192||strlen(e.asset)!=64)return false;
            for(int j=0;j<64;++j)if(!((e.asset[j]>='0'&&e.asset[j]<='9')||(e.asset[j]>='a'&&e.asset[j]<='f')))return false;
            break;
        case COVER_LINE:
            if(e.stroke!=1 || e.x2 < -16384 || e.x2 > 16384 || e.y2 < -16384 || e.y2 > 16384) return false;
            break;
        case COVER_RECT:
            if(e.width<1 || e.height<1 || e.width>8192 || e.height>8192 ||
               e.stroke<1 || e.stroke>16 || e.stroke>(e.width+1)/2 || e.stroke>(e.height+1)/2) return false;
            break;
        case COVER_CIRCLE:
            if(e.radius<1 || e.radius>4096 || e.stroke<1 || e.stroke>16 || e.stroke>e.radius) return false;
            break;
        case COVER_TEXT: {
            const size_t size=strnlen(e.text,sizeof(e.text));
            if(!size || size>192 || reader_cloud_utf8_prefix(e.text,size)!=size ||
               e.font_size<8 || e.font_size>512 || e.font<0 || e.font>3 || e.rotation<0 || e.rotation>270 || e.rotation%90 ||
               e.text_width<0 || e.text_width>8192 || e.align<0 || e.align>2) return false;
            bool nonspace=false;
            for(size_t j=0;j<size;++j) {
                const uint8_t ch=e.text[j];
                if((ch<32 && ch!=10) || ch==127) return false;
                if(ch!=32 && ch!=10) nonspace=true;
            }
            if(!nonspace) return false;
            break;
        }
        default: return false;
        }
    }
    return true;
}
