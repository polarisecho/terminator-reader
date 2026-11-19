#pragma once
#include "boot_cover_format.h"
#include <algorithm>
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
    } else if(e.kind==COVER_CIRCLE){
        if(e.x+e.radius<0||e.y+e.radius<0||e.x-e.radius>=d.width()||e.y-e.radius>=d.height())return;
        for(int n=0;n<(e.fill?1:e.stroke);++n){
            int x=e.radius-n,y=0,err=1-x;
            while(x>=y){
                if(e.fill){span(e.x-x,e.y+y,e.x+x);span(e.x-x,e.y-y,e.x+x);span(e.x-y,e.y+x,e.x+y);span(e.x-y,e.y-x,e.x+y);}
                else {pixel(e.x+x,e.y+y);pixel(e.x-x,e.y+y);pixel(e.x+x,e.y-y);pixel(e.x-x,e.y-y);pixel(e.x+y,e.y+x);pixel(e.x-y,e.y+x);pixel(e.x+y,e.y-x);pixel(e.x-y,e.y-x);}
                ++y;if(err<0)err+=2*y+1;else{--x;err+=2*(y-x)+1;}
            }
        }
    }
}
