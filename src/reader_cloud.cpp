#include "reader_cover_log.h"
#include "reader_alarm.h"
#include "btn.h"
#include "reader_document.h"
#include "reader_cloud.h"
#include "network_time.h"
#include "local_network.h"
#include "reader_cloud_protocol.h"
#include "reader_firmware.h"
#include "reader_local_config.h"
#include "boot_cover.h"
#include "app_settings.h"
#include "reader_storage.h"
#include "sysmode.h"
#include "power.h"
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <cJSON.h>
#include <esp_http_client.h>
#include <esp_tls.h>
#include <mbedtls/x509.h>
#include <mbedtls/sha256.h>
#include <errno.h>
// Arduino also ships a different esp_crt_bundle.h. Use the ESP-IDF SDK's
// built-in Mozilla CA bundle (not Arduino's initially empty bundle).
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);
#include <esp_system.h>
#include <sys/time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace {
constexpr uint32_t HTTP_WAIT_MS=20000;
constexpr uint32_t WIFI_WAIT_MS=20000;
constexpr uint32_t COVER_WORKBENCH_WAIT_MS = 8000;
constexpr char API[] = "/api/reader/v1/";
enum Mode { IDLE, START, PAIR, ACCOUNT, SYNC_CHECK, SYNC, UNBIND, COVER_SYNC, COVER_ACK, BOOK_SYNC, BOOK_CHECK, BOOK_SEND, BOOK_STATUS, ALARM_SYNC, ALARM_ACK, WORKBENCH_SYNC };
struct Job {
    char url[sizeof(kReaderCloudOrigin) + sizeof(API) + 80];
    char authorization[80];
    char* body;
    char response[24576];
    char image_error[192];
    size_t received;
    int status;
    esp_err_t transport_error,tls_error;
    int tls_code,cert_flags,socket_error;
    uint32_t elapsed_ms;
    bool overflow;
};
Preferences prefs;
bool ready = false, bound = false, blocked = false, leased = false;
bool cover_workbench_wait = false;
bool workbench_pending = false;
bool offline = false;
bool cancelled = false, automatic_pending = false, manual_sync = false;
bool sync_succeeded = false;
char token[65] = {}, device_id[13] = {}, account[128] = "未登录";
char message[160] = "", qr_url[384] = {};
uint32_t user_id = 0, revision = 0, due = 0, expires = 0;
uint32_t connect_started = 0;
Mode mode = IDLE;
QueueHandle_t results = nullptr;
Job* inflight = nullptr;
ReaderDailyRecord* batch = nullptr;
size_t batch_count = 0, uploaded = 0;
ReaderDailyRecord full_cursor = {};
bool full_cursor_valid = false;
char source_id[33]={},book_cursor[17]={};
size_t book_count=0;
ReaderBookSnapshot* book_batch=nullptr;
constexpr size_t BOOK_STATUS_BATCH_SIZE = 16;
ReaderBookStatusUpdate* status_batch = nullptr;
size_t status_count = 0, status_cursor = 0;
ReaderWorkbenchSnapshot* workbench_cache = nullptr;
bool incremental_mode=false,calibration_logged=false;
int all_sync_stage=0;
bool download_only=false,conflict_pending=false,take_cloud=false,force_upload=false;
int paused_stage=0;
uint32_t remote_version=0,allowed_version=UINT32_MAX;
struct CheckedBook {char id[17];uint32_t version;ReaderCloudBookResult result;};
CheckedBook* checked_books=nullptr;
size_t checked_count=0,checked_capacity=0,changed_count=0,skipped_conflicts=0;
bool full_preflight=false,full_approved=false,batch_conflict=false;
bool compare_upload=false,pending_only=true;
bool reading_flow=false,report_ready=false;

bool remember_full_version(const char* id,uint32_t version){
    if(checked_count==checked_capacity){
        size_t capacity=checked_capacity+32;
        CheckedBook* next=(CheckedBook*)ps_malloc(capacity*sizeof(CheckedBook));
        if(!next)return false;
        if(checked_count)memcpy(next,checked_books,checked_count*sizeof(CheckedBook));
        free(checked_books);checked_books=next;checked_capacity=capacity;
    }
    checked_books[checked_count]={};
    snprintf(checked_books[checked_count].id,17,"%s",id);
    checked_books[checked_count++].version=version;return true;
}
ReaderCloudBookResult* current_report(){
    if(!manual_sync||!book_batch)return nullptr;
    for(size_t i=0;i<checked_count;++i)if(!strcmp(checked_books[i].id,book_batch[0].book_id))return &checked_books[i].result;
    return nullptr;
}
void finish_book_report(uint8_t status){
    if(auto* result=current_report()){
        result->status=status;
        if(status==1)result->cloud_seconds=result->local_seconds;
        if(status==2&&((download_only&&!compare_upload)||result->cloud_seconds>result->local_seconds))result->local_seconds=result->cloud_seconds;
    }
}
bool full_version_approved(const char* id,uint32_t version){
    if(!full_approved)return false;
    for(size_t i=0;i<checked_count;++i)if(!strcmp(checked_books[i].id,id))return checked_books[i].version==version;
    return false;
}

void step_done(const char* text);

bool reset_after_unbind=false;
uint32_t alarm_revision=0;
bool prepare_source(){
    uint8_t bytes[16];esp_fill_random(bytes,sizeof(bytes));char seed[33];
    for(int i=0;i<16;++i)snprintf(seed+i*2,3,"%02x",bytes[i]);
    return reader_storage_source_id(source_id,seed);
}
void reset_local_card(){
    if (!reader_document_close()) {
        snprintf(message,sizeof(message),"阅读进度保存失败，TF 卡未清理");
        ++revision;
        return;
    }
    reader_alarm_reset();sysmode_alarm_reconfigure();
    boot_cover_select_source(false);
    const bool ok=reader_storage_reset_card();
    snprintf(message,sizeof(message),"%s",ok?"已清除TF卡记录及账号，保留font和test；请重启":"账号已退出，TF卡部分文件删除失败，请重试");
    ++revision;
}

int cover_width = 0, cover_height = 0;
bool alarm_cover_sync=false;
unsigned alarm_cover_id = 0;
uint16_t pending_alarm_covers = 0;
char cover_result[160] = {};
ReaderCoverLog cover_log;
bool cover_logging = false;

void say(const char* text) {
    cover_log.append(text);
    snprintf(message, sizeof(message), "%s", text);
    ++revision;
}
bool offline_blocks_request() {
    if (!offline) return false;
    say("离线模式已开启，VP 连接已暂停");
    return true;
}
void finish(const char* text) {
    mode = IDLE;
    if (reading_flow && !conflict_pending) {
        report_ready = manual_sync && checked_count;
        reading_flow = false;
        if (skipped_conflicts) {
            char summary[160];
            snprintf(summary, sizeof(summary), "%s · %u 本待处理",
                     text ? text : "阅读同步完成", (unsigned)skipped_conflicts);
            say(summary);
            text = nullptr;
        }
    }
    reset_after_unbind=false;all_sync_stage=0;
    qr_url[0] = 0;
    if (text) say(text);
    cover_logging = false;
    if (leased) {
        leased = false;
        local_network::release_cloud_wifi();
    }
}
const char* field(const cJSON* root, const char* name) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsString(v) ? v->valuestring : "";
}

