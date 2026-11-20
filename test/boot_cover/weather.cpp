#include "reader_weather_data.h"

#include <cassert>
#include <cJSON.h>
#include <cmath>
#include <cstdio>
#include <limits>

int main() {
    assert(weather_location_valid({31.23, 121.47}));
    assert(weather_location_valid({0, 0}));
    assert(!weather_location_valid({91, 0}));
    assert(!weather_location_valid({0, 181}));
    assert(!weather_location_valid({std::numeric_limits<double>::quiet_NaN(), 0}));

    auto* json = cJSON_Parse(R"({
        "current":{"time":1795080600,"temperature_2m":8.7,"weather_code":2,"is_day":0},
        "hourly":{"time":[1795078800,1795082400,1795086000],"temperature_2m":[8.5,null,7.0]},
        "daily":{"time":[1795017600,1795104000,1795190400],"temperature_2m_min":[5,9,7],
                 "temperature_2m_max":[12,8,14],"weather_code":[2,61,null]}
    })");
    WeatherForecast forecast{};
    assert(weather_parse_forecast(json, forecast));
    assert(std::abs(forecast.current.temperature - 8.7f) < 0.001f);
    assert(!forecast.current.daytime && forecast.current.code == 2);
    assert(forecast.hourly[1].time == 1795082400 && forecast.hourly[1].temperature == WEATHER_MISSING);
    assert(forecast.hourly[2].temperature == 7.0f && forecast.hourly[3].time == 0);
    assert(forecast.daily[0].low == 5 && forecast.daily[0].high == 12);
    assert(forecast.daily[1].low == WEATHER_MISSING && forecast.daily[1].code == 61);
    assert(forecast.daily[2].high == 14 && forecast.daily[2].code == -1);
    cJSON_Delete(json);
    assert(!weather_parse_forecast(nullptr, forecast));
    assert(forecast.current.time == 1795080600);

    WeatherAir air{};
    json = cJSON_Parse(R"({"current":{"time":1795080600,"pm2_5":0}})");
    assert(weather_parse_air(json, air) && air.pm25 == 0);
    cJSON_Delete(json);
    json = cJSON_Parse(R"({"current":{"time":1795080600,"pm2_5":null}})");
    assert(!weather_parse_air(json, air) && air.time == 1795080600);
    cJSON_Delete(json);
    json = cJSON_Parse(R"({"current":{"time":1795080600.5,"pm2_5":20}})");
    assert(!weather_parse_air(json, air));
    cJSON_Delete(json);
    puts("PASS weather: location bounds, arrays, null gaps, optional codes and independent PM2.5");
}
