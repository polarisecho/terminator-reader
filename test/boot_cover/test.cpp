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
void circle_test() {
    Surface screen(105, 105);
    CoverElement ring = {};
    ring.kind = COVER_CIRCLE;
    ring.x = ring.y = 52;
    ring.radius = 50;
    ring.stroke = 24;
    boot_cover_shape(screen, ring);
    for (int y = 0; y < screen.height(); ++y) for (int x = 0; x < screen.width(); ++x) {
        const int dx = x - ring.x, dy = y - ring.y;
        const int distance = dx * dx + dy * dy;
        assert(screen.pixels[y * screen.width() + x] == (distance > 26 * 26 && distance <= 50 * 50 ? 0 : 15));
    }
    ring.stroke = ring.radius;
    boot_cover_shape(screen, ring);
    assert(screen.pixels[ring.y * screen.width() + ring.x] == 0);
    puts("PASS thick circle ring: continuous outline, transparent center, full radius");
}
void logo_test() {
    CoverElement logo{};
    logo.kind = COVER_LOGO;
    logo.x = 950;
    logo.y = 1000;
    logo.logo_scale = 100;
    logo.stroke = 4;
    constexpr int size = 2070;
    const auto geometry = cover_logo_geometry(UiLayout{size}, logo.logo_scale, logo.stroke);
    assert(geometry.x[0] == 591 && geometry.y[0] == 104);
    assert(geometry.x[1] == -386 && geometry.y[1] == 460);
    assert(geometry.x[2] == -205 && geometry.y[2] == -564);
    assert(geometry.radius == 50 && geometry.cross_half == 25);
    for (int visible = 0; visible < 4; ++visible) {
        Surface display(size, size);
        logo.logo_hidden = COVER_LOGO_PARTS ^ (1 << visible);
        boot_cover_shape(display, logo);
        const auto at = [&](int x, int y) { return display.pixels[y * size + x]; };
        for (int i = 0; i < 3; ++i) {
            const int x = logo.x + geometry.x[i], y = logo.y + geometry.y[i];
            assert(at(x, y) == 15);
            assert(at(x + 46, y) == 15);
            for (int edge = 47; edge <= 50; ++edge) assert(at(x + edge, y) == (visible == i ? 0 : 15));
        }
        for (int dy = -2; dy < 2; ++dy) assert(at(logo.x + 24, logo.y + dy) == (visible == 3 ? 0 : 15));
        assert(at(logo.x + 24, logo.y + 2) == 15);
    }
    const auto enlarged = cover_logo_geometry(UiLayout{size}, 200, logo.stroke);
    assert(enlarged.radius == 100 && enlarged.cross_half == 50 && enlarged.stroke == 8);
    Surface cropped(100, 100);
    logo.x = logo.y = 0;
    logo.stroke = 1;
    logo.logo_hidden = 0;
    boot_cover_shape(cropped, logo);
    assert(cropped.pixels[0] == 0 && cropped.pixels[99] == 15);
    puts("PASS logo geometry: boot angles, shared stroke, independent visibility, scale and clipping");
}
int main() {
    raster_test();
    circle_test();
    logo_test();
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
    e.kind=COVER_CIRCLE;e.x=100;e.y=100;e.radius=100;e.stroke=42;
    assert(boot_cover_geometry_valid(c));e.radius=101;assert(boot_cover_geometry_valid(c));
    e.stroke=e.radius+1;assert(!boot_cover_geometry_valid(c));
    e.kind=COVER_LINE;e.x2=824;e.y2=1279;e.stroke=1;
    assert(boot_cover_geometry_valid(c));e.y2=1280;assert(boot_cover_geometry_valid(c));
    e.kind=COVER_TEXT;e.font_size=64;e.font=3;strcpy(e.text,"晨昏线");
    assert(boot_cover_geometry_valid(c));e.text[2]=0;assert(!boot_cover_geometry_valid(c));
    strcpy(e.text,"line\nline");assert(boot_cover_geometry_valid(c));
    strcpy(e.text," ");assert(!boot_cover_geometry_valid(c));
    strcpy(e.text,"test");e.font_size=513;assert(!boot_cover_geometry_valid(c));e.font_size=64;
    c.count=33;assert(!boot_cover_geometry_valid(c));c.count=1;
    e.time_style=1;assert(cover_is_dynamic(e));e.time_style=0;assert(!cover_is_dynamic(e));
    c.count=3;
    c.elements[0]={};c.elements[1]={};c.elements[2]={};
    e.kind=COVER_WEATHER_NOW;e.x=20;e.y=20;e.width=400;e.height=180;
    auto& hours=c.elements[1];hours.kind=COVER_WEATHER_HOURLY;
    hours.x=305;hours.y=250;hours.width=520;hours.height=200;
    auto& days=c.elements[2];days.kind=COVER_WEATHER_DAILY;
    days.x=50;days.y=1080;days.width=740;days.height=200;
    assert(boot_cover_geometry_valid(c));
    for(int i=0;i<c.count;++i)assert(cover_is_dynamic(c.elements[i]));
    ++hours.x;assert(!boot_cover_geometry_valid(c));--hours.x;
    --days.height;assert(!boot_cover_geometry_valid(c));++days.height;
    assert(cover_weather_count(hours)==8&&cover_weather_count(days)==5);
    hours.forecast_count=24;days.forecast_count=7;assert(boot_cover_geometry_valid(c));
    ++hours.forecast_count;assert(!boot_cover_geometry_valid(c));--hours.forecast_count;
    ++days.forecast_count;assert(!boot_cover_geometry_valid(c));--days.forecast_count;
    e.width=INT_MAX;assert(!boot_cover_geometry_valid(c));e.width=400;
    c.count=1;
    e={};e.kind=COVER_WORKBENCH;e.workbench_kind=VP_DAILY;e.font_size=40;e.width=300;e.workbench_rows=4;
    e.y=c.height-reader_workbench_height(e.workbench_kind,e.font_size,e.workbench_rows);
    assert(cover_is_dynamic(e)&&boot_cover_geometry_valid(c));
    ++e.y;assert(!boot_cover_geometry_valid(c));--e.y;
    e.workbench_rows=9;assert(!boot_cover_geometry_valid(c));e.workbench_rows=4;
    e.width=239;assert(!boot_cover_geometry_valid(c));e.width=300;
    c.width=1280;c.height=825;assert(!boot_cover_geometry_valid(c));
    puts("PASS cover geometry: inclusive edges, overflow, portrait, UTF-8 and font bounds");
}
