#include "reader_footer_overlay.h"
#include "FastEPD.h"
#include "utf8font.h"
#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct FooterCanvas {
    uint8_t* pixels = nullptr;
    uint8_t* mask = nullptr;
    bool erasing = false;
    bool inverted = false;
    int logical_w, logical_h, rotation;
    int x, y, w, h;

    void native(int& px, int& py) const {
        const int old_x = px, old_y = py;
        if (rotation == 90) { px = old_y; py = logical_w - 1 - old_x; }
        else if (rotation == 180) { px = logical_w - 1 - old_x; py = logical_h - 1 - old_y; }
        else if (rotation == 270) { px = logical_h - 1 - old_y; py = old_x; }
    }

    void mark(int px, int py, bool black) {
        if (px < 0 || py < 0 || px >= w || py >= h) return;
        const int offset = py * ((w + 7) / 8) + px / 8;
        const uint8_t bit = 0x80 >> (px & 7);
        mask[offset] |= bit;
        if (black) pixels[offset] &= ~bit;
        else pixels[offset] |= bit;
    }
};

FASTEPD* last_display = nullptr;
uint32_t last_serial = 0;
int last_width = 0, last_height = 0, last_rotation = 0, last_font_height = 0;
char last_text[16] = {};

// Font callbacks are synchronous. Only this tiny canvas is exposed to them;
// global font/display mode and both full-page buffers stay untouched.
FooterCanvas* drawing = nullptr;
void footer_pixel(int x, int y, uint8_t color) {
    if (!drawing || color > 5) return;
    drawing->native(x, y);
    x -= drawing->x;
    y -= drawing->y;
    if (drawing->erasing) {
        // Dilate the old ink, not its rectangular bounds. Include diagonals
        // and internal glyph edges; unrelated whitespace stays idle.
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) drawing->mark(x + dx, y + dy, false);
    } else {
        drawing->mark(x, y, !drawing->inverted);
    }
}

}

void reader_footer_overlay(FASTEPD& display, const char* text,
                            const char* previous_if_unknown) {
    if (!text) text = "";
    if (strlen(text) >= sizeof(last_text)) return;
    const FontIndexHeader* header = utf8font_header();
    const int ascii_h = utf8font_footer_ascii_height();
    const int font_h = ascii_h ? ascii_h : (header ? header->glyph_height : 100);
    FooterCanvas canvas;
    canvas.logical_w = display.width();
    canvas.logical_h = display.height();
    canvas.rotation = display.getRotation();
    const bool known = last_display == &display && last_serial == display.fullUpdateSerial() &&
        last_width == canvas.logical_w && last_height == canvas.logical_h &&
        last_rotation == canvas.rotation && last_font_height == font_h;
    const char* previous = known ? last_text : (previous_if_unknown ? previous_if_unknown : "");
    if (!previous[0] && !text[0]) return;
    const int center = canvas.logical_w * 3 / 4;
    int left = center, right = center;
    const char* labels[] = {"SHIFT", "saving", text, previous};
    for (const char* label : labels) {
        const int width = utf8font_measure_footer_text(label);
        const int start = center - width / 2;
        left = min(left, start);
        right = max(right, start + width);
    }
    const int text_y = canvas.logical_h - font_h - 20;
    // One-pixel cleanup margin, plus the full descender area down to the edge.
    left = max(0, left - 1);
    right = min(canvas.logical_w - 1, right + 1);
    int top = max(0, text_y - 1), bottom = canvas.logical_h - 1;
    canvas.native(left, top);
    canvas.native(right, bottom);
    canvas.x = min(left, right);
    canvas.y = min(top, bottom);
    canvas.w = abs(right - left) + 1;
    canvas.h = abs(bottom - top) + 1;
    const size_t size = (size_t)((canvas.w + 7) / 8) * canvas.h;
    canvas.pixels = (uint8_t*)ps_malloc(size * 2);
    if (!canvas.pixels) {
        Serial.printf("reader footer: allocation failed (%u bytes)\n", (unsigned)(size * 2));
        return;
    }
    memset(canvas.pixels, 0xff, size);
    canvas.mask = canvas.pixels + size;
    memset(canvas.mask, 0, size);
    drawing = &canvas;
    bool rendered = true;
    for (int pass = 0; pass < 2 && rendered; ++pass) {
        canvas.erasing = pass == 0;
        const char* label = canvas.erasing ? previous : text;
        int pen = center - utf8font_measure_footer_text(label) / 2;
        for (const char* p = label; *p; ++p) {
            const int advance = utf8font_draw_footer_glyph((uint8_t)*p, pen, text_y,
                                                          font_h, footer_pixel);
            if (!advance) { rendered = false; break; }
            pen += advance;
        }
    }
    drawing = nullptr;
    if (rendered) {
        const int rc = display.partialUpdateRegion(canvas.pixels, canvas.x, canvas.y,
                                                   canvas.w, canvas.h, false, canvas.mask);
        if (rc != BBEP_SUCCESS) Serial.printf("reader footer: update failed rc=%d\n", rc);
        else {
            last_display = &display;
            last_serial = display.fullUpdateSerial();
            last_width = canvas.logical_w;
            last_height = canvas.logical_h;
            last_rotation = canvas.rotation;
            last_font_height = font_h;
            strcpy(last_text, text);
        }
    }
    free(canvas.pixels);
}

