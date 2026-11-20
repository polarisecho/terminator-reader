#include "reader_weather.h"
#include "sysmode.h"

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <cJSON.h>
#include <esp_http_client.h>
#include <sys/time.h>

// Use the IDF Mozilla CA bundle, as in the reader's existing HTTPS client.
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);

namespace {
constexpr char storage[] = "reader_weather";
constexpr uint32_t minimum_time = 1577836800;
constexpr uint32_t refresh_seconds = 3600;
constexpr uint32_t retry_ms = 300000;

struct StoredWeather {
    WeatherLocation location;
    WeatherSnapshot data;
};

struct Download {
    StoredWeather result;
    uint32_t generation;
    size_t length;
    bool overflow;
    char body[8192];
};

WeatherLocation location = {};
WeatherSnapshot snapshot = {};
bool configured = false;
bool loaded = false;
bool requested = false;
bool busy = false;
uint32_t generation = 0;
uint32_t last_poll = 0;
uint32_t last_attempt = 0;
bool attempted = false;
QueueHandle_t completed = nullptr;
const char* status = "unset";

bool same_location(const WeatherLocation& a, const WeatherLocation& b) {
    return a.latitude == b.latitude && a.longitude == b.longitude;
}

void load() {
    if (loaded) return;
    loaded = true;
    Preferences prefs;
    if (!prefs.begin(storage, true)) return;
    configured = prefs.getBytesLength("location") == sizeof(location) &&
        prefs.getBytes("location", &location, sizeof(location)) == sizeof(location) &&
        weather_location_valid(location);
    if (configured) {
        StoredWeather saved = {};
        if (prefs.getBytesLength("cache_v1") == sizeof(saved) &&
            prefs.getBytes("cache_v1", &saved, sizeof(saved)) == sizeof(saved) &&
            same_location(location, saved.location)) snapshot = saved.data;
        status = snapshot.forecast.current.time || snapshot.air.time ? "cached" : "waiting";
    }
}

esp_err_t receive(esp_http_client_event_t* event) {
    if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    auto& download = *static_cast<Download*>(event->user_data);
    const size_t size = event->data_len;
    if (size >= sizeof(download.body) - download.length) {
        download.overflow = true;
        return ESP_FAIL;
    }
    memcpy(download.body + download.length, event->data, size);
    download.length += size;
    return ESP_OK;
}

cJSON* fetch(Download& download, const char* endpoint, const char* fields) {
    const auto& coordinates = download.result.location;
    char url[400];
    snprintf(url, sizeof(url), "https://%s?latitude=%.5f&longitude=%.5f"
             "&timezone=Asia%%2FShanghai&timeformat=unixtime&%s",
             endpoint, coordinates.latitude, coordinates.longitude, fields);
    download.length = 0;
    download.overflow = false;
    esp_http_client_config_t config = {};
    config.url = url;
    config.timeout_ms = 6000;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true;
    config.event_handler = receive;
    config.user_data = &download;
    auto client = esp_http_client_init(&config);
    if (!client) return nullptr;
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "Accept-Encoding", "identity");
    const esp_err_t result = esp_http_client_perform(client);
    const int http_status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    download.body[download.length] = '\0';
    Serial.printf("Weather %s: transport=%d HTTP=%d bytes=%u\n",
                  endpoint, static_cast<int>(result), http_status,
                  static_cast<unsigned>(download.length));
    return result == ESP_OK && http_status == 200 && !download.overflow
        ? cJSON_ParseWithOpts(download.body, nullptr, true) : nullptr;
}

void fetch_task(void* argument) {
    auto* download = static_cast<Download*>(argument);
    char fields[190];
    snprintf(fields, sizeof(fields),
        "current=temperature_2m,weather_code,is_day&hourly=temperature_2m"
        "&forecast_hours=%d&daily=temperature_2m_min,temperature_2m_max,weather_code&forecast_days=%d",
        WEATHER_HOURS, WEATHER_DAYS);
    auto* response = fetch(*download, "api.open-meteo.com/v1/forecast", fields);
    weather_parse_forecast(response, download->result.data.forecast);
    cJSON_Delete(response);
    if (WiFi.status() == WL_CONNECTED) {
        response = fetch(*download, "air-quality-api.open-meteo.com/v1/air-quality", "current=pm2_5");
        weather_parse_air(response, download->result.data.air);
        cJSON_Delete(response);
    }
    xQueueSend(completed, &download, portMAX_DELAY);
    vTaskDelete(nullptr);
}

