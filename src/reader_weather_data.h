#pragma once

#include <stdint.h>

struct cJSON;

constexpr int WEATHER_HOURS = 36;
constexpr int WEATHER_DAYS = 7;
constexpr int WEATHER_UTC_OFFSET = 8 * 3600; // The reader RTC stores Beijing civil time.
constexpr float WEATHER_MISSING = -999.0f;

struct WeatherLocation {
    double latitude, longitude;
};

struct WeatherReading {
    uint32_t time;
    float temperature;
    int16_t code;
    bool daytime;
};

struct WeatherDay {
    uint32_t time;
    float low, high;
    int16_t code;
};

struct WeatherHour {
    uint32_t time;
    float temperature;
};

struct WeatherForecast {
    WeatherReading current;
    WeatherHour hourly[WEATHER_HOURS];
    WeatherDay daily[WEATHER_DAYS];
};

struct WeatherAir {
    uint32_t time;
    float pm25;
};

struct WeatherSnapshot {
    WeatherForecast forecast;
    WeatherAir air;
};

bool weather_location_valid(const WeatherLocation& location);
bool weather_parse_forecast(const cJSON* root, WeatherForecast& forecast);
bool weather_parse_air(const cJSON* root, WeatherAir& air);