bool workbench_binding(uint8_t (&binding)[32]) {
    if (ready) {
        return bound && !blocked && strlen(token) == 64 &&
               mbedtls_sha256_ret(reinterpret_cast<const unsigned char*>(token), 64, binding, 0) == 0;
    }
    // The startup and shutdown alarm covers can be drawn before app settings initialize.
    Preferences saved;
    if (!saved.begin("reader_cloud", true)) return false;
    char saved_token[65] = {};
    const bool active = saved.getUInt("user", 0) && !saved.getBool("blocked", false);
    if (active) saved.getString("token", saved_token, sizeof(saved_token));
    saved.end();
    const bool valid = strlen(saved_token) == 64 &&
        mbedtls_sha256_ret(reinterpret_cast<const unsigned char*>(saved_token), 64, binding, 0) == 0;
    memset(saved_token, 0, sizeof(saved_token));
    return valid;
}

bool workbench_accept(const cJSON* root) {
    const cJSON* generated = cJSON_GetObjectItemCaseSensitive(root, "generated_at");
    const cJSON* sections = cJSON_GetObjectItemCaseSensitive(root, "sections");
    if (!cJSON_IsNumber(generated) || generated->valuedouble < 1 ||
        generated->valuedouble > UINT32_MAX || !cJSON_IsObject(sections)) return false;
    ReaderWorkbenchSnapshot candidate = {};
    if (const auto* previous = reader_cloud_workbench()) candidate = *previous;
    if (!workbench_binding(candidate.binding)) return false;
    candidate.generated_at = static_cast<uint32_t>(generated->valuedouble);
    if (candidate.generated_at != generated->valuedouble) return false;
    bool updated = false;
    for (int i = 0; i < VP_BLOCK_COUNT; ++i) {
        const auto* items = cJSON_GetObjectItemCaseSensitive(sections,
            reader_workbench_key(static_cast<ReaderWorkbenchKind>(i)));
        if (cJSON_IsNull(items)) continue;
        if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) > READER_WORKBENCH_MAX_ROWS) return false;
        auto& list = candidate.lists[i];
        list = {};
        const cJSON* item;
        cJSON_ArrayForEach(item, items) {
            auto& row = list.rows[list.count];
            const char* title = field(item, "title");
            const size_t length = strlen(title);
            if (!length || length >= sizeof(row.title) || reader_cloud_utf8_prefix(title, length) != length ||
                strpbrk(title, "\n\r\t")) return false;
            memcpy(row.title, title, length + 1);
            const auto* progress = cJSON_GetObjectItemCaseSensitive(item, "progress");
            row.progress = -1;
            if (cJSON_IsNumber(progress)) {
                if (progress->valueint < 0 || progress->valueint > 100 ||
                    progress->valuedouble != progress->valueint) return false;
                row.progress = progress->valueint;
            } else if (!cJSON_IsNull(progress)) return false;
            ++list.count;
        }
        candidate.available |= 1U << i;
        updated = true;
    }
    if (!updated || !workbench_cache || !reader_storage_workbench_cache(candidate, true)) return false;
    *workbench_cache = candidate;
    return true;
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
    if (!reader_cloud_configured()) { say("未配置云端服务"); return false; }
    if (offline_blocks_request()) return false;
    if (mode != IDLE || inflight) return false;
    if (!ready || !results) { say("网络任务初始化失败"); return false; }
    cover_log.clear();cover_logging=true;calibration_logged=false;
    mode = next;
    alarm_cover_id = 0;
    pending_alarm_covers = 0;
    cancelled = false;
    qr_url[0] = 0;
    due = connect_started = millis();
    expires = due + 300000;
    leased = true;
    local_network::acquire_cloud_wifi();
    say("连接网络并校准时间中");
    return true;
}