void finish(const Download& download) {
    if (!configured || download.generation != generation) return;
    const auto& result = download.result.data;
    const bool forecast = result.forecast.current.time != 0;
    const bool air = result.air.time != 0;
    status = forecast && air ? "ready" : forecast ? "air_failed" :
        air ? "forecast_failed" : "fetch_failed";
    if (!forecast && !air) return;
    if (forecast) snapshot.forecast = result.forecast;
    if (air) snapshot.air = result.air;
    const StoredWeather saved = {location, snapshot};
    Preferences prefs;
    if (!prefs.begin(storage, false) ||
        prefs.putBytes("cache_v1", &saved, sizeof(saved)) != sizeof(saved)) {
        status = "cache_failed";
    }
}

bool recent(uint32_t now, uint32_t stamp, uint32_t age) {
    return stamp && stamp <= now + 300 && now <= stamp + age;
}
}

bool reader_weather_location(WeatherLocation& out) {
    load();
    if (configured) out = location;
    return configured;
}

bool reader_weather_set_location(const WeatherLocation* next) {
    load();
    if (next && !weather_location_valid(*next)) return false;
    if (!next && !configured) return true;
    if (next && configured && same_location(location, *next)) return true;
    Preferences prefs;
    if (!prefs.begin(storage, false)) return false;
    if (next ? prefs.putBytes("location", next, sizeof(*next)) != sizeof(*next)
             : !prefs.remove("location")) return false;
    ++generation;
    snapshot = {};
    configured = next != nullptr;
    if (next) location = *next;
    // Reject results already in flight for the previous location.
    attempted = false;
    requested = configured;
    status = configured ? "waiting" : "unset";
    return true;
}

const WeatherSnapshot& reader_weather_snapshot() {
    load();
    return snapshot;
}

const char* reader_weather_status() {
    load();
    return status;
}

void reader_weather_request_refresh() {
    load();
    if (configured && !busy) requested = true;
}

void reader_weather_poll() {
    const uint32_t tick = millis();
    if (tick - last_poll < 1000) return;
    last_poll = tick;
    load();
    Download* download = nullptr;
    if (busy && xQueueReceive(completed, &download, 0) == pdTRUE) {
        busy = false;
        finish(*download);
        free(download);
    }
    // Reuse an existing station connection. Cold alarm wakes draw from cache.
    if (!configured || busy || WiFi.status() != WL_CONNECTED || !WiFi.localIP()[0]) return;
    if (attempted && tick - last_attempt < retry_ms && !requested) return;
    const uint64_t rtc = sysmode_rtc_timestamp();
    if (rtc < minimum_time + WEATHER_UTC_OFFSET) return;
    const uint32_t utc = static_cast<uint32_t>(rtc - WEATHER_UTC_OFFSET);
    if (!requested && recent(utc, snapshot.forecast.current.time, refresh_seconds) &&
        recent(utc, snapshot.air.time, 2 * refresh_seconds)) return;

    if (time(nullptr) < minimum_time) {
        const timeval clock = {static_cast<time_t>(utc), 0};
        if (settimeofday(&clock, nullptr) != 0) return;
    }
    requested = false;
    attempted = true;
    last_attempt = tick;
    if (!completed) completed = xQueueCreate(1, sizeof(download));
    if (completed) download = static_cast<Download*>(ps_calloc(1, sizeof(Download)));
    if (download) {
        download->result.location = location;
        download->generation = generation;
        if (xTaskCreate(fetch_task, "reader_weather", 8192, download, 1, nullptr) == pdPASS) {
            busy = true;
            status = "fetching";
            return;
        }
    }
    free(download);
    status = "resource_failed";
}
