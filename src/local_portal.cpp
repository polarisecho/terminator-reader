#include "local_portal.h"

#include "app_image_set.h"
#include "app_settings.h"
#include "boot_cover.h"
#include "cover_image.h"
#include "img.h"
#include "local_network.h"
#include "network_time.h"
#include "reader_alarm.h"
#include "reader_cloud.h"
#include "reader_local_config.h"
#include "reader_storage.h"
#include "reader_weather.h"
#include "sysmode.h"

#include <Arduino.h>
#include <SD_MMC.h>
#include <WebServer.h>
#include <WiFi.h>
#include <cJSON.h>
#include <memory>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

namespace {
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
constexpr char json_type[] = "application/json; charset=utf-8";
constexpr char text_type[] = "text/plain; charset=utf-8";
constexpr size_t image_limit = 4 * 1024 * 1024;
FILE* image_upload = nullptr;
size_t image_bytes = 0;
int image_status = 400;
char image_id[65];

struct PortalSetting {
    const char* name;
    ReaderSetting setting;
};
constexpr PortalSetting settings[] = {
    {"font", ReaderSetting::Font},
    {"footerRight", ReaderSetting::FooterRight},
    {"footerCenter", ReaderSetting::FooterCenter},
    {"footerCenterFormat", ReaderSetting::FooterCenterFormat},
    {"footerBattery", ReaderSetting::FooterBattery},
    {"galleryLayout", ReaderSetting::GalleryLayout},
    {"galleryLinear", ReaderSetting::GalleryLinear},
    {"galleryFullscreen", ReaderSetting::GalleryFullscreen},
    {"galleryNames", ReaderSetting::GalleryNames},
    {"galleryDither", ReaderSetting::GalleryDither},
    {"galleryRefreshThumbnails", ReaderSetting::GalleryRefreshThumbnails},
    {"dailyStats", ReaderSetting::DailyStats},
    {"hideShortRecords", ReaderSetting::HideShortRecords},
    {"autoSync", ReaderSetting::AutoSync},
    {"autoSleep", ReaderSetting::AutoSleep},
    {"sleepMinutes", ReaderSetting::SleepMinutes},
    {"keepBootCover", ReaderSetting::KeepBootCover},
    {"skipBootCover", ReaderSetting::SkipBootCover},
    {"alarmEnabled", ReaderSetting::AlarmEnabled},
    {"offline", ReaderSetting::Offline},
};

bool hotspot_request(WebServer& server) {
    const auto mode = WiFi.getMode();
    return (mode == WIFI_AP || mode == WIFI_AP_STA) &&
           server.client().localIP() == WiFi.softAPIP();
}

void send_json(WebServer& server, const cJSON* data, int status = 200) {
    char* text = cJSON_PrintUnformatted(data);
    server.sendHeader("Cache-Control", "no-store");
    server.send(text ? status : 503, json_type, text ? text : "{}");
    cJSON_free(text);
}

void failure(WebServer& server, int status, const char* message) {
    server.send(status, text_type, message);
}

bool mutation_allowed(WebServer& server) {
    if (server.header("X-Reader-Portal") == "1") return true;
    failure(server, 403, "请从阅读器的本地连接页面操作");
    return false;
}

Json request_json(WebServer& server) {
    Json body(nullptr, cJSON_Delete);
    if (!mutation_allowed(server)) return body;
    const String text = server.arg("plain");
    if (text.length() <= local_portal_body_limit(server.uri()))
        body.reset(cJSON_ParseWithOpts(text.c_str(), nullptr, true));
    if (!cJSON_IsObject(body.get())) {
        body.reset();
        failure(server, 400, "请求格式或长度无效");
    }
    return body;
}

const cJSON* field(const cJSON* object, const char* name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

bool unsigned_field(const cJSON* object, const char* name, uint32_t max, uint32_t& value) {
    const auto* number = field(object, name);
    if (!cJSON_IsNumber(number) || !(number->valuedouble >= 0 && number->valuedouble <= max))
        return false;
    value = static_cast<uint32_t>(number->valuedouble);
    return value == number->valuedouble;
}

void send_state(WebServer& server) {
    const auto network = local_network::status();
    const char* connection = "idle";
    switch (network.attempt) {
        case local_network::ConnectionAttempt::Connecting: connection = "connecting"; break;
        case local_network::ConnectionAttempt::Connected: connection = "connected"; break;
        case local_network::ConnectionAttempt::TimedOut: connection = "failed"; break;
        case local_network::ConnectionAttempt::SaveFailed: connection = "saveFailed"; break;
        default: break;
    }
    Json state(cJSON_CreateObject(), cJSON_Delete);
    int width, height;
    sysmode_portrait_size(width, height);
    cJSON_AddNumberToObject(state.get(), "width", width);
    cJSON_AddNumberToObject(state.get(), "height", height);
    cJSON_AddBoolToObject(state.get(), "hotspot", hotspot_request(server));
    cJSON_AddBoolToObject(state.get(), "connected", network.connected);
    cJSON_AddStringToObject(state.get(), "ssid", network.ssid);
    cJSON_AddStringToObject(state.get(), "ip", network.station_ip);
    cJSON_AddStringToObject(state.get(), "connection", connection);
    cJSON_AddNumberToObject(state.get(), "clock", sysmode_rtc_timestamp());
    cJSON_AddBoolToObject(state.get(), "ntpPending", network_time_pending());
    cJSON_AddBoolToObject(state.get(), "ntpSynced", network_time_succeeded());
    cJSON_AddBoolToObject(state.get(), "cloudEnabled", reader_cloud_configured());
    cJSON_AddStringToObject(state.get(), "cloudEditorUrl", kReaderCloudEditorUrl);
    cJSON_AddBoolToObject(state.get(), "cloudBound", reader_cloud_bound());
    cJSON_AddBoolToObject(state.get(), "cloudBusy", reader_cloud_busy());
    cJSON_AddStringToObject(state.get(), "cloudAccount", reader_cloud_account());
    cJSON_AddNumberToObject(state.get(), "cloudRevision", reader_cloud_revision());
    cJSON_AddBoolToObject(state.get(), "offline", reader_cloud_offline());
    cJSON_AddStringToObject(state.get(), "cloudStatus", reader_cloud_message());
    send_json(server, state.get());
}

void sync_phone_time(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    if (!hotspot_request(server)) {
        failure(server, 409, "局域网连接使用网络授时");
        return;
    }
    uint32_t utc;
    tm local = {};
    if (!unsigned_field(body.get(), "utc", 4102415999UL, utc) || utc < 1577836800UL) {
        failure(server, 400, "手机时间无效");
        return;
    }
    const time_t beijing = static_cast<uint64_t>(utc) + 8 * 3600;
    if (!gmtime_r(&beijing, &local) ||
        !sysmode_set_rtc_datetime(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                                 local.tm_hour, local.tm_min, local.tm_sec)) {
        failure(server, 503, "设备时钟写入失败");
        return;
    }
    server.send(204);
}

bool cover_request_purpose(WebServer& server, CoverPurpose& purpose) {
    const String value = server.arg("purpose");
    if (!value.length() || value == "boot") purpose = CoverPurpose::Boot;
    else if (value == "alarm") {
        const String id = server.arg("cover_id");
        if (id.length() && (id.length() != 1 || id[0] < '0' || id[0] > '0' + READER_ALARM_COVER_MAX)) {
            failure(server, 400, "闹钟封面编号无效");
            return false;
        }
        purpose = boot_cover_alarm_purpose(id.length() ? id[0] - '0' : 0);
    }
    else if (value == "standby") purpose = CoverPurpose::Standby;
    else {
        failure(server, 400, "封面类型无效");
        return false;
    }
    return true;
}

void add_cover(cJSON* response, const char* name, bool local, CoverPurpose purpose, int width, int height) {
    auto* version = cJSON_AddObjectToObject(response, name);
    int revision;
    auto* document = boot_cover_version(local, purpose, width, height, revision);
    cJSON_AddNumberToObject(version, "revision", revision);
    if (document) {
        if (!cJSON_AddItemToObject(version, "document", document)) cJSON_Delete(document);
    } else {
        cJSON_AddNullToObject(version, "document");
    }
}

void send_cover(WebServer& server) {
    CoverPurpose purpose;
    if (!cover_request_purpose(server, purpose)) return;
    int width, height;
    sysmode_portrait_size(width, height);
    Json response(cJSON_CreateObject(), cJSON_Delete);
    add_cover(response.get(), "local", true, purpose, width, height);
    if (purpose == CoverPurpose::Standby) {
        cJSON_AddBoolToObject(response.get(), "useBoot", sysmode_keep_boot_cover());
    } else {
        cJSON_AddBoolToObject(response.get(), "useLocal", boot_cover_uses_local(boot_cover_is_alarm(purpose)));
        add_cover(response.get(), "cloud", false, purpose, width, height);
    }
    send_json(server, response.get());
}

void save_cover(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    CoverPurpose purpose;
    if (!cover_request_purpose(server, purpose)) return;
    uint32_t revision;
    const auto* document = field(body.get(), "document");
    if (!unsigned_field(body.get(), "revision", INT32_MAX, revision) || !cJSON_IsObject(document)) {
        failure(server, 400, "封面版本或格式无效");
        return;
    }
    int width, height;
    sysmode_portrait_size(width, height);
    char message[128] = {};
    if (!boot_cover_save_local(document, revision, width, height, message, sizeof(message), purpose)) {
        failure(server, 409, message);
        return;
    }
    server.send(204);
}

void send_weather(WebServer& server) {
    Json response(cJSON_CreateObject(), cJSON_Delete);
    if (!response) {
        failure(server, 503, "内存不足");
        return;
    }
    WeatherLocation location;
    const bool configured = reader_weather_location(location);
    cJSON_AddBoolToObject(response.get(), "configured", configured);
    cJSON_AddStringToObject(response.get(), "status", reader_weather_status());
    if (configured) {
        cJSON_AddNumberToObject(response.get(), "latitude", location.latitude);
        cJSON_AddNumberToObject(response.get(), "longitude", location.longitude);
    }
    const auto& data = reader_weather_snapshot();
    const auto& current = data.forecast.current;
    if (current.time) {
        cJSON_AddNumberToObject(response.get(), "weather_time", current.time);
        cJSON_AddNumberToObject(response.get(), "temperature_2m", current.temperature);
        if (current.code >= 0)
            cJSON_AddNumberToObject(response.get(), "weather_code", current.code);
    }
    if (data.air.time) {
        cJSON_AddNumberToObject(response.get(), "air_time", data.air.time);
        cJSON_AddNumberToObject(response.get(), "pm2_5", data.air.pm25);
    }
    send_json(server, response.get());
}

void save_weather(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    const auto* lat = field(body.get(), "latitude");
    const auto* lon = field(body.get(), "longitude");
    const auto* enabled = field(body.get(), "enabled");
    const bool refresh = cJSON_IsTrue(field(body.get(), "refresh"));
    if (refresh && !lat && !lon && !enabled) {
        WeatherLocation location;
        if (!reader_weather_location(location)) {
            failure(server, 409, "请先配置天气地点");
            return;
        }
        reader_weather_request_refresh();
        server.send(202);
        return;
    }
    const bool clear = cJSON_IsFalse(enabled) && !lat && !lon;
    WeatherLocation location{};
    if (!clear && (!cJSON_IsNumber(lat) || !cJSON_IsNumber(lon) ||
                   (enabled && !cJSON_IsTrue(enabled)))) {
        failure(server, 400, "经纬度无效");
        return;
    }
    if (!clear) {
        location = {lat->valuedouble, lon->valuedouble};
        if (!weather_location_valid(location)) {
            failure(server, 400, "经纬度无效");
            return;
        }
    }
    if (!reader_weather_set_location(clear ? nullptr : &location)) {
        failure(server, 503, "天气地点保存失败");
        return;
    }
    if (!clear && refresh) reader_weather_request_refresh();
    server.send(204);
}

void add_alarm(cJSON* response, const char* name, bool local) {
    const auto config = reader_alarm_version(local);
    auto* version = cJSON_AddObjectToObject(response, name);
    cJSON_AddNumberToObject(version, "revision", config.revision);
    cJSON_AddBoolToObject(version, "enabled", config.configured && config.enabled);
    auto* alarms = cJSON_AddArrayToObject(version, "alarms");
    const unsigned count = config.configured && !config.count && config.enabled ? 1 : config.count;
    for (unsigned i = 0; i < count; ++i) {
        const auto entry = config.count ? config.alarms[i] : ReaderAlarmEntry(config.minutes, true);
        auto* alarm = cJSON_CreateObject();
        if (!cJSON_AddItemToArray(alarms, alarm)) {
            cJSON_Delete(alarm);
            break;
        }
        cJSON_AddNumberToObject(alarm, "minutes", entry.minutes);
        cJSON_AddBoolToObject(alarm, "enabled", entry.enabled);
        cJSON_AddNumberToObject(alarm, "weekdays", entry.weekdays);
        cJSON_AddNumberToObject(alarm, "once_day", entry.once_day);
        cJSON_AddNumberToObject(alarm, "cover_id", entry.cover_id);
    }
    cJSON_AddItemToObject(version, "covers", boot_cover_alarm_names(local));
}

void send_alarm(WebServer& server) {
    Json response(cJSON_CreateObject(), cJSON_Delete);
    cJSON_AddBoolToObject(response.get(), "useLocal", reader_alarm_uses_local());
    cJSON_AddBoolToObject(response.get(), "master", reader_alarm_local_enabled());
    add_alarm(response.get(), "local", true);
    add_alarm(response.get(), "cloud", false);
    send_json(server, response.get());
}

void save_alarm(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    uint32_t revision;
    const auto* alarms = field(body.get(), "alarms");
    const auto* enabled = field(body.get(), "enabled");
    const int count = cJSON_GetArraySize(alarms);
    if (!unsigned_field(body.get(), "revision", UINT32_MAX, revision) || !cJSON_IsBool(enabled) ||
        !cJSON_IsArray(alarms) || count > READER_ALARM_MAX) {
        failure(server, 400, "闹钟格式无效，最多保存 8 个");
        return;
    }
    ReaderAlarmEntry entries[READER_ALARM_MAX];
    for (int i = 0; i < count; ++i) {
        const auto* alarm = cJSON_GetArrayItem(alarms, i);
        const auto* active = field(alarm, "enabled");
        uint32_t minutes, days, date, cover_id = 0;
        if (!unsigned_field(alarm, "minutes", 1439, minutes) ||
            !unsigned_field(alarm, "weekdays", 127, days) ||
            !unsigned_field(alarm, "once_day", 47481, date) ||
            (field(alarm, "cover_id") && !unsigned_field(alarm, "cover_id", READER_ALARM_COVER_MAX, cover_id)) ||
            !cJSON_IsBool(active) || (date ? days || date < 18262 : !days)) {
            failure(server, 400, "请检查闹钟时间和重复日期");
            return;
        }
        entries[i] = ReaderAlarmEntry(minutes, cJSON_IsTrue(active), days, date, cover_id);
    }
    if (reader_alarm_version(true).revision != revision) {
        failure(server, 409, "本机闹钟版本已变化，请刷新后重试");
        return;
    }
    if (!reader_alarm_save_local(revision, cJSON_IsTrue(enabled), entries, count)) {
        failure(server, 503, "本机闹钟写入失败");
        return;
    }
    if (reader_alarm_uses_local()) sysmode_alarm_reconfigure();
    server.send(204);
}

void select_source(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    const auto* local = field(body.get(), "local");
    const auto* section = field(body.get(), "section");
    if (!cJSON_IsBool(local) || !cJSON_IsString(section)) {
        failure(server, 400, "版本选择无效");
        return;
    }
    const bool use_local = cJSON_IsTrue(local);
    bool saved;
    if (!strcmp(section->valuestring, "alarm")) {
        saved = reader_alarm_select_source(use_local);
        if (saved) sysmode_alarm_reconfigure();
    } else if (!strcmp(section->valuestring, "boot")) {
        saved = boot_cover_select_source(use_local);
    } else {
        failure(server, 400, "版本选择无效");
        return;
    }
    if (saved) server.send(204);
    else failure(server, 503, "版本选择写入失败");
}

void sync_cloud(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    const bool workbench = cJSON_IsTrue(field(body.get(), "workbench"));
    CoverPurpose purpose = CoverPurpose::Boot;
    if (!workbench && !cover_request_purpose(server, purpose)) return;
    if (!workbench && purpose == CoverPurpose::Standby) {
        failure(server, 400, "待机页面保存在本机");
        return;
    }
    if (!reader_cloud_configured()) {
        failure(server, 409, "未配置云端服务");
        return;
    }
    if (reader_cloud_offline()) {
        failure(server, 409, "离线模式已开启，VP 连接已暂停");
        return;
    }
    if (WiFi.status() != WL_CONNECTED || !WiFi.localIP()[0] || !reader_cloud_bound()) {
        failure(server, 409, "请先让阅读器连接 Wi-Fi 并绑定云端账号");
        return;
    }
    if (reader_cloud_busy()) {
        failure(server, 409, "阅读器正在同步，请稍后重试");
        return;
    }
    int width, height;
    sysmode_portrait_size(width, height);
    const bool started = workbench ? reader_cloud_sync_workbench() : boot_cover_is_alarm(purpose)
        ? reader_cloud_sync_alarm(width, height) : reader_cloud_sync_cover(width, height);
    if (started) server.send(202);
    else failure(server, 503, reader_cloud_message());
}

void unbind_account(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    if (!cJSON_IsTrue(field(body.get(), "confirm"))) {
        failure(server, 400, "请确认退出 VP 绑定");
        return;
    }
    if (!reader_cloud_bound()) {
        server.send(204);
        return;
    }
    if (reader_cloud_offline()) {
        failure(server, 409, "请先关闭离线模式");
        return;
    }
    if (!local_network::status().connected) {
        failure(server, 409, "请先让阅读器连接可上网的 Wi-Fi");
        return;
    }
    if (reader_cloud_busy()) {
        failure(server, 409, "阅读器正在处理 VP 任务，请稍后再试");
        return;
    }
    if (!reader_cloud_unbind()) {
        failure(server, 503, reader_cloud_message());
        return;
    }
    Json result(cJSON_CreateObject(), cJSON_Delete);
    cJSON_AddNumberToObject(result.get(), "revision", reader_cloud_revision());
    send_json(server, result.get(), 202);
}

void send_settings(WebServer& server) {
    Json data(cJSON_CreateObject(), cJSON_Delete);
    for (const auto& spec : settings)
        cJSON_AddNumberToObject(data.get(), spec.name, app_settings_value(spec.setting));
    send_json(server, data.get());
}

void save_setting(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    const auto* name = field(body.get(), "setting");
    uint32_t value;
    if (!cJSON_IsString(name) || !unsigned_field(body.get(), "value", UINT8_MAX, value)) {
        failure(server, 400, "设置名称或值无效");
        return;
    }
    for (const auto& spec : settings) {
        if (strcmp(name->valuestring, spec.name)) continue;
        switch (app_settings_set(spec.setting, value)) {
            case ReaderSettingResult::Saved: server.send(204); break;
            case ReaderSettingResult::Invalid: failure(server, 400, "设置值不受支持"); break;
            case ReaderSettingResult::Busy: failure(server, 409, "VP 任务尚未结束，请结束后开启离线模式"); break;
            case ReaderSettingResult::StorageError: failure(server, 503, "设备设置写入失败"); break;
        }
        return;
    }
    failure(server, 400, "这项设置不可修改");
}

void run_maintenance(WebServer& server) {
    const auto body = request_json(server);
    if (!body) return;
    const auto* operation = field(body.get(), "operation");
    if (!cJSON_IsString(operation) || !cJSON_IsTrue(field(body.get(), "confirmed"))) {
        failure(server, 400, "请确认要执行的清理操作");
        return;
    }
    const char* name = operation->valuestring;
    const bool overrides = strcmp(name, "galleryOverrides") == 0;
    const bool caches = strcmp(name, "caches") == 0;
    const bool s2 = strcmp(name, "s2") == 0;
    if (!overrides && !caches && !s2) {
        failure(server, 400, "未知的清理操作");
        return;
    }
    if (reader_cloud_busy() || reader_document_is_open()) {
        failure(server, 409, "请先退出书籍或等待云端任务结束");
        return;
    }
    if (SD_MMC.cardType() == CARD_NONE) {
        failure(server, 503, "TF 卡未挂载");
        return;
    }
    if (overrides && !image_set_clear_overrides()) {
        failure(server, 503, "清空图片专属设置失败");
        return;
    }
    const bool ok = overrides ? img_clear_all_gallery_caches() :
                    caches ? reader_storage_clear_generated_caches() : reader_storage_clear_s2_contents();
    if (ok) server.send(204);
    else failure(server, 500, "有项目未能清理，请检查 TF 卡后重试");
}

void write_image_upload(WebServer& server, const HTTPRaw& raw) {
    const char* path = cover_image_upload_path();
    if (raw.status == RAW_START) {
        if (image_upload) fclose(image_upload);
        image_upload = nullptr;
        image_bytes = 0;
        image_id[0] = 0;
        if (server.header("X-Reader-Portal") != "1") {
            image_status = 403;
            server.client().stop();
            return;
        }
        if (server.header("Content-Type") != "application/octet-stream") {
            image_status = 415;
            server.client().stop();
            return;
        }
        const int length = server.clientContentLength();
        if (length <= 0 || static_cast<size_t>(length) > image_limit) {
            image_status = 413;
            server.client().stop();
            return;
        }
        mkdir("/sdcard/t2", 0755);
        mkdir("/sdcard/t2/config", 0755);
        mkdir("/sdcard/t2/config/images", 0755);
        image_upload = fopen(path, "wb");
        image_status = image_upload ? 200 : 503;
    } else if (raw.status == RAW_WRITE && image_status == 200) {
        if (raw.currentSize > image_limit - image_bytes) image_status = 413;
        else if (fwrite(raw.buf, 1, raw.currentSize, image_upload) != raw.currentSize) image_status = 503;
        else image_bytes += raw.currentSize;
        if (image_status != 200) {
            fclose(image_upload);
            image_upload = nullptr;
            remove(path);
            server.client().stop();
        }
    } else if (raw.status == RAW_END || raw.status == RAW_ABORTED) {
        if (image_upload) {
            if (fflush(image_upload) || fsync(fileno(image_upload))) image_status = 503;
            if (fclose(image_upload)) image_status = 503;
            image_upload = nullptr;
            if (raw.status == RAW_END && image_status == 200 && !cover_image_install_upload(image_id))
                image_status = 422;
            remove(path);
        }
    }
}

class CoverImageUpload : public RequestHandler {
public:
    bool canHandle(HTTPMethod method, String uri) override {
        return method == HTTP_POST && uri == "/portal/image";
    }
    bool canRaw(String uri) override { return uri == "/portal/image"; }
    void raw(WebServer& server, String, HTTPRaw& request) override {
        write_image_upload(server, request);
    }
    bool handle(WebServer& server, HTTPMethod, String) override {
        if (server.header("Content-Type") != "application/octet-stream")
            failure(server, 415, "请通过封面编辑器提交图片");
        else if (!image_id[0])
            failure(server, image_status >= 400 ? image_status : 422, "封面图片保存失败");
        else server.send(200, text_type, image_id);
        return true;
    }
};

void send_image(WebServer& server) {
    const char* media_type = nullptr;
    FILE* file = cover_image_open(server.arg("id").c_str(), media_type);
    if (!file) {
        failure(server, 404, "找不到这张图片");
        return;
    }
    fseek(file, 0, SEEK_END);
    const long length = ftell(file);
    rewind(file);
    if (length > 0) {
        server.sendHeader("X-Content-Type-Options", "nosniff");
        server.setContentLength(length);
        server.send(200, media_type, "");
        auto client = server.client();
        char buffer[4096];
        size_t size;
        while ((size = fread(buffer, 1, sizeof(buffer), file)) && client.connected()) {
            if (client.write(reinterpret_cast<uint8_t*>(buffer), size) != size) break;
            delay(0);
        }
    } else failure(server, 404, "找不到这张图片");
    fclose(file);
}
}

size_t local_portal_body_limit(const String& uri) {
    if (uri == "/portal/image") return image_limit;
    if (uri == "/portal/cover") return 8600;
    if (uri == "/portal/alarm") return 2048;
    if (uri == "/portal/weather") return 256;
    if (uri == "/portal/time") return 96;
    if (uri == "/portal/source" || uri == "/portal/cloud" ||
        uri == "/portal/settings" || uri == "/portal/maintenance" ||
        uri == "/portal/account/unbind") return 128;
    return 0;
}

void register_local_portal_routes(WebServer& server) {
    server.on("/portal/state", HTTP_GET, [&] { send_state(server); });
    server.on("/portal/time", HTTP_POST, [&] { sync_phone_time(server); });
    server.on("/portal/cover", HTTP_GET, [&] { send_cover(server); });
    server.on("/portal/cover", HTTP_POST, [&] { save_cover(server); });
    server.on("/portal/alarm", HTTP_GET, [&] { send_alarm(server); });
    server.on("/portal/alarm", HTTP_POST, [&] { save_alarm(server); });
    server.on("/portal/weather", HTTP_GET, [&] { send_weather(server); });
    server.on("/portal/weather", HTTP_POST, [&] { save_weather(server); });
    server.on("/portal/source", HTTP_POST, [&] { select_source(server); });
    server.on("/portal/cloud", HTTP_POST, [&] { sync_cloud(server); });
    server.on("/portal/account/unbind", HTTP_POST, [&] { unbind_account(server); });
    server.on("/portal/settings", HTTP_GET, [&] { send_settings(server); });
    server.on("/portal/settings", HTTP_POST, [&] { save_setting(server); });
    server.on("/portal/maintenance", HTTP_POST, [&] { run_maintenance(server); });
    server.on("/portal/image", HTTP_GET, [&] { send_image(server); });
    server.addHandler(new CoverImageUpload());
}
