#include "reader_cloud.h"
#include "network_time.h"
#include "reader_cloud_protocol.h"
#include "app_settings.h"
#include "reader_storage.h"
#include "sysmode.h"
#include "power.h"
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <cJSON.h>
#include <esp_http_client.h>
// Arduino also ships a different esp_crt_bundle.h. Use the ESP-IDF SDK's
// built-in Mozilla CA bundle (not Arduino's initially empty bundle).
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);
#include <esp_system.h>
#include <sys/time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace {
constexpr const char* ORIGIN = "https://auth.example.invalid";
constexpr const char* API = "/api/reader/v1/";
enum Mode { IDLE, START, PAIR, ACCOUNT, SYNC, UNBIND };
struct Job {
    char url[160];
    char authorization[80];
    char* body;
    char response[2048];
    size_t received;
    int status;
    bool overflow;
};
Preferences prefs;
bool ready = false, bound = false, blocked = false, leased = false;
bool cancelled = false, automatic_pending = false, manual_sync = false;
bool sync_succeeded = false;
char token[65] = {}, device_id[13] = {}, account[128] = "未登录";
char message[160] = "", qr_url[384] = {};
uint32_t user_id = 0, revision = 0, due = 0, started = 0, expires = 0;
uint32_t connect_started = 0;
Mode mode = IDLE;
QueueHandle_t results = nullptr;
Job* inflight = nullptr;
ReaderDailyRecord* batch = nullptr;
size_t batch_count = 0, uploaded = 0;
ReaderDailyRecord full_cursor = {};
bool full_cursor_valid = false;

void say(const char* text) {
    snprintf(message, sizeof(message), "%s", text);
    ++revision;
}
void finish(const char* text) {
    mode = IDLE;
    qr_url[0] = 0;
    if (text) say(text);
    if (leased) {
        leased = false;
        app_settings_cloud_wifi_release();
    }
}
const char* field(cJSON* root, const char* name) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsString(v) ? v->valuestring : "";
}
bool ensure_token() {
    if (strlen(token) == 64) return true;
    uint8_t bytes[32];
    esp_fill_random(bytes, sizeof(bytes));
    for (size_t i = 0; i < sizeof(bytes); ++i)
        snprintf(token + i * 2, 3, "%02x", bytes[i]);
    if (!ready || prefs.putString("token", token) != 64) {
        memset(token, 0, sizeof(token));
        say("无法保存设备凭据，请重试");
        return false;
    }
    return true;
}
bool begin(Mode next) {
    if (mode != IDLE || inflight) return false;
    if (!ready || !results) { say("网络任务初始化失败"); return false; }
    mode = next;
    cancelled = false;
    qr_url[0] = 0;
    due = started = connect_started = millis();
    expires = started + 300000;
    leased = true;
    app_settings_cloud_wifi_acquire();
    say("正在连接网络…");
    return true;
}