esp_err_t http_event(esp_http_client_event_t* event) {
    Job* job = static_cast<Job*>(event->user_data);
    if(event->event_id==HTTP_EVENT_DISCONNECTED&&event->data){
        int code=0,flags=0;
        esp_err_t error=esp_tls_get_and_clear_last_error(static_cast<esp_tls_error_handle_t>(event->data),&code,&flags);
        if(error||code||flags){job->tls_error=error;job->tls_code=code;job->cert_flags=flags;}
    }
    if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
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
    config.timeout_ms = HTTP_WAIT_MS;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true;
    config.event_handler = http_event;
    config.user_data = job;
    config.buffer_size = 1024;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    job->status = -1;job->transport_error=ESP_ERR_NO_MEM;
    const uint32_t request_started=millis();
    if (client) {
        esp_http_client_set_header(client, "Accept", "application/json");
        esp_http_client_set_header(client, "X-Reader-Firmware", reader_firmware_tag());
        if (job->authorization[0])
            esp_http_client_set_header(client, "Authorization", job->authorization);
        if (job->body) {
            esp_http_client_set_method(client, HTTP_METHOD_POST);
            esp_http_client_set_header(client, "Content-Type", "application/json");
            esp_http_client_set_post_field(client, job->body, strlen(job->body));
        }
        job->transport_error=esp_http_client_perform(client);
        job->socket_error=esp_http_client_get_errno(client);
        if (job->transport_error == ESP_OK && !job->overflow)
            job->status = esp_http_client_get_status_code(client);
        esp_http_client_cleanup(client);
    }
    if(job->status==200&&strstr(job->url,"cover/sync")){
        cJSON* document=cJSON_Parse(job->response);
        if(!document||!boot_cover_download_assets(document,kReaderCloudOrigin,job->authorization,job->image_error,sizeof(job->image_error))){job->status=-1;job->transport_error=ESP_FAIL;}
        cJSON_Delete(document);
    }
    job->elapsed_ms=millis()-request_started;
    // Credentials and response bodies are deliberately never logged.
    xQueueSend(results, &job, portMAX_DELAY);
    vTaskDelete(nullptr);
}
bool launch(const char* path, char* body) {
    Job* job = static_cast<Job*>(ps_malloc(sizeof(Job)));
    if (!job) { cJSON_free(body); finish("内存不足，请稍后重试"); return false; }
    memset(job, 0, sizeof(Job));
    const int url_length = snprintf(job->url, sizeof(job->url), "%s%s%s", kReaderCloudOrigin, API, path);
    if (url_length < 0 || static_cast<size_t>(url_length) >= sizeof(job->url)) {
        cJSON_free(body); free(job); finish("云端请求地址过长"); return false;
    }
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
    batch_count = manual_sync&&!incremental_mode
        ? reader_storage_daily_full(batch, 16, full_cursor_valid ? &full_cursor : nullptr,true)
        : reader_storage_daily_pending(user_id, "000000000000", batch, 16,true,pending_only);
    if (!batch_count) { mode=BOOK_SYNC; due=millis(); say("正在备份书籍时长、进度和书签…"); return nullptr; }
    cJSON* root = cJSON_CreateObject();
    cJSON* rows = root ? cJSON_AddArrayToObject(root, "records") : nullptr;
    bool ok = rows && cJSON_AddNumberToObject(root, "schema_version", 2) && cJSON_AddStringToObject(root,"source_id",source_id);
    char legacy[16][13];size_t legacy_count=reader_storage_legacy_devices(user_id,legacy,16);
    cJSON* legacy_json=cJSON_AddArrayToObject(root,"legacy_devices");ok=ok&&legacy_json;
    for(size_t i=0;ok&&i<legacy_count;++i){cJSON* id=cJSON_CreateString(legacy[i]);if(!id)ok=false;else cJSON_AddItemToArray(legacy_json,id);}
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
void complete_book_scan(){
    if(full_preflight){
        full_preflight=false;book_cursor[0]=0;
        if(changed_count){
            batch_conflict=true;paused_stage=all_sync_stage;conflict_pending=true;automatic_pending=false;
            finish("检查完成，请统一选择上传或下载");
        }else{
            full_approved=true;mode=download_only?BOOK_SYNC:SYNC;due=millis();say(download_only?"检查完成，开始批量下载":"检查完成，开始批量上传");
        }
        return;
    }
    if (download_only) {
        sync_succeeded = true;
        step_done("下载完成");
        return;
    }
    status_cursor = 0;
    mode = BOOK_STATUS;
    due = millis();
    say("检查待看、书架、完成的书籍状态…");
}
char* book_status_body() {
    if (!status_batch)
        status_batch = static_cast<ReaderBookStatusUpdate*>(ps_malloc(BOOK_STATUS_BATCH_SIZE * sizeof(*status_batch)));
    if (!status_batch || !reader_storage_pending_book_statuses(user_id, status_batch,
            BOOK_STATUS_BATCH_SIZE, status_cursor, status_count)) {
        finish("书籍状态未能读取，待下次同步");
        return nullptr;
    }
    if (!status_count) {
        sync_succeeded = true;
        step_done("阅读记录、进度、书签和书籍状态上传完成");
        return nullptr;
    }
    constexpr const char* locations[] = {"inbox", "shelf", "finished"};
    cJSON* root = cJSON_CreateObject();
    cJSON* rows = root && cJSON_AddStringToObject(root, "source_id", source_id)
        ? cJSON_AddArrayToObject(root, "books") : nullptr;
    bool ok = rows;
    for (size_t i = 0; ok && i < status_count; ++i) {
        const auto& book = status_batch[i];
        char title[sizeof(book.title)];
        const size_t length = reader_cloud_utf8_prefix(book.title, strlen(book.title));
        memcpy(title, book.title, length);
        title[length] = 0;
        cJSON* row = cJSON_CreateObject();
        ok = row && cJSON_AddItemToArray(rows, row) &&
            cJSON_AddStringToObject(row, "book_id", book.book_id) &&
            cJSON_AddStringToObject(row, "title", title) &&
            cJSON_AddStringToObject(row, "status", locations[static_cast<size_t>(book.status.location)]) &&
            cJSON_AddNumberToObject(row, "revision", book.status.revision) &&
            cJSON_AddNumberToObject(row, "status_changed_at", book.status.changed_at);
    }
    char* body = ok ? cJSON_PrintUnformatted(root) : nullptr;
    cJSON_Delete(root);
    if (body) say("正在补传未确认的书籍状态…");
    else finish("无法生成书籍状态同步请求");
    return body;
}
char* books_body(){
    if((manual_sync || download_only || take_cloud) && reader_document_is_open()){
        finish("请先退出书籍，避免覆盖当前阅读位置");return nullptr;
    }
    if(!book_batch)book_batch=(ReaderBookSnapshot*)ps_malloc(sizeof(ReaderBookSnapshot));
    if(!book_batch){finish("内存不足，书籍备份待重试");return nullptr;}
    if(mode==BOOK_SYNC){
        const char* after = book_cursor[0] ? book_cursor : nullptr;
        book_count = (download_only && !compare_upload) ? reader_storage_download_targets(book_batch, 1, after) :
            reader_storage_snapshots(book_batch, 1, after, pending_only ? user_id : 0, true, pending_only);
        if(!book_count){complete_book_scan();return nullptr;}
        if(!full_preflight&&manual_sync&&!compare_upload){
            if(!remember_full_version(book_batch[0].book_id,0)){finish("结果列表内存不足");return nullptr;}
            auto& r=checked_books[checked_count-1].result;snprintf(r.title,sizeof(r.title),"%s",book_batch[0].title[0]?book_batch[0].title:book_batch[0].book_id);r.local_seconds=book_batch[0].state.reading_seconds;
        }
        mode=(!compare_upload&&!download_only)?BOOK_SEND:BOOK_CHECK;due=millis();char label[160];snprintf(label,sizeof(label),download_only?"下载：%s":compare_upload?"检查：%s":"待上传：%s",book_batch[0].title[0]?book_batch[0].title:book_batch[0].book_id);say(label);return nullptr;
    }
    char label[160];snprintf(label,sizeof(label),"上传：%s",book_batch[0].title[0]?book_batch[0].title:book_batch[0].book_id);say(label);
    ReaderBookSnapshot* books=book_batch;
    cJSON* root=cJSON_CreateObject();cJSON* rows=root?cJSON_AddArrayToObject(root,"books"):nullptr;
    // Incremental sync checks the last confirmed version in the write itself.
    // Only an explicit full upload may replace the cloud state unconditionally.
    if (pending_only) {
        remote_version = 0;
        reader_storage_cloud_version(user_id, books[0].book_id, &remote_version, false);
    }
    bool ok = rows && cJSON_AddStringToObject(root, "source_id", source_id) &&
        ((pending_only || compare_upload)
            ? cJSON_AddNumberToObject(root, "expected_cloud_version", remote_version)
            : cJSON_AddBoolToObject(root, "overwrite", true));
    for(size_t i=0;ok&&i<book_count;++i){
        const auto& b=books[i];cJSON* row=cJSON_CreateObject();if(!row){ok=false;break;}cJSON_AddItemToArray(rows,row);
        char title[256];size_t n=reader_cloud_utf8_prefix(b.title,strlen(b.title));memcpy(title,b.title,n);title[n]=0;
        ok=cJSON_AddStringToObject(row,"book_id",b.book_id)&&cJSON_AddStringToObject(row,"title",title)&&
            cJSON_AddNumberToObject(row,"revision",b.revision)&&
            cJSON_AddNumberToObject(row,"local_updated_at",reader_storage_book_updated(b.book_id)>28800?reader_storage_book_updated(b.book_id)-28800:0)&&cJSON_AddNumberToObject(row,"reading_seconds",b.state.reading_seconds)&&
            cJSON_AddNumberToObject(row,"position_offset",b.state.position_offset)&&cJSON_AddNumberToObject(row,"position_flags",b.state.position_flags);
        const int percent = reader_page_progress_percent(b.page_index, b.total_pages);
        if (ok && percent >= 0) ok = cJSON_AddNumberToObject(row, "progress_percent", percent);
        cJSON* marks=cJSON_AddArrayToObject(row,"bookmarks");ok=ok&&marks;
        for(int j=0;ok&&j<READER_BOOKMARK_COUNT;++j){cJSON* mark=cJSON_CreateObject();if(!mark){ok=false;break;}cJSON_AddItemToArray(marks,mark);
            ok=cJSON_AddNumberToObject(mark,"offset",b.state.bookmark_offsets[j])&&cJSON_AddNumberToObject(mark,"flags",b.state.bookmark_flags[j]);}
    }
    // Cursor advances only after the server accepts this batch.
    snprintf(full_cursor.book_id,sizeof(full_cursor.book_id),"%s",books[book_count-1].book_id);
    char* body=ok?cJSON_PrintUnformatted(root):nullptr;cJSON_Delete(root);
    if(!body)finish("无法生成书籍备份");return body;
}
bool skip_incremental_conflict(int status, const char* error) {
    if (status != 409 || strcmp(error, "cloud_changed") || mode != BOOK_SEND ||
        !pending_only || !book_batch) return false;

    ++skipped_conflicts;
    finish_book_report(5);
    strcpy(book_cursor, book_batch[0].book_id);
    mode = BOOK_SYNC;
    due = millis();
    say("云端进度有变化，已跳过此书");
    return true;
}

void error_response(int status, cJSON* json) {
    const char* error = field(json, "error");
    if (skip_incremental_conflict(status, error)) return;
    if (status == 404 && mode == WORKBENCH_SYNC) {
        step_done("VP 工作台端点暂不可用");
        return;
    }
    if (status == 404 && mode == BOOK_STATUS) {
        sync_succeeded = true;
        step_done("阅读记录已上传，网站暂未启用书籍状态");
        return;
    }
    if(!strcmp(error,"cloud_changed")&&mode==BOOK_SEND&&compare_upload&&book_batch){allowed_version=UINT32_MAX;mode=BOOK_CHECK;due=millis();say("云端刚有更新，重新检查…");return;}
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
unsigned tls_error_magnitude(int code){return code<0?0U-static_cast<unsigned>(code):static_cast<unsigned>(code);}
const char* network_failure_message(const Job* job){
    if(job->overflow)return "服务器响应过大，已停止接收";
    if(job->cert_flags&(MBEDTLS_X509_BADCERT_EXPIRED|MBEDTLS_X509_BADCERT_FUTURE))return "证书日期校验失败，请核对本机日期和校时结果";
    if(job->cert_flags&MBEDTLS_X509_BADCERT_CN_MISMATCH)return "证书域名不匹配，请更换网络后重试";
    if(job->cert_flags||tls_error_magnitude(job->tls_code)==0x2700)return "服务器证书验证失败，请检查证书链或网络";
    if(job->tls_error==ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME)return "域名解析失败，请检查 DNS 或更换网络";
    if(job->transport_error==ESP_ERR_TIMEOUT||job->transport_error==ESP_ERR_HTTP_EAGAIN||job->tls_error==ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT||job->socket_error==ETIMEDOUT||job->socket_error==EAGAIN)return "网络请求等待超时，请重试或更换网络";
    if(job->transport_error==ESP_ERR_NO_MEM)return "网络请求内存不足，请退出书籍后重试";
    if(tls_error_magnitude(job->tls_code)==0x7280)return "TLS 握手连接提前断开，请重试或更换网络";
    if(job->tls_error==ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED||job->tls_code)return "TLS 握手失败，请重试或更换网络";
    if(job->transport_error==ESP_ERR_HTTP_CONNECTION_CLOSED)return "服务器连接中断，请重试";
    return "无法连接云端，请检查网络；详细错误见上一行";
}
bool decode_book_recovery(const cJSON* book, const char* id, ReaderBookSnapshot& out) {
    if (!cJSON_IsObject(book) || strcmp(field(book, "book_id"), id)) return false;

    bool valid = true;
    auto unsigned_number = [&](const cJSON* object, const char* name, uint64_t maximum) -> uint64_t {
        const auto* value = cJSON_GetObjectItemCaseSensitive(object, name);
        if (cJSON_IsNumber(value) && value->valuedouble >= 0 && value->valuedouble <= maximum) {
            const auto number = static_cast<uint64_t>(value->valuedouble);
            if (value->valuedouble == number) return number;
        }
        valid = false;
        return 0;
    };
    snprintf(out.book_id, sizeof(out.book_id), "%s", id);
    snprintf(out.title, sizeof(out.title), "%s", field(book, "title"));
    out.state.reading_seconds = unsigned_number(book, "reading_seconds", 9007199254740991ULL);
    out.state.position_offset = unsigned_number(book, "position_offset", UINT32_MAX);
    out.state.position_flags = unsigned_number(book, "position_flags", UINT32_MAX);
    out.page_index = -1;  // Keep the existing on-card snapshot layout.
    const auto* marks = cJSON_GetObjectItemCaseSensitive(book, "bookmarks");
    if (!cJSON_IsArray(marks) || cJSON_GetArraySize(marks) != READER_BOOKMARK_COUNT) return false;
    for (int i = 0; i < READER_BOOKMARK_COUNT; ++i) {
        const auto* mark = cJSON_GetArrayItem(marks, i);
        out.state.bookmark_offsets[i] = unsigned_number(mark, "offset", UINT32_MAX);
        out.state.bookmark_flags[i] = unsigned_number(mark, "flags", UINT32_MAX);
        out.bookmark_pages[i] = -1;
    }
    return valid;
}

void handle(Job* job) {
    if (cancelled) { finish(nullptr); return; }
    if(job->status<0){
        if(job->image_error[0]){say(job->image_error);finish("封面图片未保存，旧封面保留；详情见上一行");return;}
        char detail[160];snprintf(detail,sizeof(detail),"错误 %X / TLS %X / %X / 证书 %X / errno %d · %lu秒",(unsigned)job->transport_error,(unsigned)job->tls_error,tls_error_magnitude(job->tls_code),(unsigned)job->cert_flags,job->socket_error,(unsigned long)(job->elapsed_ms/1000));
        say(detail);Serial.printf("reader HTTPS: err=%x tls=%x code=%x cert=%x errno=%d elapsed_ms=%lu\n",(unsigned)job->transport_error,(unsigned)job->tls_error,tls_error_magnitude(job->tls_code),(unsigned)job->cert_flags,job->socket_error,(unsigned long)job->elapsed_ms);
        finish(network_failure_message(job));return;
    }
    cJSON* json = cJSON_Parse(job->response);
    if (job->status != 200 || !json) {
        error_response(job->status, json); cJSON_Delete(json); return;
    }
    if (mode == WORKBENCH_SYNC) {
        if (workbench_accept(json)) step_done("VP 工作台已同步");
        else finish("VP 工作台数据未能保存");
    } else if (mode == BOOK_STATUS) {
        const cJSON* accepted = cJSON_GetObjectItemCaseSensitive(json, "accepted");
        bool saved = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ok")) &&
            cJSON_IsNumber(accepted) && accepted->valuedouble == status_count;
        for (size_t i = 0; saved && i < status_count; ++i)
            saved = reader_storage_ack_book_status(user_id, status_batch[i]);
        if (!saved) finish("书籍状态同步未确认，待下次同步");
        else due = millis();
    } else if(mode==BOOK_CHECK){
        const cJSON* v=cJSON_GetObjectItemCaseSensitive(json,"version");
        if(!cJSON_IsNumber(v)||v->valuedouble<0||v->valuedouble>UINT32_MAX||v->valuedouble!=(uint32_t)v->valuedouble){finish("云端版本无效");cJSON_Delete(json);return;}
        remote_version=(uint32_t)v->valuedouble;uint32_t seen=0;
        reader_storage_cloud_version(user_id,book_batch[0].book_id,&seen,false);
        if(full_preflight){
            if(!remember_full_version(book_batch[0].book_id,remote_version))finish("检查列表内存不足，请缩小同步范围");
            else{
                auto& result=checked_books[checked_count-1].result;
                snprintf(result.title,sizeof(result.title),"%s",book_batch[0].title[0]?book_batch[0].title:book_batch[0].book_id);
                result.local_seconds=book_batch[0].state.reading_seconds;
                const cJSON* remote=cJSON_GetObjectItemCaseSensitive(json,"book");
                const cJSON* seconds=cJSON_GetObjectItemCaseSensitive(remote,"reading_seconds");
                result.cloud_seconds=cJSON_IsNumber(seconds)&&seconds->valuedouble>=0?(uint64_t)seconds->valuedouble:0;
                if(remote_version!=seen)++changed_count;
                strcpy(book_cursor,book_batch[0].book_id);mode=BOOK_SYNC;due=millis();
                char progress[96];snprintf(progress,sizeof(progress),"已检查 %u 本，云端变化 %u 本",(unsigned)checked_count,(unsigned)changed_count);say(progress);
            }
            cJSON_Delete(json);return;
        }
        if(compare_upload&&remote_version!=seen&&remote_version!=allowed_version&&!full_version_approved(book_batch[0].book_id,remote_version)){
            if(manual_sync&&full_approved){finish("确认后云端再次更新，已停止；请重新批量检查");cJSON_Delete(json);return;}
            batch_conflict=false;paused_stage=all_sync_stage;conflict_pending=true;automatic_pending=false;finish("云端与上次不同，请选择上传本地或下载云端");
        }else if((download_only&&!force_upload)||take_cloud){
            const cJSON* b=cJSON_GetObjectItemCaseSensitive(json,"book");ReaderBookSnapshot value={};
            bool ok = true;
            if (remote_version) {
                ok = decode_book_recovery(b, book_batch[0].book_id, value) && !reader_document_is_open() &&
                     reader_storage_restore_snapshot(user_id, value, sysmode_rtc_timestamp(), download_only && !compare_upload) &&
                     reader_storage_cloud_version(user_id, value.book_id, &remote_version, true);
            }
            if (auto* report = current_report()) report->cloud_seconds = value.state.reading_seconds;
            if(!ok)finish("下载未应用，请退出书籍后重试");
            else{finish_book_report(remote_version?2:4);strcpy(book_cursor,book_batch[0].book_id);take_cloud=false;force_upload=false;allowed_version=UINT32_MAX;mode=BOOK_SYNC;due=millis();say(remote_version?(compare_upload?"已应用云端进度与书签":"已用云端覆盖本地时长、进度与书签"):"云端尚无这本书的记录");}
        }else{
            ReaderBookReceipt receipt={};
            if(!force_upload&&remote_version==seen&&!(manual_sync&&!incremental_mode)&&reader_storage_book_receipt(user_id,book_batch[0].book_id,&receipt)&&receipt.revision>=book_batch[0].revision){
                finish_book_report(3);strcpy(book_cursor,book_batch[0].book_id);mode=BOOK_SYNC;due=millis();
            }else{allowed_version=UINT32_MAX;mode=BOOK_SEND;due=millis();}
        }
    }else if(mode==ALARM_SYNC){
        const cJSON* rev=cJSON_GetObjectItemCaseSensitive(json,"revision");
        const cJSON* minutes=cJSON_GetObjectItemCaseSensitive(json,"minutes");
        const cJSON* enabled=cJSON_GetObjectItemCaseSensitive(json,"enabled");
        if(!cJSON_IsNumber(rev)||rev->valuedouble<0||rev->valuedouble>UINT32_MAX||rev->valuedouble!=(uint32_t)rev->valuedouble||!cJSON_IsNumber(minutes)||minutes->valuedouble!=minutes->valueint||!cJSON_IsBool(enabled))finish("闹钟响应无效");
        else if(rev->valuedouble==0)step_done("尚未配置云端闹钟");
        else {
            ReaderAlarmEntry entries[READER_ALARM_MAX]={};size_t count=0;
            cJSON* list=cJSON_GetObjectItemCaseSensitive(json,"alarms");bool valid=true;
            if(cJSON_IsArray(list)){
                count=cJSON_GetArraySize(list);valid=count>0&&count<=READER_ALARM_MAX;
                for(size_t i=0;valid&&i<count;++i){const cJSON* item=cJSON_GetArrayItem(list,i);const cJSON* m=cJSON_GetObjectItemCaseSensitive(item,"minutes");const cJSON* e=cJSON_GetObjectItemCaseSensitive(item,"enabled");
                    valid=cJSON_IsNumber(m)&&m->valuedouble==m->valueint&&m->valueint>=0&&m->valueint<1440&&cJSON_IsBool(e);
                    if(valid){entries[i]={(uint16_t)m->valueint,(bool)cJSON_IsTrue(e)};
                      const cJSON* days=cJSON_GetObjectItemCaseSensitive(item,"weekdays"),*once=cJSON_GetObjectItemCaseSensitive(item,"once_day");
                      const cJSON* cover=cJSON_GetObjectItemCaseSensitive(item,"cover_id");
                      if(days){valid=cJSON_IsNumber(days)&&days->valuedouble==days->valueint&&days->valueint>=0&&days->valueint<=127;if(valid)entries[i].weekdays=days->valueint;}
                      if(once){valid=valid&&cJSON_IsNumber(once)&&once->valuedouble==once->valueint&&once->valueint>=0&&once->valueint<=84005;if(valid)entries[i].once_day=once->valueint;}
                      if(cover){valid=valid&&cJSON_IsNumber(cover)&&cover->valuedouble==cover->valueint&&cover->valueint>=0&&cover->valueint<=READER_ALARM_COVER_MAX;if(valid)entries[i].cover_id=cover->valueint;}
                      valid=valid&&(entries[i].weekdays||entries[i].once_day);
                    }
                }
            }else{count=1;entries[0]={(uint16_t)minutes->valueint,true};}
            if(!valid||!reader_alarm_save_many((uint32_t)rev->valuedouble,cJSON_IsTrue(enabled),entries,count,token)){finish("闹钟校验或保存失败");cJSON_Delete(json);return;}
            for (size_t i = 0; i < count; ++i)
                if (entries[i].cover_id) pending_alarm_covers |= 1U << entries[i].cover_id;
            say("闹钟已缓存，确认云端版本");
            if(!reader_alarm_uses_local())sysmode_alarm_reconfigure();
            alarm_revision=(uint32_t)rev->valuedouble;
            cJSON* ack=cJSON_CreateObject();cJSON_AddNumberToObject(ack,"revision",alarm_revision);
            char* body=cJSON_PrintUnformatted(ack);cJSON_Delete(ack);
            if(body){mode=ALARM_ACK;launch("alarm/ack",body);}else finish("闹钟已保存，云端确认失败");
        }
    }else if(mode==ALARM_ACK){
        const cJSON* applied=cJSON_GetObjectItemCaseSensitive(json,"applied_revision");
        if(cJSON_IsNumber(applied)&&applied->valuedouble==alarm_revision){alarm_cover_sync=true;mode=COVER_SYNC;due=millis();say("同步闹钟默认背景");}else finish("闹钟已保存，云端确认失败");
    }else if(mode==BOOK_SEND){
        const cJSON* accepted=cJSON_GetObjectItemCaseSensitive(json,"accepted");
        if(!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json,"ok"))||!cJSON_IsNumber(accepted)||accepted->valuedouble!=book_count)finish("书籍备份确认失败，请重试");
        else{
            const cJSON* cv=cJSON_GetObjectItemCaseSensitive(json,"cloud_version");
            bool saved=cJSON_IsNumber(cv)&&cv->valuedouble>0&&cv->valuedouble<=UINT32_MAX&&cv->valuedouble==(uint32_t)cv->valuedouble&&(!(pending_only||compare_upload)||cv->valuedouble==remote_version+1);
            if(saved){remote_version=(uint32_t)cv->valuedouble;saved=reader_storage_cloud_version(user_id,book_batch[0].book_id,&remote_version,true);}
            for(size_t i=0;saved&&i<book_count;++i)if(!reader_storage_book_ack(user_id,book_batch[i],sysmode_rtc_timestamp()))saved=false;
            if(!saved)finish("云端已保存，本地回执失败，下次重试");
            else{finish_book_report(1);strcpy(book_cursor,full_cursor.book_id);force_upload=false;take_cloud=false;mode=BOOK_SYNC;due=millis();say("进度和时间已确认，本地回执已保存");}
        }
    }else if (mode == COVER_SYNC) {
        if(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json,"unchanged"))){step_done(alarm_cover_sync?"云端闹钟背景已是最新":"云端开机封面已是最新");}
        else if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(json, "compatible"))) {
            finish("屏幕尺寸已变化，请在网页重新发布封面");
        } else if (!cJSON_IsString(cJSON_GetObjectItemCaseSensitive(json, "document_json"))) {
            step_done(alarm_cover_sync?"闹钟已同步，使用默认界面":"尺寸已上报，尚无云端封面");
        } else {
            say("下载完成");
            say("校验并保存到 SD 卡…");
            cover_result[0] = 0;
            const bool saved = boot_cover_accept(json, token, cover_width, cover_height,
                                                 cover_result, sizeof(cover_result),alarm_cover_sync,alarm_cover_id);
            cJSON* ack = cJSON_CreateObject();
            const cJSON* rev = cJSON_GetObjectItemCaseSensitive(json, "revision");
            bool ok = ack && cJSON_IsNumber(rev) &&
                cJSON_AddNumberToObject(ack, "revision", rev->valuedouble) &&
                cJSON_AddStringToObject(ack, "binding_id", field(json, "binding_id")) &&
                cJSON_AddStringToObject(ack, "checksum", field(json, "checksum"))&&cJSON_AddStringToObject(ack,"purpose",alarm_cover_sync?"alarm":"boot");
            if (ok && alarm_cover_id) ok = cJSON_AddNumberToObject(ack, "cover_id", alarm_cover_id);
            if (ok && !saved) ok = cJSON_AddStringToObject(ack, "error", cover_result);
            char* body = ok ? cJSON_PrintUnformatted(ack) : nullptr;
            cJSON_Delete(ack);
            if (saved) say("本地保存成功，正在确认云端版本…");
            if (saved) {
                const bool local_active = boot_cover_uses_local(alarm_cover_sync);
                const char* result = alarm_cover_sync
                    ? (local_active ? "云端闹钟背景已缓存，当前使用本机版" : "云端闹钟背景已缓存")
                    : (local_active ? "云端开机封面已缓存，当前使用本机版" : "云端开机封面已缓存，下次开机生效");
                snprintf(cover_result, sizeof(cover_result), "%s", result);
            }
            if (body) { mode = COVER_ACK; launch("cover/ack", body); }
            else finish(saved ? "封面已保存，状态确认失败，可重试" : cover_result);
        }
    } else if (mode == COVER_ACK) {
        if(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json,"ok")))step_done(cover_result);else finish("封面状态确认失败，可重试");
    } else if (mode == UNBIND) {
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ok"))) {
            // The server revokes the token; local history and upload receipts stay.
            bound = false; blocked = false; user_id = 0;
            automatic_pending = false;
            memset(token, 0, sizeof(token));
            prefs.remove("token"); prefs.remove("user"); prefs.remove("name");
            prefs.putBool("blocked", false);
            snprintf(account, sizeof(account), "未登录（扫码绑定）");
            reader_alarm_clear();sysmode_alarm_reconfigure();
            const bool reset=reset_after_unbind;
            finish("已取消绑定，阅读历史保留");
            if(reset)reset_local_card();
        } else finish("解绑响应不完整，请重试");
    } else if (mode == SYNC) {
        const cJSON* accepted = cJSON_GetObjectItemCaseSensitive(json, "accepted");
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "ok")) ||
            !cJSON_IsNumber(accepted) || accepted->valuedouble != batch_count) {
            finish("同步响应不完整，记录保留待重试");
        } else {
            bool ack = true;
            for (size_t i = 0; i < batch_count; ++i)
                if (!reader_storage_daily_ack(user_id, "000000000000", batch[i])) ack = false;
            uploaded += batch_count;
            if (manual_sync && !incremental_mode && ack && batch_count) {
                full_cursor = batch[batch_count - 1];
                full_cursor_valid = true;
            }
            if (!ack) finish("云端已接收，本地确认失败；重试不会重复累计");
            else { due = millis(); say("正在同步阅读记录…"); }
        }
    } else if (!strcmp(field(json, "state"), "bound")) {
        const cJSON* uid = cJSON_GetObjectItemCaseSensitive(json, "vp_user_id");
        if (strcmp(field(json, "device_id"), device_id) || !cJSON_IsNumber(uid) ||
            uid->valuedouble < 1 || uid->valuedouble > UINT32_MAX ||
            uid->valuedouble != static_cast<uint32_t>(uid->valuedouble)) {
            finish("绑定响应不完整，请重试");
        } else {
            char next_account[sizeof(account)];
            snprintf(next_account, sizeof(next_account), "已绑定：%s", field(json, "display_name"));
            const bool changed = mode != SYNC_CHECK || !bound || blocked || user_id != static_cast<uint32_t>(uid->valuedouble) ||
                                 strcmp(account, next_account);
            user_id = static_cast<uint32_t>(uid->valuedouble);
            snprintf(account, sizeof(account), "%s", next_account);
            bound = true; blocked = false;
            // The sync preflight runs frequently; unchanged account data must not rewrite NVS.
            const bool saved = !changed || (prefs.putUInt("user", user_id) == sizeof(uint32_t) &&
                prefs.putString("name", account) == strlen(account));
            if (changed) prefs.putBool("blocked", false);
            if (mode == SYNC_CHECK) {
                mode = (download_only||full_preflight)?BOOK_SYNC:SYNC;
                say(download_only?"下载并覆盖待看、书架、完成记录":
                    manual_sync&&!incremental_mode?"上传待看、书架、完成的记录":
                    compare_upload?"对比书架记录":"补传书架和已完成书籍的记录");
                due = millis();
                say("正在同步阅读记录…");
            } else finish(saved ? "绑定有效" : "绑定成功，账号显示保存失败；可重新检查");
        }
    } else if (!strcmp(field(json, "state"), "pending")) {
        if (mode == START) {
            const char* url = field(json, "qr_url");
            const String prefix = String(kReaderCloudOrigin) + "/reader/bind?";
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
void step_done(const char* text){
 say(text);
 if ((mode == COVER_SYNC || mode == COVER_ACK) && alarm_cover_sync && pending_alarm_covers) {
    for (unsigned id = 1; id <= READER_ALARM_COVER_MAX; ++id) {
        if (!(pending_alarm_covers & (1U << id))) continue;
        pending_alarm_covers &= ~(1U << id);
        alarm_cover_id = id;
        mode = COVER_SYNC;
        due = millis();
        return;
    }
 }
 if(all_sync_stage==1){all_sync_stage=2;mode=ALARM_SYNC;due=millis();say("同步闹钟配置");return;}
 if(all_sync_stage==2){all_sync_stage=3;alarm_cover_sync=false;alarm_cover_id=0;mode=COVER_SYNC;due=millis();say("同步开机封面");return;}
 if ((mode == COVER_SYNC || mode == COVER_ACK) && boot_cover_has_workbench_layers()) {
    mode = WORKBENCH_SYNC; due = millis(); say("同步 VP 工作台"); return;
 }
 if(all_sync_stage==3)finish("一键同步完成");else finish(nullptr);
}

}

void reader_cloud_init() {
    if (ready) return;
    uint8_t mac[6] = {};
    esp_efuse_mac_get_default(mac);
    for (size_t i = 0; i < 6; ++i) snprintf(device_id + 2 * i, 3, "%02X", mac[i]);
    ready = prefs.begin("reader_cloud", false);
    if (!results) results = xQueueCreate(1, sizeof(Job*));
    if (ready) {
        offline = prefs.getBool("offline", false);
        prefs.getString("token", token, sizeof(token));
        user_id = prefs.getUInt("user", 0);
        bound = user_id && strlen(token) == 64;
        blocked = prefs.getBool("blocked", false);
        if (bound) prefs.getString("name", account, sizeof(account));
    }
    if (!bound) snprintf(account, sizeof(account), "未登录（扫码绑定）");
}
bool reader_cloud_configured() { return kReaderCloudOrigin[0] != '\0'; }
bool reader_cloud_offline() { return offline; }
bool reader_cloud_set_offline(bool enabled) {
    if (enabled == offline) return true;
    if (enabled && reader_cloud_busy()) return false;
    if (!ready || prefs.putBool("offline", enabled) != 1) return false;
    offline = enabled;
    if (offline) {
        automatic_pending = false;
        workbench_pending = false;
        conflict_pending = batch_conflict = false;
        report_ready = false;
        cover_log.clear();
        offline_blocks_request();
    } else {
        cover_log.clear();
        say("离线模式已关闭");
    }
    return true;
}
void reader_cloud_poll() {
    if (offline) return;
    Job* done = nullptr;
    if (results && xQueueReceive(results, &done, 0) == pdTRUE) {
        inflight = nullptr;
        handle(done);
        cJSON_free(done->body);
        memset(done->authorization, 0, sizeof(done->authorization));
        free(done);
    }
    if (mode == IDLE) {
        if (cover_workbench_wait) return;
        if (workbench_pending) {
            workbench_pending = false;
            if (bound && !blocked && local_network::can_use_saved_station() && begin(WORKBENCH_SYNC)) return;
        }
        if (automatic_pending) {
            automatic_pending = false;
            if (app_settings_sync_enabled()&&!conflict_pending) reader_cloud_sync(false);
        }
        return;
    }
    power_note_activity();
    if (inflight) return;
    if (cancelled) { finish(nullptr); return; }
    if ((mode == SYNC || mode == SYNC_CHECK || mode == BOOK_STATUS) && !manual_sync && !app_settings_sync_enabled()) {
        finish("自动同步已关闭"); return;
    }
    if (mode == PAIR && static_cast<int32_t>(millis() - expires) >= 0) {
        finish("二维码已过期，按确认键重新申请"); return;
    }
    if (WiFi.status() != WL_CONNECTED || !WiFi.localIP()[0]) {
        if (millis() - connect_started > WIFI_WAIT_MS) finish("Wi-Fi等待20秒仍未连接，请先配置网络");
        return;
    }
    connect_started = millis();
    network_time_poll();
    if (network_time_pending() &&
        !(mode == WORKBENCH_SYNC && cover_workbench_wait && sysmode_rtc_timestamp() >= 1577836800ULL)) {
        if (mode != COVER_SYNC && mode != PAIR && strcmp(message, "正在校准网络时间…")) say("正在校准网络时间…");
        return;
    }
    if(!calibration_logged){say(network_time_succeeded()?"校准完成":"校准失败，沿用本机时间");calibration_logged=true;}
    if (static_cast<int32_t>(millis() - due) < 0) return;
    if (mode == COVER_SYNC) {
        say(network_time_succeeded() ? "校准完成" : "校准失败，沿用本机时间");
        cJSON* body = cJSON_CreateObject();
        const bool ok = body && cJSON_AddNumberToObject(body, "width", cover_width) &&
            cJSON_AddNumberToObject(body, "height", cover_height)&&cJSON_AddNumberToObject(body,"known_revision",boot_cover_cached_revision(token,cover_width,cover_height,alarm_cover_sync,alarm_cover_id))&&cJSON_AddStringToObject(body,"purpose",alarm_cover_sync?"alarm":"boot")&&
            (!alarm_cover_id || cJSON_AddNumberToObject(body, "cover_id", alarm_cover_id));
        char* payload = ok ? cJSON_PrintUnformatted(body) : nullptr;
        cJSON_Delete(body);
        if (!payload) { finish("无法生成封面同步请求"); return; }
        say(alarm_cover_sync?"下载闹钟背景与图片…":"下载开机封面与图片…");
        launch("cover/sync", payload);
    } else if (mode == START) {
        cJSON* body = cJSON_CreateObject();
        const bool ok = body && cJSON_AddStringToObject(body, "device_id", device_id) &&
            cJSON_AddStringToObject(body, "device_token", token) &&
            cJSON_AddStringToObject(body, "model", "Terminator-S3") &&
            cJSON_AddStringToObject(body, "firmware", reader_firmware_tag());
        char* payload = ok ? cJSON_PrintUnformatted(body) : nullptr;
        cJSON_Delete(body);
        if (!payload) { finish("无法生成绑定请求"); return; }
        say("申请账号绑定二维码…");
        launch("bind/start", payload);
    } else if (mode == WORKBENCH_SYNC) {
        launch("workbench-cover", nullptr);
    } else if(mode==ALARM_SYNC){say("检查并下载闹钟配置");launch("alarm/sync",nullptr);
    } else if(mode==BOOK_CHECK){char path[80];snprintf(path,sizeof(path),"reading/state?book_id=%s&position_format=offsets",book_batch[0].book_id);launch(path,nullptr);
    } else if(mode==BOOK_SYNC||mode==BOOK_SEND){if(char* body=books_body())launch("reading/books",body);
    } else if (mode == BOOK_STATUS) {
        if (char* body = book_status_body()) launch("reading/book-status", body);
    } else if (mode == SYNC) {
        if (char* body = sync_body()) launch("reading/sync", body);
    } else if (mode == UNBIND) {
        char* body = static_cast<char*>(cJSON_malloc(17));
        if (!body) { finish("内存不足，请稍后重试"); return; }
        strcpy(body, "{\"confirm\":true}");
        say("撤销设备绑定…");
        launch("device/unbind", body);
    } else {say("检查账号与设备授权…");launch("device", nullptr);}
}
void reader_cloud_check_account() {
    if (!offline_blocks_request() && bound) begin(ACCOUNT);
}
bool reader_cloud_unbind() {
    if (offline_blocks_request()) return false;
    if (!bound) { say("当前未绑定账号"); return false; }
    if (mode != IDLE || inflight) { say("正在联网，请稍候再试"); return false; }
    automatic_pending = false;
    return begin(UNBIND);
}
bool reader_cloud_start_binding() {
    if (!reader_cloud_configured()) { say("未配置云端服务"); return false; }
    if (offline_blocks_request()) return false;
    if (mode != IDLE || inflight) return false;
    return ensure_token() && begin(START);
}
void reader_cloud_cancel_binding() {
    if (mode == START || mode == PAIR || mode == ACCOUNT) {
        cancelled = true;
        if (!inflight) finish(nullptr);
    }
}
bool reader_cloud_sync(bool manual,bool full) {
    if (!reader_cloud_configured()) {
        if (manual) say("未配置云端服务");
        return false;
    }
    if (offline) {
        if (manual) offline_blocks_request();
        return false;
    }
    if (!bound) { if (manual) say("请先在账号页扫码绑定"); return false; }
    if (blocked) { if (manual) say("授权已暂停，请在账号页检查或到网站处理"); return false; }
    if (mode != IDLE || inflight) {
        if (!manual) automatic_pending = true;
        return false;
    }
    if(manual && reader_document_is_open()){say("请先退出书籍再同步，避免覆盖当前书签");return false;}
    if(conflict_pending){if(!manual){say("请先处理云端变化提示");return false;}conflict_pending=false;}
    download_only=false;take_cloud=false;force_upload=false;allowed_version=UINT32_MAX;
    checked_count=changed_count=skipped_conflicts=0;full_approved=batch_conflict=false;full_preflight=false;compare_upload=false;pending_only=!manual||!full;reading_flow=true;report_ready=false;if(manual)automatic_pending=false;
    manual_sync = manual;incremental_mode=!manual||!full; uploaded = 0; sync_succeeded = false;
    full_cursor_valid = false;book_cursor[0]=0;
    if(!prepare_source()){say("TF卡记录来源无法读取，请检查卡片");return false;}
    if(!reader_storage_refresh_primary_shelf(manual&&full,!manual,true)){say("无法读取书籍索引，请检查TF卡");return false;}
    // Refresh the firmware tag even when there are no reading records to send.
    return begin(SYNC_CHECK);
}
bool reader_cloud_sync_cover(int width, int height) {
    if (offline_blocks_request()) return false;
    if (mode != IDLE || inflight) {
        if(!cover_logging){cover_log.clear();cover_log.append("其他网络任务进行中，请稍后重新同步");++revision;}
        return false;
    }
    cover_log.clear();cover_logging = true;
    if (!bound) { finish("请先在账号页扫码绑定"); return false; }
    if (width < 100 || height < width || height > 4096) { finish("开机封面仅支持竖屏"); return false; }
    cover_width = width; cover_height = height;alarm_cover_sync=false;
    const bool ok = begin(COVER_SYNC);
    if(!ok)cover_logging=false;
    return ok;
}
ReaderCoverLog& reader_cloud_cover_log() { return cover_log; }

bool reader_cloud_sync_workbench() {
    if (offline_blocks_request()) return false;
    if (!bound || blocked) { say("请先绑定有效的 VP 账号"); return false; }
    return begin(WORKBENCH_SYNC);
}

void reader_cloud_queue_workbench() {
    if (!offline && bound && !blocked && mode != WORKBENCH_SYNC) workbench_pending = true;
}

void reader_cloud_refresh_workbench_for_cover() {
    reader_cloud_init();
    if (offline || !bound || blocked) return;
    local_network::init();
    if (!local_network::can_use_saved_station()) return;
    workbench_pending = false;
    const bool started = mode == IDLE && begin(WORKBENCH_SYNC);
    if (mode != WORKBENCH_SYNC || cancelled) return;
    const uint32_t start = millis();
    cover_workbench_wait = true;
    while (mode == WORKBENCH_SYNC && millis() - start < COVER_WORKBENCH_WAIT_MS) {
        reader_cloud_poll();
        t2_btn_capture_poll();
        if (t2_btn_capture_pending()) break;
        if (mode == WORKBENCH_SYNC) delay(20);
    }
    cover_workbench_wait = false;
    if (started && mode == WORKBENCH_SYNC) {
        if (inflight) cancelled = true;
        else finish("VP 工作台暂不可用");
    }
}

const ReaderWorkbenchSnapshot* reader_cloud_workbench() {
    uint8_t binding[32];
    if (!workbench_binding(binding)) return nullptr;
    if (!workbench_cache) {
        workbench_cache = static_cast<ReaderWorkbenchSnapshot*>(ps_malloc(sizeof(*workbench_cache)));
        if (!workbench_cache) return nullptr;
        *workbench_cache = {};
        reader_storage_workbench_cache(*workbench_cache, false);
    }
    return workbench_cache->generated_at && !memcmp(workbench_cache->binding, binding, sizeof(binding))
        ? workbench_cache : nullptr;
}

void reader_cloud_queue_reading_sync(bool primary) {
    if(!offline && primary && app_settings_sync_enabled() && reader_cloud_configured()) automatic_pending = true;
}
bool reader_cloud_pending() { return reader_cloud_busy() || automatic_pending; }
bool reader_cloud_busy() { return mode != IDLE || inflight; }
bool reader_cloud_bound() { return bound; }
uint32_t reader_cloud_revision() { return revision; }
const char* reader_cloud_device_id() { return device_id; }
const char* reader_cloud_account() { return reader_cloud_configured() ? account : "未配置云端服务"; }
const char* reader_cloud_message() { return message; }
const char* reader_cloud_qr_url() { return qr_url; }

bool reader_cloud_sync_succeeded() { return sync_succeeded; }

bool reader_cloud_sync_alarm(int width,int height){
    if (offline_blocks_request()) return false;
    cover_width=width;cover_height=height;
    if(!bound){say("请先扫码绑定账号");return false;}return begin(ALARM_SYNC);
}
bool reader_cloud_reset_card(){
    if (bound && offline_blocks_request()) return false;
    if(reader_cloud_busy()){say("请等待网络任务结束后重试清理");return false;}
    if(reader_document_is_open()){say("请先退出当前书籍");return false;}
    automatic_pending=false;
    if(bound){if(!begin(UNBIND))return false;reset_after_unbind=true;return true;}
    prefs.remove("token");prefs.remove("user");prefs.remove("name");token[0]=0;user_id=0;blocked=false;
    reset_local_card();return true;
}

bool reader_cloud_cached_bookmarks(const char* book_id,uint32_t* offsets,uint32_t* flags){
    return false; // Cloud state is applied only through explicit download confirmation.
}

bool reader_cloud_sync_normal(){if(!reader_cloud_sync(true,false))return false;compare_upload=true;pending_only=false;full_preflight=true;return true;}
bool reader_cloud_sync_incremental(){return reader_cloud_sync(true,false);}
bool reader_cloud_sync_all(int width,int height){
 if(width<100||height<width||height>4096){say("屏幕尺寸无效");return false;}
 if(!reader_cloud_sync_incremental())return false;cover_width=width;cover_height=height;all_sync_stage=1;return true;
}
uint32_t reader_cloud_user_id(){return user_id;}
bool reader_cloud_has_local_changes(){
 if(!user_id)return false;
 if(reader_cloud_busy())return true;
 if(!reader_storage_refresh_primary_shelf(false,true,true))return true;
 ReaderDailyRecord daily;ReaderBookSnapshot book;
 if (reader_storage_daily_pending(user_id,"000000000000",&daily,1,true,true)>0||
     reader_storage_snapshots(&book,1,nullptr,user_id,true,true)>0) return true;
 ReaderBookStatusUpdate status;
 size_t cursor = 0, count = 0;
 return !reader_storage_pending_book_statuses(user_id, &status, 1, cursor, count) || count > 0;
}

bool reader_cloud_download(){
 if(!reader_cloud_sync(true,true))return false;
 download_only=true;pending_only=false;return true;
}
bool reader_cloud_conflict_pending(){return conflict_pending;}
bool reader_cloud_conflict_is_batch(){return batch_conflict;}
const char* reader_cloud_conflict_title(){
 if(batch_conflict){static char summary[96];snprintf(summary,sizeof(summary),"本次共 %u 本，其中 %u 本云端版本有变化",(unsigned)checked_count,(unsigned)changed_count);return summary;}
 return book_batch?(book_batch[0].title[0]?book_batch[0].title:book_batch[0].book_id):"";}
void reader_cloud_resolve_conflict(int choice){
 if(offline_blocks_request())return;
 if(!conflict_pending||reader_cloud_busy())return;
 if(!choice){conflict_pending=false;automatic_pending=false;finish("已暂缓，本地和云端记录保留");return;}
 if(reader_document_is_open()){say("请先退出书籍再处理云端变化");return;}
 if(batch_conflict){
     conflict_pending=false;batch_conflict=false;full_approved=true;
     download_only=choice==2;take_cloud=force_upload=false;allowed_version=UINT32_MAX;book_cursor[0]=0;
     begin(download_only?BOOK_SYNC:SYNC);all_sync_stage=paused_stage;return;
 }
 conflict_pending=false;take_cloud=choice==2;force_upload=choice==1;allowed_version=remote_version;
 // Re-check the exact version the user approved before applying either direction.
 begin(BOOK_CHECK);all_sync_stage=paused_stage;
}

size_t reader_cloud_report_count(){return checked_count;}
bool reader_cloud_report_item(size_t index,ReaderCloudBookResult* out){if(!out||index>=checked_count)return false;*out=checked_books[index].result;return true;}
bool reader_cloud_take_report_ready(){bool ready=report_ready;report_ready=false;return ready;}
