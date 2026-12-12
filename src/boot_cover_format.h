#pragma once
#include <stdint.h>
#include <string.h>
#include "reader_cloud_protocol.h"
#include "cover_logo_geometry.h"
#include "reader_workbench.h"

enum CoverKind {
    COVER_TEXT, COVER_LINE, COVER_RECT, COVER_CIRCLE, COVER_IMAGE,
    COVER_WEATHER_NOW, COVER_WEATHER_HOURLY, COVER_WEATHER_DAILY, COVER_LOGO, COVER_WORKBENCH
};
enum CoverBackground { COVER_NO_BACKGROUND, COVER_BLACK_BACKGROUND, COVER_WHITE_BACKGROUND };
struct CoverElement {
    CoverKind kind;
    int x, y, x2, y2, width, height, radius, stroke, font_size, font;
    int rotation, text_width, align;
    int paint; // -1 invert existing pixel, otherwise 0..15 grayscale
    CoverBackground background;
    int forecast_count; // Zero uses the default for existing designs.
    ReaderWorkbenchKind workbench_kind;
    int workbench_rows;
    CoverLogo logo;
    int logo_scale, logo_hidden;
    bool image_mask;
    bool floyd_steinberg, linear_gray, thin_line_enhancement;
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
inline bool cover_is_weather(CoverKind kind) {
    return kind == COVER_WEATHER_NOW || kind == COVER_WEATHER_HOURLY ||
           kind == COVER_WEATHER_DAILY;
}
inline bool cover_is_dynamic(const CoverElement& element) {
    return element.time_style || cover_is_weather(element.kind) || element.kind == COVER_WORKBENCH;
}
inline int cover_weather_count(const CoverElement& e) {
    return e.forecast_count ? e.forecast_count : e.kind == COVER_WEATHER_DAILY ? 5 : 8;
}
inline int cover_background_gray(const CoverElement& e) {
    if (e.background == COVER_NO_BACKGROUND) return -1;
    return e.background == COVER_BLACK_BACKGROUND ? 0 : 15;
}
inline bool boot_cover_geometry_valid(const BootCover& c) {
    if (c.width < 100 || c.height < c.width || c.height > 4096 || c.count < 0 || c.count > 32) return false;
    for (int i=0; i<c.count; ++i) {
        const CoverElement& e=c.elements[i];
        if (e.x < -16384 || e.y < -16384 || e.x > 16384 || e.y > 16384) return false;
        if(e.paint < -1 || e.paint > 15 || e.background < COVER_NO_BACKGROUND ||
           e.background > COVER_WHITE_BACKGROUND) return false;
        if (e.forecast_count &&
            (e.forecast_count < 2 ||
             e.forecast_count > (e.kind == COVER_WEATHER_HOURLY ? 24 : e.kind == COVER_WEATHER_DAILY ? 7 : 0)))
            return false;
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
            if(e.radius<1 || e.radius>4096 || e.stroke<1 || e.stroke>e.radius) return false;
            break;
        case COVER_LOGO:
            if (e.logo != COVER_LOGO_FANTASY || e.logo_scale < COVER_LOGO_MIN_SCALE ||
                e.logo_scale > COVER_LOGO_MAX_SCALE || e.logo_hidden < 0 ||
                e.logo_hidden > COVER_LOGO_PARTS || e.stroke < 1 ||
                e.stroke > std::max(1, UiLayout{c.width}.px(COVER_LOGO_CROSS_HALF))) return false;
            break;
        case COVER_WEATHER_NOW:
        case COVER_WEATHER_HOURLY:
        case COVER_WEATHER_DAILY:
            if (e.x < 0 || e.y < 0 || e.width < (e.kind == COVER_WEATHER_NOW ? 320 : 520) ||
                e.height < (e.kind == COVER_WEATHER_NOW ? 150 : 200) ||
                e.width > c.width - e.x || e.height > c.height - e.y) return false;
            break;
        case COVER_WORKBENCH:
            if (e.workbench_kind < VP_TODO || e.workbench_kind >= VP_BLOCK_COUNT ||
                e.workbench_rows < 1 || e.workbench_rows > READER_WORKBENCH_MAX_ROWS ||
                e.font_size < 16 || e.font_size > 128 || e.x < 0 || e.y < 0 ||
                e.width < e.font_size * 6 || e.width > c.width - e.x ||
                reader_workbench_height(e.workbench_kind, e.font_size, e.workbench_rows) > c.height - e.y)
                return false;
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