esp_err_t http_event(esp_http_client_event_t* event) {
    if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
    Job* job = static_cast<Job*>(event->user_data);
    const size_t count = static_cast<size_t>(event->data_len);
    if (job->received + count >= sizeof(job->response)) {
        job->overflow = true;
        return ESP_FAIL;
    }
    memcpy(job->response + job->received, event->data, count);
    job->received += count;
    job->response[job->received] = 0;
    return ESP_OK;
}
void http_task(void* arg) {
    Job* job = static_cast<Job*>(arg);
    esp_http_client_config_t config = {};
    config.url = job->url;
    config.timeout_ms = 8000;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true;
    config.event_handler = http_event;
    config.user_data = job;
    config.buffer_size = 1024;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    job->status = -1;
    if (client) {
        esp_http_client_set_header(client, "Accept", "application/json");
        if (job->authorization[0])
            esp_http_client_set_header(client, "Authorization", job->authorization);
        if (job->body) {
            esp_http_client_set_method(client, HTTP_METHOD_POST);
            esp_http_client_set_header(client, "Content-Type", "application/json");
            esp_http_client_set_post_field(client, job->body, strlen(job->body));
        }
        if (esp_http_client_perform(client) == ESP_OK && !job->overflow)
            job->status = esp_http_client_get_status_code(client);
        esp_http_client_cleanup(client);
    }
    // Credentials and response bodies are deliberately never logged.
    xQueueSend(results, &job, portMAX_DELAY);
    vTaskDelete(nullptr);
}
bool launch(const char* path, char* body) {
    Job* job = static_cast<Job*>(calloc(1, sizeof(Job)));
    if (!job) { cJSON_free(body); finish("内存不足，请稍后重试"); return false; }
    snprintf(job->url, sizeof(job->url), "%s%s%s", ORIGIN, API, path);
    snprintf(job->authorization, sizeof(job->authorization), "Bearer %s", token);
    job->body = body;
    // Existing RTC is local civil time. This project uses Asia/Shanghai.
    // TLS must check certificate validity; never bypass certificate verification.
    const uint64_t rtc = sysmode_rtc_timestamp();
    if (rtc < 1577836800ULL) {
        cJSON_free(body); free(job); finish("请先设置正确日期和时间"); return false;
    }
    timeval tv = {static_cast<time_t>(rtc - 8 * 3600ULL), 0};
    settimeofday(&tv, nullptr);
    inflight = job;
    const BaseType_t core = xPortGetCoreID() == 0 ? 1 : 0;
    if (xTaskCreatePinnedToCore(http_task, "reader_https", 12288, job, 1,
                               nullptr, core) != pdPASS) {
        inflight = nullptr;
        cJSON_free(body); free(job); finish("无法启动网络任务"); return false;
    }
    return true;
}
void format_day(uint32_t day, char* out, size_t size) {
    const int64_t z = static_cast<int64_t>(day) + 719468;
    const int64_t era = z / 146097;
    const unsigned doe = z - era * 146097;
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int year = yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned month = mp + (mp < 10 ? 3 : -9);
    year += month <= 2;
    snprintf(out, size, "%04d-%02u-%02u", year, month, d);
}
char* sync_body() {
    if (!batch) batch = static_cast<ReaderDailyRecord*>(ps_malloc(16 * sizeof(ReaderDailyRecord)));
    if (!batch) { finish("内存不足，请稍后同步"); return nullptr; }
    batch_count = manual_sync
        ? reader_storage_daily_full(batch, 16, full_cursor_valid ? &full_cursor : nullptr)
        : reader_storage_daily_pending(user_id, device_id, batch, 16);
    if (!batch_count) { sync_succeeded = true; finish(uploaded ? "同步完成" : "暂无待同步记录"); return nullptr; }
    cJSON* root = cJSON_CreateObject();
    cJSON* rows = root ? cJSON_AddArrayToObject(root, "records") : nullptr;
    bool ok = rows && cJSON_AddNumberToObject(root, "schema_version", 1);
    for (size_t i = 0; ok && i < batch_count; ++i) {
        const ReaderDailyRecord& record = batch[i];
        if (record.reading_seconds > 86400 || record.day_number < 10957 || record.day_number > 84005) {
            cJSON_Delete(root); finish("记录时间异常，请检查本地日期"); return nullptr;
        }
        char day[16]; format_day(record.day_number, day, sizeof(day));
        char title[sizeof(record.title)];
        const size_t length = reader_cloud_utf8_prefix(record.title, strlen(record.title));
        memcpy(title, record.title, length); title[length] = 0;
        cJSON* row = cJSON_CreateObject();
        if (!row) { ok = false; break; }
        cJSON_AddItemToArray(rows, row);
        ok = cJSON_AddStringToObject(row, "book_id", record.book_id) &&
             cJSON_AddStringToObject(row, "reading_day", day) &&
             cJSON_AddNumberToObject(row, "total_seconds", record.reading_seconds) &&
             cJSON_AddStringToObject(row, "title", title);
    }
    char* body = ok ? cJSON_PrintUnformatted(root) : nullptr;
    cJSON_Delete(root);
    if (!body) { finish("无法生成同步数据"); return nullptr; }
    if (strlen(body) > 16384) {
        cJSON_free(body); finish("同步数据超过接口限制"); return nullptr;
    }
    return body;
}
void error_response(int status, cJSON* json) {
    const char* error = field(json, "error");
    const char* text = "服务暂不可用，请稍后重试";
    if (status < 0) text = "网络或证书连接失败，请检查网络和时间";
    else if (status == 404) text = "接口尚未上线，请稍后重试";
    else if (!strcmp(error, "device_not_allowed")) text = "设备未加入白名单或已停用";
    else if (!strcmp(error, "device_already_bound")) text = "设备已绑定，请先在网站解绑";
    else if (!strcmp(error, "binding_expired")) text = "二维码已过期，按确认键重新申请";
    else if (!strcmp(error, "account_disabled")) text = "VP账号已停用";
    else if (!strcmp(error, "upload_paused")) text = "上传已暂停，请在网站恢复";
    else if (status == 429) text = "请求频繁，请稍后重试";
    if (!strcmp(error, "invalid_device_token")) {
        text = "授权失效，请重新扫码绑定";
        bound = false; user_id = 0; token[0] = 0;
        prefs.remove("token"); prefs.remove("user"); prefs.remove("name");
        snprintf(account, sizeof(account), "未登录（扫码绑定）");
    }
    if (status == 401 || status == 403 || !strcmp(error, "upload_paused")) {
        blocked = true;
        prefs.putBool("blocked", true);
    }
    finish(text);
}
void handle(Job* job) {
    if (cancelled) { finish(nullptr); return; }
    cJSON* json = cJSON_Parse(job->response);
    if (job->status != 200 || !json) {
        error_response(job->status, json); cJSON_Delete(json); return;
    }
    if (mode == UNBIND) {
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ok"))) {
            // The server revokes the token; local history and upload receipts stay.
            bound = false; blocked = false; user_id = 0;
            automatic_pending = false;
            memset(token, 0, sizeof(token));
            prefs.remove("token"); prefs.remove("user"); prefs.remove("name");
            prefs.putBool("blocked", false);
            snprintf(account, sizeof(account), "未登录（扫码绑定）");
            finish("已取消绑定，阅读历史保留");
        } else finish("解绑响应不完整，请重试");
    } else if (mode == SYNC) {
        const cJSON* accepted = cJSON_GetObjectItemCaseSensitive(json, "accepted");
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ok")) ||
            !cJSON_IsNumber(accepted) || accepted->valuedouble != batch_count) {
            finish("同步响应不完整，记录保留待重试");
        } else {
            bool ack = true;
            for (size_t i = 0; i < batch_count; ++i)
                if (!reader_storage_daily_ack(user_id, device_id, batch[i])) ack = false;
            uploaded += batch_count;
            if (manual_sync && ack && batch_count) {
                full_cursor = batch[batch_count - 1];
                full_cursor_valid = true;
            }
            if (!ack) finish("云端已接收，本地确认失败；重试不会重复累计");
            else if (!manual_sync && millis() - started >= 30000U)
                finish("本批已同步，剩余记录下次继续");
            else { due = millis(); say("正在同步阅读记录…"); }
        }
    } else if (!strcmp(field(json, "state"), "bound")) {
        const cJSON* uid = cJSON_GetObjectItemCaseSensitive(json, "vp_user_id");
        if (strcmp(field(json, "device_id"), device_id) || !cJSON_IsNumber(uid) ||
            uid->valuedouble < 1 || uid->valuedouble > UINT32_MAX ||
            uid->valuedouble != static_cast<uint32_t>(uid->valuedouble)) {
            finish("绑定响应不完整，请重试");
        } else {
            user_id = static_cast<uint32_t>(uid->valuedouble);
            snprintf(account, sizeof(account), "已绑定：%s", field(json, "display_name"));
            bound = true; blocked = false;
            const bool saved = prefs.putUInt("user", user_id) == sizeof(uint32_t) &&
                prefs.putString("name", account) == strlen(account);
            prefs.putBool("blocked", false);
            finish(saved ? "绑定有效" : "绑定成功，账号显示保存失败；可重新检查");
        }
    } else if (!strcmp(field(json, "state"), "pending")) {
        if (mode == START) {
            const char* url = field(json, "qr_url");
            const String prefix = String(ORIGIN) + "/reader/bind?";
            const cJSON* ttl = cJSON_GetObjectItemCaseSensitive(json, "expires_in");
            if (strncmp(url, prefix.c_str(), prefix.length()) || strlen(url) >= sizeof(qr_url) ||
                !cJSON_IsNumber(ttl) || ttl->valueint <= 0) {
                finish("二维码响应无效，请重试");
            } else {
                snprintf(qr_url, sizeof(qr_url), "%s", url);
                expires = millis() + min(300, ttl->valueint) * 1000U;
                mode = PAIR; due = millis() + 5000;
                say("请用手机扫码，登录VP后确认绑定");
            }
        } else if (mode == PAIR) due = millis() + 5000;
        else finish("尚未完成绑定，请点击扫码绑定");
    } else finish("服务器响应格式不匹配");
    cJSON_Delete(json);
}
}

