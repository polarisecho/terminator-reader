#pragma once

#include <stdint.h>

class FASTEPD;
struct CoverElement;
struct WeatherSnapshot;

bool weather_cover_draw(FASTEPD& display, const CoverElement& element,
                        const WeatherSnapshot& snapshot, uint64_t civil_time, bool configured);
