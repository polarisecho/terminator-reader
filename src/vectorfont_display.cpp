#include "vectorfont.h"
#include "FastEPD.h"

namespace {
struct DisplayTarget { FASTEPD* display; bool monochrome; };
void display_span(void* user, int x, int y, int length, uint8_t color) {
    DisplayTarget& target = *(DisplayTarget*)user;
    // FASTEPD's mono API accepts WHITE=1, while the grayscale API uses 15.
    // Passing 15 to the mono API is interpreted as black, including AA edges.
    if (target.monochrome) color = color <= 5 ? BBEP_BLACK : BBEP_WHITE;
    // FreeType has already clipped the span. FastEPD checks its endpoints once
    // and then uses the rotation-aware fast pixel writer.
    target.display->fillRect(x, y, length, 1, color);
}
}

bool vectorfont_draw_glyph(FASTEPD& display, uint32_t cp, int em, int x, int baseline,
                           uint8_t background) {
    DisplayTarget target = {&display, display.getMode() == BB_MODE_1BPP};
    VectorFontSurface surface{};
    surface.context = &target;
    surface.width = display.width();
    surface.height = display.height();
    surface.span = display_span;
    surface.background = background;
    return vectorfont_draw_glyph(cp, em, x, baseline, surface);
}

bool vectorfont_draw_text(FASTEPD& display, VectorFont font, int size, const char* text,
                          int x, int baseline, VectorFontMetrics* metrics,
                          uint8_t foreground, uint8_t background) {
    DisplayTarget target = {&display, display.getMode() == BB_MODE_1BPP};
    VectorFontSurface surface{};
    surface.context = &target;
    surface.width = display.width();
    surface.height = display.height();
    surface.span = display_span;
    surface.foreground = foreground;
    surface.background = background;
    return vectorfont_draw_text(font, size, text, x, baseline, surface, metrics);
}