void reader_cloud_init() {
    uint8_t mac[6] = {};
    esp_efuse_mac_get_default(mac);
    for (size_t i = 0; i < 6; ++i) snprintf(device_id + 2 * i, 3, "%02X", mac[i]);
    ready = prefs.begin("reader_cloud", false);
    results = xQueueCreate(1, sizeof(Job*));
    if (ready) {
        prefs.getString("token", token, sizeof(token));
        user_id = prefs.getUInt("user", 0);
        bound = user_id && strlen(token) == 64;
        blocked = prefs.getBool("blocked", false);
        if (bound) prefs.getString("name", account, sizeof(account));
    }
    if (!bound) snprintf(account, sizeof(account), "未登录（扫码绑定）");
}
void reader_cloud_poll() {
    Job* done = nullptr;
    if (results && xQueueReceive(results, &done, 0) == pdTRUE) {
        inflight = nullptr;
        handle(done);
        cJSON_free(done->body);
        memset(done->authorization, 0, sizeof(done->authorization));
        free(done);
    }
    if (mode == IDLE) {
        if (automatic_pending) {
            automatic_pending = false;
            if (app_settings_sync_enabled()) reader_cloud_sync(false);
        }
        return;
    }
    power_note_activity();
    if (inflight) return;
    if (cancelled) { finish(nullptr); return; }
    if (mode == SYNC && !manual_sync && !app_settings_sync_enabled()) {
        finish("自动同步已关闭"); return;
    }
    if (mode == PAIR && static_cast<int32_t>(millis() - expires) >= 0) {
        finish("二维码已过期，按确认键重新申请"); return;
    }
    if (WiFi.status() != WL_CONNECTED || !WiFi.localIP()[0]) {
        if (millis() - connect_started > 10000) finish("Wi-Fi未连接，请先在联网页配置");
        return;
    }
    connect_started = millis();
    if (network_time_pending()) {
        if (mode != PAIR && strcmp(message, "正在校准网络时间…")) say("正在校准网络时间…");
        return;
    }
    if (static_cast<int32_t>(millis() - due) < 0) return;
    if (mode == START) {
        cJSON* body = cJSON_CreateObject();
        const bool ok = body && cJSON_AddStringToObject(body, "device_id", device_id) &&
            cJSON_AddStringToObject(body, "device_token", token) &&
            cJSON_AddStringToObject(body, "model", "Terminator-S3") &&
            cJSON_AddStringToObject(body, "firmware", "reader-cloud-v1");
        char* payload = ok ? cJSON_PrintUnformatted(body) : nullptr;
        cJSON_Delete(body);
        if (!payload) { finish("无法生成绑定请求"); return; }
        say("正在申请二维码…");
        launch("bind/start", payload);
    } else if (mode == SYNC) {
        if (char* body = sync_body()) launch("reading/sync", body);
    } else if (mode == UNBIND) {
        char* body = static_cast<char*>(cJSON_malloc(17));
        if (!body) { finish("内存不足，请稍后重试"); return; }
        strcpy(body, "{\"confirm\":true}");
        say("正在取消绑定…");
        launch("device/unbind", body);
    } else launch("device", nullptr);
}
void reader_cloud_check_account() {
    if (bound) begin(ACCOUNT);
}
bool reader_cloud_unbind() {
    if (!bound) { say("当前未绑定账号"); return false; }
    if (mode != IDLE || inflight) { say("正在联网，请稍候再试"); return false; }
    automatic_pending = false;
    return begin(UNBIND);
}
bool reader_cloud_start_binding() {
    if (mode != IDLE || inflight) return false;
    return ensure_token() && begin(START);
}
void reader_cloud_cancel_binding() {
    if (mode == START || mode == PAIR || mode == ACCOUNT) {
        cancelled = true;
        if (!inflight) finish(nullptr);
    }
}
bool reader_cloud_sync(bool manual) {
    if (!bound) { if (manual) say("请先在账号页扫码绑定"); return false; }
    if (blocked) { if (manual) say("授权已暂停，请在账号页检查或到网站处理"); return false; }
    if (mode != IDLE || inflight) {
        if (!manual) automatic_pending = true;
        return false;
    }
    manual_sync = manual; uploaded = 0; sync_succeeded = false;
    full_cursor_valid = false;
    return begin(SYNC);
}
void reader_cloud_book_closed(bool primary) {
    if (primary && app_settings_sync_enabled()) reader_cloud_sync(false);
}
bool reader_cloud_busy() { return mode != IDLE || inflight; }
bool reader_cloud_bound() { return bound; }
uint32_t reader_cloud_revision() { return revision; }
const char* reader_cloud_device_id() { return device_id; }
const char* reader_cloud_account() { return account; }
const char* reader_cloud_message() { return message; }
const char* reader_cloud_qr_url() { return qr_url; }

bool reader_cloud_sync_succeeded() { return sync_succeeded; }
