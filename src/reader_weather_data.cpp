#include "reader_weather_data.h"

#include <cJSON.h>
#include <cmath>

namespace {
const cJSON* member(const cJSON* json, const char* key) {
    return cJSON_GetObjectItemCaseSensitive(json, key);
}

const cJSON* at(const cJSON* json, const char* key, int index) {
    return cJSON_GetArrayItem(member(json, key), index);
}

double bounded(const cJSON* item, double minimum, double maximum, double fallback) {
    return cJSON_IsNumber(item) && item->valuedouble >= minimum &&
        item->valuedouble <= maximum ? item->valuedouble : fallback;
}

uint32_t timestamp(const cJSON* item) {
    const double value = bounded(item, 1577836800.0, 4102444799.0, 0);
    return std::floor(value) == value ? static_cast<uint32_t>(value) : 0;
}

float temperature(const cJSON* item) {
    return bounded(item, -120, 100, WEATHER_MISSING);
}

int16_t code(const cJSON* item) {
    const double value = bounded(item, 0, 99, -1);
    return std::floor(value) == value ? static_cast<int16_t>(value) : -1;
}
}

bool weather_location_valid(const WeatherLocation& location) {
    return location.latitude >= -90 && location.latitude <= 90 &&
           location.longitude >= -180 && location.longitude <= 180;
}

bool weather_parse_forecast(const cJSON* root, WeatherForecast& forecast) {
    const auto* current = member(root, "current");
    const uint32_t time = timestamp(member(current, "time"));
    const float value = temperature(member(current, "temperature_2m"));
    if (!time || value == WEATHER_MISSING) return false;
    forecast.current = {time, value, code(member(current, "weather_code")),
                        bounded(member(current, "is_day"), 0, 1, 1) != 0};

    const auto* hourly = member(root, "hourly");
    for (int i = 0; i < WEATHER_HOURS; ++i) {
        forecast.hourly[i] = {timestamp(at(hourly, "time", i)),
                              temperature(at(hourly, "temperature_2m", i))};
    }
    const auto* daily = member(root, "daily");
    for (int i = 0; i < WEATHER_DAYS; ++i) {
        auto& day = forecast.daily[i];
        day = {timestamp(at(daily, "time", i)), temperature(at(daily, "temperature_2m_min", i)),
               temperature(at(daily, "temperature_2m_max", i)), code(at(daily, "weather_code", i))};
        if (day.low != WEATHER_MISSING && day.high != WEATHER_MISSING && day.low > day.high)
            day.low = day.high = WEATHER_MISSING;
    }
    return true;
}

bool weather_parse_air(const cJSON* root, WeatherAir& air) {
    const auto* current = member(root, "current");
    const uint32_t time = timestamp(member(current, "time"));
    const float value = bounded(member(current, "pm2_5"), 0, 10000, WEATHER_MISSING);
    if (!time || value == WEATHER_MISSING) return false;
    air = {time, value};
    return true;
}
