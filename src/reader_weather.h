#pragma once

#include "reader_weather_data.h"

bool reader_weather_location(WeatherLocation& location);
bool reader_weather_set_location(const WeatherLocation* location);
const WeatherSnapshot& reader_weather_snapshot();
const char* reader_weather_status();
void reader_weather_request_refresh();
void reader_weather_poll();
