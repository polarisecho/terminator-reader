#pragma once
#include "boot_cover_raster.h"
#include "boot_cover_text.h"
#include "cover_composite.h"
#include <stdlib.h>

// Coverage makes repeated glyph/circle hits idempotent within a layer.
struct CoverMask {
    int w,h,top,rows;uint8_t* data;int left,columns;
    CoverMask(int width,int height,int y,int count,uint8_t* buffer,int x=0,int cols=0)
        :w(width),h(height),top(y),rows(count),data(buffer),left(x),columns(cols?cols:width){}
    int width(){return w;}int height(){return h;}
    void drawPixel(int x,int y,uint8_t color){
        if(x<left||x>=left+columns||y<top||y>=top+rows)return;
        const size_t i=(size_t)(y-top)*columns+x-left;const int shift=(i&1)?0:4;
        const uint8_t coverage=15-color,old=(data[i/2]>>shift)&15;
        if(coverage>old)data[i/2]=(data[i/2]&~(15<<shift))|(coverage<<shift);
    }
    void fillRect(int x,int y,int width,int height,uint8_t color){
        for(int yy=std::max(y,top);yy<std::min(y+height,top+rows);++yy)
            for(int xx=std::max(left,x);xx<std::min(left+columns,x+width);++xx)drawPixel(xx,yy,color);
    }
};
template<class Display> uint8_t cover_read_gray(Display& d,int x,int y){
    int nx=x,ny=y;const int angle=d.getRotation();
    if(angle==90){nx=y;ny=d.width()-1-x;}
    if(angle==180){nx=d.width()-1-x;ny=d.height()-1-y;}
    if(angle==270){nx=d.height()-1-y;ny=x;}
    const int native_width=angle%180?d.height():d.width();
    const uint8_t value=d.currentBuffer()[ny*(native_width/2)+nx/2];
    return (nx&1)?value&15:value>>4;
}
// Solid shapes are idempotent and can use the display's native span writer.
template<class Display> struct CoverSolid {
    Display& display;uint8_t paint;
    int width(){return display.width();}int height(){return display.height();}
    void drawPixel(int x,int y,uint8_t){display.drawPixel(x,y,paint);}
    void fillRect(int x,int y,int w,int h,uint8_t){display.fillRect(x,y,w,h,paint);}
};
struct CoverBounds { int left, top, right, bottom; };

inline CoverBounds cover_clip_bounds(CoverBounds box, int width, int height) {
    return {std::max(0, box.left), std::max(0, box.top),
            std::min(width, box.right), std::min(height, box.bottom)};
}

template<class Display> void cover_fill_background(Display& display, const CoverElement& element, CoverBounds box) {
    const int background = cover_background_gray(element);
    if (background < 0) return;
    box = cover_clip_bounds(box, display.width(), display.height());
    if (box.left < box.right && box.top < box.bottom)
        display.fillRect(box.left, box.top, box.right - box.left, box.bottom - box.top, background);
}

template<class Display, class Draw>
bool cover_draw_mask(Display& d, const CoverElement& e, CoverBounds box, Draw draw,
                     void* (*allocate)(size_t)) {
    const auto clipped = cover_clip_bounds(box, d.width(), d.height());
    const int left = clipped.left, top = clipped.top, right = clipped.right, bottom = clipped.bottom;
    if (top >= bottom || left >= right) return true;
    const int columns = right - left;
    int rows = bottom - top;
    size_t bytes = ((size_t)columns * rows + 1) / 2;
    auto* data = (uint8_t*)allocate(bytes);
    if (!data && rows > 64) {
        rows = 64;
        bytes = ((size_t)columns * rows + 1) / 2;
        data = (uint8_t*)allocate(bytes);
    }
    if (!data) return false;
    cover_fill_background(d, e, clipped);
    CoverMask mask(d.width(), d.height(), top, 0, data, left, columns);
    bool ok = true;
    for (int y = top; y < bottom && ok; y += rows) {
        mask.top = y;
        mask.rows = std::min(rows, bottom - y);
        memset(data, 0, bytes);
        ok = draw(mask);
        for (int row = 0; row < mask.rows && ok; ++row) for (int col = 0; col < columns; ++col) {
            const size_t i = (size_t)row * columns + col;
            const int alpha = (data[i / 2] >> ((i & 1) ? 0 : 4)) & 15;
            if (!alpha) continue;
            const int x = left + col;
            d.drawPixel(x, y + row, alpha == 15 && e.paint >= 0 ? e.paint :
                        cover_blend(cover_read_gray(d, x, y + row), e.paint, alpha));
        }
    }
    free(data);
    return ok;
}

template<class Display> bool boot_cover_layer(Display& d,const CoverElement& e,void* (*allocate)(size_t)=malloc){
    int top = d.height(), bottom = 0, left = d.width(), right = 0;
    if(e.kind==COVER_TEXT){
        const bool ok=boot_cover_text_layout(e,[&](const char* text,int x,int y){
            VectorFontMetrics m;if(!vectorfont_measure_text((VectorFont)e.font,e.font_size,text,&m))return false;
            if(!m.has_ink)return true;
            for(int xx:{x+m.left,x+m.right})for(int yy:{y+m.top,y+m.bottom}){
                const int py=e.y+(e.rotation==90?xx:e.rotation==180?-yy:e.rotation==270?-xx:yy);
                const int px=e.x+(e.rotation==90?-yy:e.rotation==180?-xx:e.rotation==270?yy:xx);
                left=std::min(left,px-1);right=std::max(right,px+2);
                top=std::min(top,py-1);bottom=std::max(bottom,py+2);
            }
            return true;
        });if(!ok)return false;
    }else if(e.kind==COVER_LINE){top=std::min(e.y,e.y2);bottom=std::max(e.y,e.y2)+1;left=std::min(e.x,e.x2);right=std::max(e.x,e.x2)+1;}
    else if(e.kind==COVER_RECT){top=e.y;bottom=e.y+e.height;left=e.x;right=e.x+e.width;}
    else if (e.kind == COVER_LOGO) {
        const auto logo = cover_logo_geometry(ui_layout(d.width(), d.height()), e.logo_scale, e.stroke);
        top = e.y + logo.top;
        bottom = e.y + logo.bottom;
        left = e.x + logo.left;
        right = e.x + logo.right;
    }
    else {top=e.y-e.radius;bottom=e.y+e.radius+1;left=e.x-e.radius;right=e.x+e.radius+1;}
    const CoverBounds box{left, top, right, bottom};
    if (e.kind != COVER_TEXT && e.paint >= 0) {
        cover_fill_background(d, e, box);
        CoverSolid<Display> solid{d, (uint8_t)e.paint};
        boot_cover_shape(solid, e);
        return true;
    }
    return cover_draw_mask(d, e, box, [&](CoverMask& mask) {
        if (e.kind == COVER_TEXT) return boot_cover_text_draw(mask, e);
        boot_cover_shape(mask, e);
        return true;
    }, allocate);
}
