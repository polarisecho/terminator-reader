#include "weather_cover.h"

#include "FastEPD.h"
#include "boot_cover_layer.h"
#include "reader_weather_data.h"
#include "vectorfont.h"
#include <Arduino.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace {
enum class Icon { Unknown, Sun, Moon, PartlyCloudy, Cloud, Fog, Rain, Snow, Storm };

Icon icon_for(int code, bool daytime) {
    switch (code) {
        case 0: case 1: return daytime ? Icon::Sun : Icon::Moon;
        case 2: return Icon::PartlyCloudy;
        case 3: return Icon::Cloud;
        case 45: case 48: return Icon::Fog;
        case 51: case 53: case 55: case 56: case 57:
        case 61: case 63: case 65: case 66: case 67:
        case 80: case 81: case 82: return Icon::Rain;
        case 71: case 73: case 75: case 77: case 85: case 86: return Icon::Snow;
        case 95: case 96: case 97: case 99: return Icon::Storm;
        default: return Icon::Unknown;
    }
}

const char* description(int code) {
    switch (icon_for(code, true)) {
        case Icon::Sun: return "晴";
        case Icon::PartlyCloudy: return "多云";
        case Icon::Cloud: return "阴";
        case Icon::Fog: return "雾";
        case Icon::Rain: return "有雨";
        case Icon::Snow: return "有雪";
        case Icon::Storm: return "雷暴";
        default: return "";
    }
}

struct Point { int x, y; };

void stroke_line(CoverMask& mask, int x, int y, int x2, int y2, int thickness,
                 int gray = 0, bool dashed = false) {
    const int dx = std::abs(x2 - x), dy = -std::abs(y2 - y);
    const int sx = x < x2 ? 1 : -1, sy = y < y2 ? 1 : -1;
    int error = dx + dy, step = 0;
    for (;;) {
        if (!dashed || (step / (3 * thickness)) % 2 == 0) {
            if (thickness == 1) mask.drawPixel(x, y, gray);
            else mask.fillRect(x - thickness / 2, y - thickness / 2, thickness, thickness, gray);
        }
        if (x == x2 && y == y2) break;
        const int twice = error * 2;
        if (twice >= dy) { error += dy; x += sx; }
        if (twice <= dx) { error += dx; y += sy; }
        ++step;
    }
}

void draw_icon(CoverMask& mask, Icon icon, int x, int y, int size) {
    if (icon == Icon::Unknown || size < 12) return;
    const int stroke = std::max(2, size / 12);
    auto point = [&](int xx, int yy) { return Point{x + xx * size / 24, y + yy * size / 24}; };
    auto line = [&](int ax, int ay, int bx, int by) {
        const Point a = point(ax, ay), b = point(bx, by);
        stroke_line(mask, a.x, a.y, b.x, b.y, stroke);
    };
    auto arc = [&](float cx, float cy, float rx, float ry, float start, float end) {
        const float unit = size / 24.0f;
        cover_draw_arc(x + cx * unit, y + cy * unit, rx * unit, ry * unit, start, end,
            [&](int ax, int ay, int bx, int by) { stroke_line(mask, ax, ay, bx, by, stroke); });
    };
    if (icon == Icon::Sun) {
        arc(12, 12, 5, 5, 0, 360);
        for (const Point v : {Point{0,1}, {0,-1}, {1,0}, {-1,0}, {1,1}, {-1,-1}, {1,-1}, {-1,1}}) {
            const int edge = v.x && v.y ? 5 : 7;
            line(12 + v.x * edge, 12 + v.y * edge,
                 12 + v.x * (edge + 2), 12 + v.y * (edge + 2));
        }
        return;
    }
    if (icon == Icon::Moon) {
        arc(11, 12, 9, 9, -67.5, -333.6);
        arc(19, 9, 7, 7, -130.6, -270.5);
        return;
    }
    if (icon == Icon::Fog) {
        line(5, 8, 18, 8);
        line(2, 13, 22, 13);
        line(5, 18, 19, 18);
        return;
    }
    if (icon == Icon::PartlyCloudy) {
        arc(7, 8, 3.5, 3.5, 167, 290);
        line(7, 2, 7, 3);
        line(2, 4, 3, 5);
        line(1, 8, 2, 8);
    }
    arc(6, 13, 4, 4, 90, 270);
    line(6, 9, 8, 9);
    arc(12.5, 10, 5, 5, 192, 348);
    line(17, 9, 19, 9);
    arc(19, 13, 4, 4, -90, 90);
    line(6, 17, 19, 17);
    if (icon == Icon::Rain) {
        for (int i : {7, 13, 19}) line(i, 18, i - 2, 22);
    } else if (icon == Icon::Snow) {
        for (int i : {7, 13, 19}) {
            line(i - 1, 19, i + 1, 21);
            line(i + 1, 19, i - 1, 21);
        }
    } else if (icon == Icon::Storm) {
        line(13, 17, 10, 20); line(10, 20, 14, 20); line(14, 20, 12, 23);
    }
}

