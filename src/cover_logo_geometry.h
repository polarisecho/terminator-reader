#pragma once
#include "ui_layout.h"
#include <algorithm>
#include <cmath>

constexpr int COVER_LOGO_ORBIT = 600;
constexpr int COVER_LOGO_RADIUS = 50;
constexpr int COVER_LOGO_CROSS_HALF = 25;
constexpr int COVER_LOGO_MIN_SCALE = 10;
constexpr int COVER_LOGO_MAX_SCALE = 400;
constexpr int COVER_LOGO_PARTS = 15;

enum CoverLogo { COVER_LOGO_FANTASY };

inline void cover_logo_circle_offset(int orbit, int circle, int& x, int& y) {
    const float angle = (10.0f + circle * 120.0f) * 3.14159265358979323846f / 180.0f;
    x = std::lround(std::cos(angle) * orbit);
    y = std::lround(std::sin(angle) * orbit);
}

struct CoverLogoGeometry {
    int x[3], y[3];
    int radius, cross_half, stroke;
    int left, top, right, bottom;
};

inline CoverLogoGeometry cover_logo_geometry(UiLayout ui, int scale, int stroke) {
    const auto scaled = [scale](int pixels) { return std::max(1, (pixels * scale + 50) / 100); };
    CoverLogoGeometry logo{};
    const int orbit = scaled(ui.px(COVER_LOGO_ORBIT));
    logo.radius = std::max(2, scaled(ui.px(COVER_LOGO_RADIUS)));
    logo.cross_half = scaled(ui.px(COVER_LOGO_CROSS_HALF));
    logo.stroke = scaled(stroke);
    logo.left = logo.top = -logo.cross_half;
    logo.right = logo.bottom = logo.cross_half;
    for (int i = 0; i < 3; ++i) {
        cover_logo_circle_offset(orbit, i, logo.x[i], logo.y[i]);
        logo.left = std::min(logo.left, logo.x[i] - logo.radius);
        logo.top = std::min(logo.top, logo.y[i] - logo.radius);
        logo.right = std::max(logo.right, logo.x[i] + logo.radius + 1);
        logo.bottom = std::max(logo.bottom, logo.y[i] + logo.radius + 1);
    }
    return logo;
}
