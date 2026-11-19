#include "system_text_screens.h"
#include "vectorfont.h"
#include "FastEPD.h"
#include "ui_layout.h"
#include <algorithm>
#include <cmath>
#include <stdint.h>

namespace {
struct BootMark {
    int x[3], y[3];
    int radius, inner_radius, cross_half, cross_stroke;
    int left, top, right, bottom;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
};

BootMark boot_mark(FASTEPD& display) {
    const UiLayout ui = ui_layout(display.width(), display.height());
    BootMark mark{};
    const int orbit = ui.px(600);
    mark.radius = std::max(2, ui.px(50));
    mark.inner_radius = std::min(mark.radius - 1, std::max(1, ui.px(48)));
    mark.cross_half = std::max(1, ui.px(25));
    mark.cross_stroke = std::max(1, ui.px(4));
    for (int i = 0; i < 3; ++i) {
        const float angle = (10.0f + i * 120.0f) * 3.14159265358979323846f / 180.0f;
        mark.x[i] = (int)std::lround(std::cos(angle) * orbit);
        mark.y[i] = (int)std::lround(std::sin(angle) * orbit);
        const int left = mark.x[i] - mark.radius, right = mark.x[i] + mark.radius + 1;
        const int top = mark.y[i] - mark.radius, bottom = mark.y[i] + mark.radius + 1;
        if (!i) { mark.left = left; mark.right = right; mark.top = top; mark.bottom = bottom; }
        else {
            mark.left = std::min(mark.left, left); mark.right = std::max(mark.right, right);
            mark.top = std::min(mark.top, top); mark.bottom = std::max(mark.bottom, bottom);
        }
    }
    return mark;
}

void draw_boot_mark(FASTEPD& display, const BootMark& mark, int top) {
    const int origin_x = (display.width() - mark.width()) / 2 - mark.left;
    const int origin_y = top - mark.top;
    const uint8_t white = display.getMode() == BB_MODE_1BPP ? BBEP_WHITE : 15;
    for (int i = 0; i < 3; ++i) {
        display.fillCircle(origin_x + mark.x[i], origin_y + mark.y[i], mark.radius, 0);
        display.fillCircle(origin_x + mark.x[i], origin_y + mark.y[i], mark.inner_radius, white);
    }
    display.fillRect(origin_x - mark.cross_half, origin_y - mark.cross_stroke / 2,
                     mark.cross_half * 2, mark.cross_stroke, 0);
    display.fillRect(origin_x - mark.cross_stroke / 2, origin_y - mark.cross_half,
                     mark.cross_stroke, mark.cross_half * 2, 0);
}

struct TextLine {
    VectorFont font;
    const char* text;
    int size;
    VectorFontMetrics bounds;

    int width() const { return bounds.right - bounds.left; }
    int height() const { return bounds.bottom - bounds.top; }
};

bool fit_line(TextLine& line, int width, int height) {
    if (width < 1 || height < 1) return false;
    line.size = std::max(1, std::min(4096, line.size));
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (!vectorfont_measure_text(line.font, line.size, line.text, &line.bounds) ||
            !line.bounds.has_ink) return false;
        if (line.width() <= width && line.height() <= height) return true;
        if (line.size == 1) return false;
        const int fit_width = (int)((int64_t)line.size * width / std::max(1, line.width()));
        const int fit_height = (int)((int64_t)line.size * height / std::max(1, line.height()));
        line.size = std::max(1, std::min(line.size - 1, std::min(fit_width, fit_height)));
    }
    return false;
}

bool draw_centered(FASTEPD& display, const TextLine& line, int ink_top) {
    const int x = (display.width() - line.width()) / 2 - line.bounds.left;
    return vectorfont_draw_text(display, line.font, line.size, line.text,
                                 x, ink_top - line.bounds.top);
}
}

bool system_draw_boot_title(FASTEPD& display) {
    const int width = display.width(), height = display.height();
    const int short_side = std::min(width, height);
    const int max_width = width * 3 / 4;
    TextLine chinese{VECTORFONT_CHINESE_1, "晨昏线", short_side / 4, {}};
    TextLine english{VECTORFONT_ENGLISH, "Terminator", short_side / 5, {}};
    // Measure both before painting, so unavailable files can use one clean
    // bitmap fallback page without leaving half of the large title behind.
    if (!fit_line(chinese, max_width, height / 3) ||
        !fit_line(english, max_width, height / 3)) return false;
    const BootMark mark = boot_mark(display);
    const int logo_gap = std::max(12, short_side / 16);
    const int text_gap = std::max(12, short_side / 20);
    const int total_height = mark.height() + logo_gap + chinese.height() + text_gap + english.height();
    const int top = (height - total_height) / 2;
    draw_boot_mark(display, mark, top);
    const int title_top = top + mark.height() + logo_gap;
    return draw_centered(display, chinese, title_top) &&
        draw_centered(display, english, title_top + chinese.height() + text_gap);
}

int system_draw_boot_mark(FASTEPD& display, int top) {
    const BootMark mark = boot_mark(display);
    draw_boot_mark(display, mark, top);
    return top + mark.height();
}

bool system_draw_alarm_clock(FASTEPD& display, const char* time_text) {
    const int width = display.width(), height = display.height();
    const int short_side = std::min(width, height);
    const int max_width = width - std::max(16, width / 20) * 2;
    TextLine clock{VECTORFONT_ENGLISH, time_text, short_side * 3 / 5, {}};
    TextLine label{VECTORFONT_CHINESE_2, "唤醒时间", short_side / 10, {}};
    if (!fit_line(clock, max_width, height / 2) ||
        !fit_line(label, max_width, height / 8)) return false;
    const int clock_top = (height - clock.height()) / 2;
    const int label_top = clock_top - std::max(12, short_side / 20) - label.height();
    return draw_centered(display, label, label_top) &&
        draw_centered(display, clock, clock_top);
}