void label(CoverMask& mask, const char* value, int size, int x, int baseline,
           int width, bool center = false) {
    if (!*value || width < 1) return;
    const int extra_ink = size >= 36 ? 2 : 1;
    width -= extra_ink;
    if (width < 1) return;
    VectorFontMetrics metrics;
    if (!vectorfont_measure_text(VECTORFONT_AUTO, size, value, &metrics)) return;
    const int ink_width = metrics.right - metrics.left;
    if (ink_width > width) {
        size = std::max(8, size * width / ink_width - 1);
        if (!vectorfont_measure_text(VECTORFONT_AUTO, size, value, &metrics) ||
            metrics.right - metrics.left > width) return;
    }
    const int offset = center ? (width - metrics.right + metrics.left) / 2 : 0;
    VectorFontSurface surface;
    surface.context = &mask;
    surface.width = mask.width();
    surface.height = mask.height();
    surface.span = [](void* context, int px, int py, int length, uint8_t gray) {
        static_cast<CoverMask*>(context)->fillRect(px, py, length, 1, gray);
    };
    const int left = x + offset - metrics.left;
    vectorfont_draw_text(VECTORFONT_AUTO, size, value, left, baseline, surface);
    vectorfont_draw_text(VECTORFONT_AUTO, size, value, left + extra_ink, baseline, surface);
}

void date_label(char* text, size_t size, uint64_t civil_time, const char* format) {
    const time_t stamp = static_cast<time_t>(civil_time);
    tm date = {};
    if (gmtime_r(&stamp, &date)) strftime(text, size, format, &date);
    else text[0] = '\0';
}

uint64_t civil(uint32_t timestamp) {
    return timestamp ? static_cast<uint64_t>(timestamp) + WEATHER_UTC_OFFSET : 0;
}

bool aged(uint64_t now, uint32_t timestamp, uint32_t seconds) {
    return now > civil(timestamp) + seconds;
}

void current_card(CoverMask& display, const CoverElement& e, const WeatherSnapshot& snapshot,
                  uint64_t now, int padding, int font) {
    const auto& forecast = snapshot.forecast;
    const auto& current = forecast.current;
    const int x = e.x + padding;
    const int width = e.width - 2 * padding;
    char text[96];
    if (current.time) {
        char stamp[24];
        date_label(stamp, sizeof(stamp), civil(current.time), "%m-%d %H:%M");
        snprintf(text, sizeof(text), "%s天气  %s", aged(now, current.time, 7200) ? "缓存" : "当前", stamp);
    } else {
        snprintf(text, sizeof(text), "暂无当前天气");
    }
    label(display, text, font, x, e.y + e.height * 20 / 100, width);

    if (current.time) {
        const int size = std::min(e.height / 3, e.width / 6);
        const int top = e.y + e.height * 25 / 100;
        const Icon icon = icon_for(current.code, current.daytime);
        draw_icon(display, icon, x, top, size);
        const int indent = icon == Icon::Unknown ? 0 : size + padding;
        snprintf(text, sizeof(text), "%.1f°C  %s", current.temperature, description(current.code));
        label(display, text, size, x + indent, top + size * 4 / 5, width - indent);
    }

    for (const auto& day : forecast.daily) {
        if (!day.time || civil(day.time) / 86400 != now / 86400 ||
            day.low == WEATHER_MISSING || day.high == WEATHER_MISSING) continue;
        snprintf(text, sizeof(text), "今日  %.0f～%.0f°C", day.low, day.high);
        label(display, text, font, x, e.y + e.height * 70 / 100, width);
        break;
    }

    const auto& air = snapshot.air;
    if (air.time && !aged(now, air.time, 6 * 3600)) {
        char stamp[16];
        date_label(stamp, sizeof(stamp), civil(air.time), "%H:%M");
        snprintf(text, sizeof(text), "PM2.5  %.0f μg/m³  %s", air.pm25, stamp);
    } else {
        snprintf(text, sizeof(text), "PM2.5  暂无数据");
    }
    label(display, text, font, x, e.y + e.height * 85 / 100, width);
    label(display, "Open-Meteo / CAMS", std::max(15, font * 3 / 4), x, e.y + e.height - padding / 3, width);
}

struct ChartPoint {
    uint64_t time = 0;
    float high = WEATHER_MISSING, low = WEATHER_MISSING;
    int code = -1;
};

