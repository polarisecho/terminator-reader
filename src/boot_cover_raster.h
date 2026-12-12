#pragma once
#include "boot_cover_format.h"
#include <algorithm>
#include <cmath>
#include <stdlib.h>
// Clip pixels/spans, not the geometry: cropping an outline must not create a new edge.
template<class Display> void boot_cover_shape(Display& d,const CoverElement& e) {
    auto pixel=[&](int x,int y){if(x>=0&&y>=0&&x<d.width()&&y<d.height())d.drawPixel(x,y,0);};
    auto span=[&](int x,int y,int right){
        if(y<0||y>=d.height())return;
        x=std::max(0,x);right=std::min(d.width()-1,right);
        if(x<=right)d.fillRect(x,y,right-x+1,1,0);
    };
    if(e.kind==COVER_LINE){
        int x=e.x,y=e.y,dx=abs(e.x2-x),dy=-abs(e.y2-y);
        int sx=x<e.x2?1:-1,sy=y<e.y2?1:-1,err=dx+dy;
        for(;;){pixel(x,y);if(x==e.x2&&y==e.y2)break;int twice=2*err;
            if(twice>=dy){err+=dy;x+=sx;}if(twice<=dx){err+=dx;y+=sy;}}
    } else if(e.kind==COVER_RECT){
        const int right=e.x+e.width-1,bottom=e.y+e.height-1;
        for(int y=std::max(0,e.y);y<=std::min(d.height()-1,bottom);++y){
            if(e.fill||y<e.y+e.stroke||y>bottom-e.stroke)span(e.x,y,right);
            else {span(e.x,y,e.x+e.stroke-1);span(right-e.stroke+1,y,right);}
        }
    } else if (e.kind == COVER_LOGO) {
        const auto logo = cover_logo_geometry(ui_layout(d.width(), d.height()), e.logo_scale, e.stroke);
        CoverElement part{};
        part.kind = COVER_CIRCLE;
        part.radius = logo.radius;
        part.stroke = logo.stroke;
        for (int i = 0; i < 3; ++i) {
            if (e.logo_hidden & (1 << i)) continue;
            part.x = e.x + logo.x[i];
            part.y = e.y + logo.y[i];
            boot_cover_shape(d, part);
        }
        if (!(e.logo_hidden & (1 << 3))) {
            part.kind = COVER_RECT;
            part.fill = true;
            part.x = e.x - logo.cross_half;
            part.y = e.y - logo.stroke / 2;
            part.width = 2 * logo.cross_half;
            part.height = logo.stroke;
            boot_cover_shape(d, part);
            part.x = e.x - logo.stroke / 2;
            part.y = e.y - logo.cross_half;
            part.width = logo.stroke;
            part.height = 2 * logo.cross_half;
            boot_cover_shape(d, part);
        }
    } else if(e.kind==COVER_CIRCLE){
        if(e.x+e.radius<0||e.y+e.radius<0||e.x-e.radius>=d.width()||e.y-e.radius>=d.height())return;
        const int inner = e.radius - e.stroke;
        if (e.fill || inner <= 0) {
            int x = e.radius, y = 0, error = 1 - x;
            while (x >= y) {
                span(e.x - x, e.y + y, e.x + x);
                span(e.x - x, e.y - y, e.x + x);
                span(e.x - y, e.y + x, e.x + y);
                span(e.x - y, e.y - x, e.x + y);
                ++y;
                if (error < 0) error += 2 * y + 1;
                else { --x; error += 2 * (y - x) + 1; }
            }
        } else {
            // Fill two spans around the hole so wider rings have no gaps.
            const int first = std::max(0, e.y - e.radius);
            const int last = std::min(d.height() - 1, e.y + e.radius);
            for (int y = first; y <= last; ++y) {
                const int dy = y - e.y;
                const int outside = static_cast<int>(std::sqrt(e.radius * e.radius - dy * dy));
                if (abs(dy) > inner) {
                    span(e.x - outside, y, e.x + outside);
                } else {
                    const int hole = static_cast<int>(std::sqrt(inner * inner - dy * dy));
                    span(e.x - outside, y, e.x - hole - 1);
                    span(e.x + hole + 1, y, e.x + outside);
                }
            }
        }
    }
}

// Outline an open elliptical arc in logical screen coordinates.
template<class Segment>
void cover_draw_arc(float x, float y, float rx, float ry, float start, float end, Segment segment) {
    constexpr float radians_per_degree = 0.01745329252f;
    const int steps = std::max(2, std::min(96, (int)(std::abs(end - start) / 8 + 1)));
    int previous_x = 0, previous_y = 0;
    for (int i = 0; i <= steps; ++i) {
        const float angle = (start + (end - start) * i / steps) * radians_per_degree;
        const int xx = std::lround(x + rx * std::cos(angle));
        const int yy = std::lround(y + ry * std::sin(angle));
        if (i) segment(previous_x, previous_y, xx, yy);
        previous_x = xx;
        previous_y = yy;
    }
}