namespace {
uint8_t* alarm_saved = nullptr;
int alarm_x, alarm_y, alarm_w, alarm_h;
}
void reader_alarm_footer_discard() { free(alarm_saved); alarm_saved=nullptr; }
bool reader_alarm_footer_restore(FASTEPD& display) {
    if (!alarm_saved) return true;
    if (display.partialUpdateRegion(alarm_saved,alarm_x,alarm_y,alarm_w,alarm_h,false,nullptr)!=BBEP_SUCCESS) return false;
    reader_alarm_footer_discard();
    return true;
}

bool reader_alarm_footer_overlay(FASTEPD& display, const char* battery,
                                 const char* alarm, const char* clock, bool shift) {
    FooterCanvas canvas;
    canvas.logical_w=display.width(); canvas.logical_h=display.height();
    canvas.rotation=display.getRotation(); canvas.inverted=true;
    const int text_y=canvas.logical_h-102;
    const FontIndexHeader* header = utf8font_header();
    const int line_height = utf8font_footer_height(header ? header->glyph_height : 100);
    int x0=0, y0=text_y, x1=canvas.logical_w-1, y1=canvas.logical_h-1;
    canvas.native(x0,y0); canvas.native(x1,y1);
    canvas.x=min(x0,x1); canvas.y=min(y0,y1);
    canvas.w=abs(x1-x0)+1; canvas.h=abs(y1-y0)+1;
    const size_t size=size_t((canvas.w+7)/8)*canvas.h;
    canvas.pixels=(uint8_t*)ps_malloc(size*2);
    if(!canvas.pixels)return false;
    memset(canvas.pixels,0,size);canvas.mask=canvas.pixels+size;memset(canvas.mask,255,size);
    if (!alarm_saved) {
        const uint8_t* visible=display.visibleBuffer();
        if(!visible){free(canvas.pixels);return false;}
        alarm_saved=(uint8_t*)ps_malloc(size);
        if(!alarm_saved){free(canvas.pixels);return false;}
        memset(alarm_saved,255,size);
        const int native_width=(canvas.rotation==90||canvas.rotation==270)?canvas.logical_h:canvas.logical_w;
        for(int y=0;y<canvas.h;++y)for(int x=0;x<canvas.w;++x){
            const int nx=canvas.x+x,ny=canvas.y+y;
            if(!(visible[ny*(native_width/8)+nx/8]&(0x80>>(nx&7))))
                alarm_saved[y*((canvas.w+7)/8)+x/8]&=~(0x80>>(x&7));
        }
        alarm_x=canvas.x;alarm_y=canvas.y;alarm_w=canvas.w;alarm_h=canvas.h;
    }
    drawing=&canvas;
    const char* labels[]={battery,alarm,clock,shift?"SHIFT":""};
    const int positions[]={5,(canvas.logical_w-utf8font_measure_footer_text(alarm))/2,
        canvas.logical_w-utf8font_measure_footer_text(clock)-5,
        canvas.logical_w*3/4-utf8font_measure_footer_text("SHIFT")/2};
    bool ok=true;
    for(int i=0;i<4;++i){
        int pen=positions[i];
        for(const char* p=labels[i];*p;){
            const uint8_t len=utf8_char_length((uint8_t)*p);
            if(!len){ok=false;break;}
            const int advance=utf8font_draw_footer_glyph(decode_utf8_to_codepoint(p,len),
                                                         pen,text_y,line_height,footer_pixel);
            if(!advance){ok=false;break;}
            pen+=advance;p+=len;
        }
    }
    drawing=nullptr;
    if(ok)ok=display.partialUpdateRegion(canvas.pixels,canvas.x,canvas.y,canvas.w,canvas.h,false,canvas.mask)==BBEP_SUCCESS;
    free(canvas.pixels);
    return ok;
}
