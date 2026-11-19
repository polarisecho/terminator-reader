#include "boot_cover_text.h"
#include "boot_cover_layer.h"
#include <assert.h>
#include <vector>
#include <tuple>
#include <stdio.h>
static int raster_calls=0;
static bool antialias=false;
// Deterministic glyph raster isolates layout and coordinate transforms from font files.
bool vectorfont_measure_text(VectorFont,int size,const char* text,VectorFontMetrics* m){
    *m={};for(const unsigned char* p=(const unsigned char*)text;*p;++p)if((*p&0xc0)!=0x80)m->advance+=size/2;
    m->has_ink=*text;m->left=0;m->right=m->advance;m->top=-size;m->bottom=0;
    return true;
}
bool vectorfont_draw_text(VectorFont f,int size,const char* text,int x,int y,const VectorFontSurface& s,VectorFontMetrics* m){
    ++raster_calls;
    VectorFontMetrics metrics;vectorfont_measure_text(f,size,text,&metrics);if(m)*m=metrics;
    for(int yy=y-size;yy<y;++yy)for(int xx=x;xx<x+metrics.advance;++xx)
        if(xx>=0&&yy>=0&&xx<s.width&&yy<s.height)s.span(s.context,xx,yy,1,antialias?(xx+yy)%15:0);
    return true;
}
struct Display {
    std::vector<int> pixels=std::vector<int>(40*30,15);
    int width(){return 40;}int height(){return 30;}
    void drawPixel(int x,int y,int c){assert(x>=0&&y>=0&&x<40&&y<30);pixels[y*40+x]=c;}
};
struct PackedDisplay {
    uint8_t data[40*30/2];int angle=0;
    PackedDisplay(){memset(data,0x88,sizeof(data));}
    int width(){return angle%180?30:40;}int height(){return angle%180?40:30;}
    void fillRect(int x,int y,int w,int h,int c){for(int yy=y;yy<y+h;++yy)for(int xx=x;xx<x+w;++xx)drawPixel(xx,yy,c);}
    int getRotation(){return angle;}uint8_t* currentBuffer(){return data;}
    void drawPixel(int x,int y,int color){
        assert(x>=0&&y>=0&&x<width()&&y<height());int nx=x,ny=y;
        if(angle==90){nx=y;ny=width()-1-x;}if(angle==180){nx=width()-1-x;ny=height()-1-y;}if(angle==270){nx=height()-1-y;ny=x;}
        int i=ny*20+nx/2;data[i]=(nx&1)?(data[i]&0xf0)|color:(data[i]&15)|(color<<4);
    }
};
void layer_test(){
    for(int rotation:{0,90,180,270}){
        PackedDisplay d;d.angle=rotation;CoverElement e={};e.kind=COVER_CIRCLE;e.x=15;e.y=15;e.radius=9;e.stroke=3;e.fill=true;e.paint=-1;
        assert(boot_cover_layer(d,e));assert(cover_read_gray(d,15,15)==7);assert(cover_read_gray(d,0,0)==8);
        assert(boot_cover_layer(d,e));for(auto byte:d.data)assert(byte==0x88);
        e.kind=COVER_RECT;e.x=0;e.y=0;e.width=4;e.height=4;e.paint=15;e.stroke=1;
        assert(boot_cover_layer(d,e));assert(cover_read_gray(d,1,1)==15);
        e.paint=3;assert(boot_cover_layer(d,e));assert(cover_read_gray(d,1,1)==3);
        e.paint=-1;assert(boot_cover_layer(d,e));assert(cover_read_gray(d,1,1)==12);
    }
    assert(cover_blend(3,15,0)==3);assert(cover_blend(3,-1,15)==12);
    assert(cover_blend(3,15,8)==9);
    puts("PASS layer colors: black/white/gray, double-invert restore, no circle double hits, alpha blend, four framebuffer rotations");
}
struct LargeDisplay {
    uint8_t data[160*320/2];
    LargeDisplay(){for(size_t i=0;i<sizeof(data);++i)data[i]=(uint8_t)i;}
    int width(){return 160;}int height(){return 320;}int getRotation(){return 0;}
    uint8_t* currentBuffer(){return data;}
    void drawPixel(int x,int y,int c){assert(x>=0&&x<160&&y>=0&&y<320);size_t i=y*80+x/2;data[i]=x&1?(data[i]&240)|c:(data[i]&15)|(c<<4);}
    void fillRect(int x,int y,int w,int h,int c){for(int yy=y;yy<y+h;++yy)for(int xx=x;xx<x+w;++xx)drawPixel(xx,yy,c);}
};
static int allocations=0;
void* counted_alloc(size_t n){++allocations;return malloc(n);}
void* limited_alloc(size_t n){++allocations;return n>160*64/2?nullptr:malloc(n);}
void* failed_alloc(size_t){return nullptr;}
void performance_test(){
    antialias=true;
    for(int kind:{COVER_TEXT,COVER_LINE,COVER_RECT,COVER_CIRCLE})
    for(int paint:{-1,0,6,15})for(int angle:{0,90,180,270}){
        CoverElement e={};e.kind=static_cast<decltype(e.kind)>(kind);
        e.x=25;e.y=240;e.x2=155;e.y2=3;e.width=130;e.height=150;e.radius=100;
        e.stroke=4;e.fill=true;e.paint=paint;e.font_size=180;e.rotation=angle;strcpy(e.text,"ab");
        LargeDisplay reference,actual,fallback;
        std::vector<uint8_t> coverage(160*320/2,0);CoverMask mask(160,320,0,320,coverage.data());
        if(kind==COVER_TEXT)assert(boot_cover_text_draw(mask,e));else boot_cover_shape(mask,e);
        for(int y=0;y<320;++y)for(int x=0;x<160;++x){int i=y*160+x;int alpha=(coverage[i/2]>>((i&1)?0:4))&15;
            if(alpha)reference.drawPixel(x,y,cover_blend(cover_read_gray(reference,x,y),paint,alpha));}
        raster_calls=0;allocations=0;assert(boot_cover_layer(actual,e,counted_alloc));
        assert(memcmp(actual.data,reference.data,sizeof(actual.data))==0);
        if(kind==COVER_TEXT)assert(raster_calls==1);
        if(kind!=COVER_TEXT&&paint>=0){assert(allocations==0);assert(boot_cover_layer(fallback,e,failed_alloc));}
        else assert(boot_cover_layer(fallback,e,limited_alloc));
        assert(memcmp(fallback.data,reference.data,sizeof(fallback.data))==0);
    }
    antialias=false;
    puts("PASS optimized layers: pixel equality with full coverage reference, AA/rotation/clipping, zero allocations for solid shapes, one text raster, low-memory fallback");
}
int main(){
    layer_test();
    performance_test();
    CoverElement e={};e.kind=COVER_TEXT;e.font_size=8;e.text_width=20;e.align=1;strcpy(e.text,"ab\na");
    std::vector<std::tuple<int,int>> positions;
    assert(boot_cover_text_layout(e,[&](const char*,int x,int y){positions.emplace_back(x,y);return true;}));
    assert(positions[0]==std::make_tuple(6,0)&&positions[1]==std::make_tuple(8,8));
    e.vertical=true;positions.clear();
    assert(boot_cover_text_layout(e,[&](const char*,int x,int y){positions.emplace_back(x,y);return true;}));
    assert(positions.size()==3&&positions[0]==std::make_tuple(12,0)&&positions[1]==std::make_tuple(12,8)&&positions[2]==std::make_tuple(4,0));
    e.vertical=false;e.align=0;e.text_width=0;e.x=20;e.y=15;strcpy(e.text,"ab");
    Display reference;assert(boot_cover_text_draw(reference,e));
    for(int rotation:{0,90,180,270}){
        e.rotation=rotation;Display actual;assert(boot_cover_text_draw(actual,e));
        Display expected;
        for(int y=0;y<30;++y)for(int x=0;x<40;++x)if(reference.pixels[y*40+x]==0){
            int dx=x-e.x,dy=y-e.y,xx=x,yy=y;
            if(rotation==90){xx=e.x-dy;yy=e.y+dx;}if(rotation==180){xx=e.x-dx;yy=e.y-dy;}if(rotation==270){xx=e.x+dy;yy=e.y-dx;}
            if(xx>=0&&yy>=0&&xx<40&&yy<30)expected.drawPixel(xx,yy,0);
        }
        assert(actual.pixels==expected.pixels);
    }
    puts("PASS text layout: multiline alignment, upright vertical columns, exact 0/90/180/270 pixel transforms");
}
