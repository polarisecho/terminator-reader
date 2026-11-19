#pragma once
#include "boot_cover_format.h"
#include "vectorfont.h"
#include <algorithm>

// Baseline-local layout. Line breaks create lines, or right-to-left vertical columns.
template<class Emit> bool boot_cover_text_layout(const CoverElement& e,Emit emit) {
    char text[193];strcpy(text,e.text);
    char* lines[193];int count=1;lines[0]=text;
    for(char* p=text;*p;++p)if(*p=='\n'){*p=0;lines[count++]=p+1;}
    int width=0;
    if(!e.vertical)for(int i=0;i<count;++i){VectorFontMetrics m;if(!vectorfont_measure_text((VectorFont)e.font,e.font_size,lines[i],&m))return false;width=std::max(width,m.advance);}
    else width=count*e.font_size;
    const int box=e.text_width?e.text_width:width;
    auto offset=[&](int size){return e.align==1?(box-size)/2:e.align==2?box-size:0;};
    for(int i=0;i<count;++i){
        if(!e.vertical){VectorFontMetrics m;if(!vectorfont_measure_text((VectorFont)e.font,e.font_size,lines[i],&m)||!emit(lines[i],offset(m.advance),i*e.font_size))return false;}
        else {
            const char* p=lines[i];int row=0;
            while(*p){const unsigned char c=*p;int n=c<0x80?1:c<0xe0?2:c<0xf0?3:4;char glyph[5]={};memcpy(glyph,p,n);p+=n;
                VectorFontMetrics m;if(!vectorfont_measure_text((VectorFont)e.font,e.font_size,glyph,&m))return false;
                if(!emit(glyph,offset(width)+(count-1-i)*e.font_size+(e.font_size-m.advance)/2,row++*e.font_size))return false;
            }
        }
    }
    return true;
}

// Rotate the output surface, keeping glyph rasterization clipped to the inverse viewport.
template<class Display> bool boot_cover_text_draw(Display& display,const CoverElement& e) {
    struct Target {Display* d;int rotation;};Target target={&display,e.rotation};
    const int w=display.width(),h=display.height();int ox=e.x,oy=e.y;
    if(e.rotation==90){ox=e.y;oy=w-1-e.x;}
    if(e.rotation==180){ox=w-1-e.x;oy=h-1-e.y;}
    if(e.rotation==270){ox=h-1-e.y;oy=e.x;}
    VectorFontSurface surface;surface.context=&target;
    surface.width=e.rotation%180?h:w;surface.height=e.rotation%180?w:h;
    surface.span=[](void* ptr,int x,int y,int length,uint8_t color){
        Target& t=*(Target*)ptr;
        for(int i=0;i<length;++i){int px=x+i,py=y;
            if(t.rotation==90){px=t.d->width()-1-y;py=x+i;}
            if(t.rotation==180){px=t.d->width()-1-x-i;py=t.d->height()-1-y;}
            if(t.rotation==270){px=y;py=t.d->height()-1-x-i;}
            t.d->drawPixel(px,py,color);
        }
    };
    return boot_cover_text_layout(e,[&](const char* text,int x,int y){return vectorfont_draw_text((VectorFont)e.font,e.font_size,text,ox+x,oy+y,surface);});
}