void trend_card(CoverMask& display, const CoverElement& e, const WeatherForecast& forecast,
                uint64_t now, int padding, int font) {
    const bool daily = e.kind == COVER_WEATHER_DAILY;
    const int count = cover_weather_count(e);
    const uint32_t step = daily ? 86400 : 3600;
    const uint64_t start = (now / step) * step;
    ChartPoint points[24];
    float minimum = 100, maximum = -120;
    for (int i = 0; i < count; ++i) {
        auto& point = points[i];
        point.time = start + i * step;
        if (daily) {
            for (const auto& sample : forecast.daily) {
                if (civil(sample.time) != point.time) continue;
                point.low = sample.low;
                point.high = sample.high;
                point.code = sample.code;
                break;
            }
        } else {
            for (const auto& sample : forecast.hourly) {
                if (civil(sample.time) != point.time) continue;
                point.high = sample.temperature;
                break;
            }
        }
        for (float value : {point.low, point.high}) {
            if (value == WEATHER_MISSING) continue;
            minimum = std::min(minimum, value);
            maximum = std::max(maximum, value);
        }
    }

    const int w = e.width - padding * 2;
    char title[64];
    snprintf(title, sizeof(title), daily ? "今起 %d 天  高温 / 低温 (°C)" : "今起 %d 小时  气温 (°C)", count);
    label(display, title, font, e.x + padding, e.y + e.height * 18 / 100, w);
    label(display, "Open-Meteo", std::max(15, font * 3 / 4), e.x + padding, e.y + e.height - padding / 3, w);
    if (minimum > maximum) {
        label(display, "暂无可用预报", font, e.x + padding, e.y + e.height / 2, w, true);
        return;
    }
    minimum -= std::max(1.0f, (2.0f - (maximum - minimum)) / 2);
    maximum += 1;

    const int inset = std::min(w / 4, std::max(24, font * 3 / 2));
    const int plot_width = w - 2 * inset;
    const int spacing = plot_width / (count - 1);
    const int top = e.y + e.height * 36 / 100;
    const int bottom = e.y + e.height * (daily ? 57 : 69) / 100;
    auto column = [&](int i) { return e.x + padding + inset + i * plot_width / (count - 1); };
    auto row = [&](float value) {
        return bottom - static_cast<int>(std::lround((bottom - top) * (value - minimum) / (maximum - minimum)));
    };
    for (int percent : {0, 50, 100}) {
        const int y = top + (bottom - top) * percent / 100;
        stroke_line(display, column(0), y, column(count - 1), y, 1, 8);
    }
    const int stroke = std::max(3, std::min(8, font / 6));
    for (int series = 0; series < (daily ? 2 : 1); ++series) {
        int previous_y = -1;
        for (int i = 0; i < count; ++i) {
            const float value = series ? points[i].low : points[i].high;
            if (value == WEATHER_MISSING) {
                previous_y = -1;
                continue;
            }
            const int y = row(value);
            if (previous_y >= 0)
                stroke_line(display, column(i - 1), previous_y, column(i), y, stroke, 0, series != 0);
            CoverElement dot{};
            dot.kind = COVER_CIRCLE; dot.fill = true; dot.stroke = 1;
            dot.x = column(i); dot.y = y; dot.radius = std::max(3, stroke);
            boot_cover_shape(display, dot);
            previous_y = y;
        }
    }
    const int small = std::max(18, font * 9 / 10);
    const int label_stride = std::max(1, (small * 3 + spacing - 1) / spacing);
    for (int i = 0; i < count; ++i) {
        const auto& p = points[i];
        const bool show_label = daily || i % label_stride == 0;
        const int label_width = spacing * (daily ? 1 : label_stride);
        const int text_width = std::min(label_width,
            2 * std::min(column(i) - e.x - 2, e.x + e.width - column(i) - 2));
        const int x = column(i) - text_width / 2;
        char text[20];
        for (int series = 0; show_label && series < (daily ? 2 : 1); ++series) {
            const float value = series ? p.low : p.high;
            if (value == WEATHER_MISSING || (series && p.low == p.high)) continue;
            snprintf(text, sizeof(text), "%.0f°", value);
            const int baseline = series ? row(value) + small : row(value) - stroke - 2;
            label(display, text, small, x, baseline, text_width, true);
        }
        if (daily) {
            const int size = std::min(spacing / 2, e.height / 9);
            draw_icon(display, icon_for(p.code, true), column(i) - size / 2,
                      e.y + e.height * 68 / 100, size);
        }
        if (show_label) {
            date_label(text, sizeof(text), p.time, daily ? "%m-%d" : "%H:%M");
            label(display, text, small, x, e.y + e.height * 89 / 100, text_width, true);
        }
    }
}
}

bool weather_cover_draw(FASTEPD& display, const CoverElement& e,
                        const WeatherSnapshot& snapshot, uint64_t now, bool configured) {
    if (!now) now = civil(snapshot.forecast.current.time ? snapshot.forecast.current.time : snapshot.air.time);
    const int padding = std::max(8, std::min(e.width, e.height) / 16);
    const int font = std::max(20, std::min(e.height / 8, 68));
    return cover_draw_mask(display, e, {e.x, e.y, e.x + e.width, e.y + e.height}, [&](CoverMask& mask) {
        if (!configured) {
            const int left = e.x + padding, width = e.width - 2 * padding;
            label(mask, "暂无定位", font, left, e.y + e.height * 42 / 100, width, true);
            label(mask, "请在本地连接的设备设置中配置", std::max(16, font * 3 / 4),
                  left, e.y + e.height * 68 / 100, width, true);
        } else if (e.kind == COVER_WEATHER_NOW) current_card(mask, e, snapshot, now, padding, font);
        else trend_card(mask, e, snapshot.forecast, now, padding, font);
        return true;
    }, ps_malloc);
}
