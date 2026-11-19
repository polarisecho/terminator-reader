#include "boot_cover_format.h"
#include "boot_cover_raster.h"
#include "reader_cover_log.h"
#include <vector>
#include <assert.h>
#include <limits.h>
#include <stdio.h>
struct Surface {
    int w,h;std::vector<int> pixels;
    Surface(int a,int b):w(a),h(b),pixels(a*b,15){}
    int width(){return w;}int height(){return h;}
    void drawPixel(int x,int y,int color){assert(x>=0&&y>=0&&x<w&&y<h);pixels[y*w+x]=color;}
    void fillRect(int x,int y,int width,int height,int color){for(int j=0;j<height;j++)for(int i=0;i<width;i++)drawPixel(x+i,y+j,color);}
};
void raster_test(){
    for(int kind=COVER_LINE;kind<=COVER_CIRCLE;kind++)for(int fill=0;fill<2;fill++){
        CoverElement e={};e.kind=(CoverKind)kind;e.x=-3;e.y=-2;e.x2=11;e.y2=10;e.width=15;e.height=13;e.radius=9;e.stroke=3;e.fill=fill;
        Surface cropped(8,8),full(40,40);boot_cover_shape(cropped,e);
        e.x+=12;e.y+=12;e.x2+=12;e.y2+=12;boot_cover_shape(full,e);
        for(int y=0;y<8;y++)for(int x=0;x<8;x++)assert(cropped.pixels[y*8+x]==full.pixels[(y+12)*40+x+12]);
    }
    puts("PASS clipped primitives equal crop of full raster; no out-of-bounds writes");
}
int main() {
    raster_test();
    ReaderCoverLog log;
    auto measure = [](const char* line) { return strchr(line, '\n') ? 2 : 1; };
    log.append("connect");
    log.append("connect");
    log.append("download\nwith assets");
    log.retain_page(3, measure);
    assert(log.count==2 && !strcmp(log.lines[0],"connect"));
    log.append("save");
    log.append("complete");
    log.retain_page(3, measure);
    assert(log.count==2 && !strcmp(log.lines[0],"save") && !strcmp(log.lines[1],"complete"));
    log.retain_page(1, measure);
    assert(log.count==1 && !strcmp(log.lines[0],"complete"));
    log.clear();
    for(unsigned i=0;i<=ReaderCoverLog::capacity;++i){
        char line[20];snprintf(line,sizeof(line),"line %u",i);log.append(line);
    }
    assert(log.count==1);
    log.clear();
    assert(log.count==0);
    puts("PASS sync log: full-page reset, wrapped rows, smaller viewport and duplicate suppression");
    BootCover c={}; c.width=825;c.height=1280;c.enabled=true;c.count=1;
    CoverElement& e=c.elements[0];
    e.kind=COVER_RECT;e.x=0;e.y=0;e.width=825;e.height=1280;e.stroke=16;
    assert(boot_cover_geometry_valid(c));
    e.width=INT_MAX;assert(!boot_cover_geometry_valid(c));e.width=825;
    e.x=1;assert(boot_cover_geometry_valid(c));e.x=0;
    e.kind=COVER_CIRCLE;e.x=100;e.y=100;e.radius=100;e.stroke=16;
    assert(boot_cover_geometry_valid(c));e.radius=101;assert(boot_cover_geometry_valid(c));
    e.kind=COVER_LINE;e.x2=824;e.y2=1279;e.stroke=1;
    assert(boot_cover_geometry_valid(c));e.y2=1280;assert(boot_cover_geometry_valid(c));
    e.kind=COVER_TEXT;e.font_size=64;e.font=3;strcpy(e.text,"晨昏线");
    assert(boot_cover_geometry_valid(c));e.text[2]=0;assert(!boot_cover_geometry_valid(c));
    strcpy(e.text,"line\nline");assert(boot_cover_geometry_valid(c));
    strcpy(e.text," ");assert(!boot_cover_geometry_valid(c));
    strcpy(e.text,"test");e.font_size=513;assert(!boot_cover_geometry_valid(c));e.font_size=64;
    c.count=33;assert(!boot_cover_geometry_valid(c));c.count=1;
    c.width=1280;c.height=825;assert(!boot_cover_geometry_valid(c));
    puts("PASS cover geometry: inclusive edges, overflow, portrait, UTF-8 and font bounds");
}
