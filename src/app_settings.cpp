#include "app_settings.h"

#include "FastEPD.h"
#include "btn.h"
#include "img.h"
#include "loading_ui.h"
#include "power.h"
#include "page_screenshot.h"
#include "reader_storage.h"
#include "reader_cloud.h"
#include "network_time.h"
#include "reader_cloud_protocol.h"
#include "sysmode.h"
#include "utf8font.h"
#include "ui_layout.h"
#include "ui_text.h"
#include <Arduino.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <qrcode.h>
#include <esp_wifi.h>
#include <SD_MMC.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

namespace {

enum View : uint8_t {
    VIEW_ROOT,
    VIEW_NETWORK_TRANSFER,
    VIEW_SYSTEM,
    VIEW_WIFI,
    VIEW_READER,
    VIEW_READING_STATS,
    VIEW_READING_DETAIL,
    VIEW_FOOTER_RIGHT,
    VIEW_FOOTER_CENTER,
    VIEW_FONT,
    VIEW_GALLERY,
    VIEW_GALLERY_TYPE,
    VIEW_GALLERY_GRAY,
    VIEW_GALLERY_SIZE,
    VIEW_FOLDER,
    VIEW_MISC,
    VIEW_DEBUG,
    VIEW_ACCOUNT,
    VIEW_UNBIND,
    VIEW_PRIVACY,
    VIEW_SYNC,
    VIEW_DEBUG_GRAYSCALE,
};

FASTEPD* g_disp = nullptr;
Preferences g_prefs;
WebServer g_server(80);
bool g_prefs_ready = false;
bool g_server_ready = false;
bool g_routes_ready = false;
bool g_wifi_driver_stopped = false;
bool g_wifi_enabled = false;
bool g_wifi_ui = false;
bool g_cloud_wifi_lease = false;
bool g_wifi_config_pending = false;
bool g_last_connected = false;
bool g_wifi_display_dirty = false;
uint32_t g_last_wifi_poll = 0;
uint32_t g_wifi_entry_count = 0;
int g_x = 0, g_y = 0, g_right = 0, g_line_h = 100;
UiLayout g_ui = {2070};
int g_select = 0, g_previous = 0, g_page = 0;
int g_parent_select = 0;
View g_view = VIEW_ROOT;
bool g_direct_section = false;
int g_reader_cleanup_confirm = -1;
int g_reader_cleanup_result = -1;
bool g_reader_cleanup_result_ok = false;

bool g_daily_stats_enabled = true;
bool g_hide_short_records = true;
bool g_sync_enabled = false;
char g_account_id[20] = {};
char g_account_time[24] = {};
char g_account_wifi[96] = {};
char g_account_status[128] = "未登录（扫码绑定）";
char g_cloud_status[160] = {};
char g_binding_qr[384] = {};
uint32_t g_cloud_seen = 0;
bool g_sync_loading = false;
const char* g_sync_result = nullptr;

constexpr size_t MAX_DAILY_RECORDS = 128;
ReaderDailyRecord* g_daily_records = nullptr;
size_t g_daily_record_count = 0;
size_t g_daily_detail_index = 0;

void release_daily_records() {
    free(g_daily_records);
    g_daily_records = nullptr;
    g_daily_record_count = 0;
    g_daily_detail_index = 0;
}

void load_daily_records() {
    release_daily_records();
    g_daily_records = static_cast<ReaderDailyRecord*>(
        ps_malloc(MAX_DAILY_RECORDS * sizeof(ReaderDailyRecord)));
    if (!g_daily_records) return;
    g_daily_record_count = reader_storage_daily_load(
        g_daily_records, MAX_DAILY_RECORDS, g_hide_short_records ? 300 : 0);
}

void format_duration(uint64_t seconds, char* out, size_t out_size) {
    const uint64_t hours = seconds / 3600ULL;
    const unsigned minutes = static_cast<unsigned>((seconds % 3600ULL) / 60ULL);
    if (hours)
        snprintf(out, out_size, "%llu小时%u分",
                 static_cast<unsigned long long>(hours), minutes);
    else if (minutes)
        snprintf(out, out_size, "%u分钟", minutes);
    else
        snprintf(out, out_size, "%llu秒",
                 static_cast<unsigned long long>(seconds));
}

void format_reading_day(uint32_t day_number, char* out, size_t out_size) {
    // Howard Hinnant's inverse civil-date conversion. This stays correct past
    // 2038 even on toolchains where time_t may be only 32 bits.
    const int64_t z = static_cast<int64_t>(day_number) + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe =
        (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int year = static_cast<int>(yoe) + static_cast<int>(era) * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned day = doy - (153 * mp + 2) / 5 + 1;
    const unsigned month = mp + (mp < 10 ? 3 : -9);
    year += month <= 2;
    snprintf(out, out_size, "%04d-%02u-%02u", year, month, day);
}

ReaderFooterRightMode g_footer_right = READER_FOOTER_RIGHT_ALTERNATE;
ReaderFooterCenterMode g_footer_center = READER_FOOTER_CENTER_TOTAL_PAGES;
uint8_t g_font_pair = 0;
uint8_t g_gallery_type = 0;
bool g_gallery_show_filename = false;
// The calibrated OC1 LUT no longer needs the old shadow-lifting workaround.
// Keep nonlinear mapping selectable for compatibility, but default images to
// their original continuous 8-bit gray curve.
bool g_gallery_linear_gray = true;
bool g_gallery_fullscreen = true;
bool g_gallery_fs_dither = true;
bool g_gallery_update_thumbnail_on_edit = false;
bool g_wifi_debug_pending = false;
uint32_t g_wifi_debug_started = 0;

enum UploadKind : uint8_t { UPLOAD_IMAGE, UPLOAD_BOOK };
FILE* g_upload_file = nullptr;
// WebServer delivers upload data in ~1436-byte pieces. Let stdio combine those
// pieces into SD-friendly writes instead of touching the card for every TCP
// packet. Only one upload is accepted at a time, so one shared buffer is enough.
alignas(4) char g_upload_io_buffer[32 * 1024] = {};
bool g_upload_active = false;
bool g_upload_ok = false;
char g_upload_temp[640] = {};
char g_upload_final[640] = {};
char g_upload_message[192] = {};
size_t g_upload_bytes = 0;
size_t g_upload_next_progress = 1024 * 1024;
uint32_t g_upload_started_ms = 0;
bool g_upload_request_active = false;
bool g_upload_failure_counted = false;
bool g_upload_loading_active = false;
unsigned g_upload_success_count = 0;
unsigned g_upload_failure_count = 0;
String g_upload_report;
String g_upload_report_text;
String g_chunk_upload_id;
uint64_t g_chunk_expected_total = 0;
UploadKind g_chunk_kind = UPLOAD_IMAGE;
bool g_chunk_request_ok = false;
bool g_chunk_completed = false;
String g_chunk_name, g_chunk_folder;
size_t g_chunk_committed = 0;
uint32_t g_chunk_last_activity = 0;
constexpr uint32_t kUploadIdleMs = 120000;
constexpr size_t kUploadMaxChunk = 1024 * 1024;
bool g_chunk_writing = false;
size_t g_chunk_request_end = 0;
int g_chunk_http_status = 400;
const char* g_chunk_error = "invalid";
bool g_multipart_busy = false;
// Completed IDs remain replayable until the browser acknowledges success or
// their lease expires. Reserve a slot before accepting a new file, so another
// client's completion cannot evict a still-unconfirmed receipt.
struct UploadReceipt {
    String id, name, folder;
    UploadKind kind = UPLOAD_IMAGE;
    uint64_t total = 0;
    uint32_t at = 0;
    void clear() { id = name = folder = ""; }
};
UploadReceipt g_upload_receipts[8];
int g_chunk_receipt_slot = -1;
uint64_t g_chunk_reply_offset = 0;
bool g_chunk_reply_complete = false;

void upload_activity_begin() {
    if (g_upload_loading_active) return;
    g_upload_loading_active = true;
    loading_ui_begin();
}

void upload_activity_poll() {
    if (g_upload_loading_active) loading_ui_poll();
}

void upload_activity_end() {
    if (!g_upload_loading_active) return;
    g_upload_loading_active = false;
    loading_ui_end();
}

bool ensure_directory(const char* path) {
    struct stat st = {};
    if (stat(path, &st) == 0) return S_ISDIR(st.st_mode);
    return mkdir(path, 0755) == 0;
}

bool prepare_upload_folders() {
    return ensure_directory("/sdcard/img") &&
           ensure_directory("/sdcard/Books") &&
           ensure_directory("/sdcard/Books/Inbox");
}

bool prepare_image_upload_folder(const String& supplied,
                                 char* out, size_t out_size) {
    if (!out || out_size < 16 || !ensure_directory("/sdcard/img"))
        return false;
    String relative = supplied;
    relative.trim();
    relative.replace('\\', '/');
    while (relative.startsWith("/")) relative.remove(0, 1);
    if (relative.startsWith("sdcard/img/")) relative.remove(0, 11);
    else if (relative == "sdcard/img") relative = "";
    else if (relative.startsWith("img/")) relative.remove(0, 4);
    else if (relative == "img") relative = "";
    if (!relative.length()) relative = "局域网上传";
    if (relative.length() > 300) return false;

    String current = "/sdcard/img";
    int begin = 0;
    while (begin < (int)relative.length()) {
        int end = relative.indexOf('/', begin);
        if (end < 0) end = relative.length();
        const String part = relative.substring(begin, end);
        if (!part.length() || part == "." || part == ".." ||
            part[0] == '.' || part.length() > 220) return false;
        for (size_t i = 0; i < part.length(); ++i) {
            const uint8_t c = (uint8_t)part[i];
            if (c < 0x20 || c == 0x7f || c == ':' || c == '*' || c == '?' ||
                c == '"' || c == '\'' || c == '&' || c == '<' || c == '>' ||
                c == '|') return false;
        }
        current += '/';
        current += part;
        if (current.length() >= out_size || !ensure_directory(current.c_str()))
            return false;
        begin = end + 1;
    }
    memcpy(out, current.c_str(), current.length() + 1);
    return true;
}

bool upload_extension_allowed(const char* name, UploadKind kind) {
    const char* ext = name ? strrchr(name, '.') : nullptr;
    if (!ext) return false;
    if (kind == UPLOAD_IMAGE)
        return strcasecmp(ext, ".jpg") == 0 ||
               strcasecmp(ext, ".jpeg") == 0 ||
               strcasecmp(ext, ".png") == 0;
    return strcasecmp(ext, ".txt") == 0 ||
           strcasecmp(ext, ".epub") == 0;
}

bool safe_upload_name(const String& supplied, char* out, size_t out_size) {
    const char* raw = supplied.c_str();
    const char* slash = strrchr(raw, '/');
    const char* backslash = strrchr(raw, '\\');
    const char* base = slash && backslash ? (slash > backslash ? slash : backslash)
                                           : (slash ? slash : backslash);
    base = base ? base + 1 : raw;
    const size_t length = strlen(base);
    if (!length || length >= out_size || length > 220 || base[0] == '.' ||
        strstr(base, "..")) return false;
    for (size_t i = 0; i < length; ++i) {
        const uint8_t c = (uint8_t)base[i];
        if (c < 0x20 || c == 0x7f || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '\'' || c == '&' || c == '<' || c == '>' ||
            c == '|') return false;
    }
    memcpy(out, base, length + 1);
    return true;
}

bool choose_upload_path(const char* folder, const char* filename,
                        char* out, size_t out_size) {
    int n = snprintf(out, out_size, "%s/%s", folder, filename);
    if (n <= 0 || (size_t)n >= out_size) return false;
    struct stat st = {};
    if (stat(out, &st) != 0) return true;
    const char* ext = strrchr(filename, '.');
    if (!ext) return false;
    const size_t stem_len = (size_t)(ext - filename);
    for (int suffix = 1; suffix <= 999; ++suffix) {
        n = snprintf(out, out_size, "%s/%.*s-%d%s", folder,
                     (int)stem_len, filename, suffix, ext);
        if (n > 0 && (size_t)n < out_size && stat(out, &st) != 0)
            return true;
    }
    return false;
}

void cleanup_current_upload() {
    upload_activity_end();
    if (g_upload_file) fclose(g_upload_file);
    g_upload_file = nullptr;
    if (g_upload_temp[0]) remove(g_upload_temp);
    g_upload_active = false;
    g_upload_ok = false;
    g_upload_temp[0] = g_upload_final[0] = 0;
    g_upload_message[0] = 0;
    g_upload_bytes = 0;
    g_upload_failure_counted = false;
    g_chunk_upload_id = "";
    g_chunk_expected_total = 0;
    g_chunk_request_ok = false;
    g_chunk_completed = false;
    g_chunk_name = g_chunk_folder = "";
    g_chunk_committed = 0;
    g_chunk_writing = false;
    g_chunk_receipt_slot = -1;
}

void reset_upload_state() {
    cleanup_current_upload();
    g_upload_request_active = false;
    g_upload_success_count = g_upload_failure_count = 0;
    g_upload_report = "";
    g_upload_report_text = "";
}

void append_upload_report(bool ok, const char* filename,
                          const char* message) {
    if (g_upload_report.length() > 1800) return;
    g_upload_report += ok ? "<li>✓ " : "<li>✗ ";
    if (filename && filename[0]) {
        g_upload_report += filename;
        g_upload_report += "：";
    }
    g_upload_report += message;
    g_upload_report += "</li>";
    if (g_upload_report_text.length() <= 1800) {
        g_upload_report_text += ok ? "✓ " : "✗ ";
        if (filename && filename[0]) {
            g_upload_report_text += filename;
            g_upload_report_text += "：";
        }
        g_upload_report_text += message;
        g_upload_report_text += "\n";
    }
}

void upload_fail(const char* message, const char* filename = nullptr) {
    upload_activity_end();
    if (g_upload_file) fclose(g_upload_file);
    g_upload_file = nullptr;
    if (g_upload_temp[0]) remove(g_upload_temp);
    g_upload_temp[0] = 0;
    g_upload_active = false;
    g_upload_ok = false;
    snprintf(g_upload_message, sizeof(g_upload_message), "%s", message);
    if (!g_upload_failure_counted) {
        ++g_upload_failure_count;
        append_upload_report(false, filename, message);
        g_upload_failure_counted = true;
    }
}

void handle_upload_stream(UploadKind kind) {
    HTTPUpload& upload = g_server.upload();
    if (upload.status == UPLOAD_FILE_START)
        g_multipart_busy = g_upload_active && g_chunk_upload_id.length();
    if (g_multipart_busy) return;
    if (upload.status == UPLOAD_FILE_START) {
        if (!g_upload_request_active) {
            reset_upload_state();
            g_upload_request_active = true;
        } else {
            cleanup_current_upload();
        }
        char filename[256] = {};
        if (g_view != VIEW_NETWORK_TRANSFER) {
            upload_fail("网络传输页面未开启");
            return;
        }
        if (!safe_upload_name(upload.filename, filename, sizeof(filename))) {
            upload_fail("文件名不合法");
            return;
        }
        if (!upload_extension_allowed(filename, kind)) {
            upload_fail(kind == UPLOAD_IMAGE
                ? "图片仅支持 JPG、JPEG、PNG"
                : "书籍仅支持 TXT、EPUB", filename);
            return;
        }
        if (!prepare_upload_folders()) {
            upload_fail("无法创建目标文件夹", filename);
            return;
        }
        char image_folder[544] = {};
        const char* folder = "/sdcard/Books/Inbox";
        if (kind == UPLOAD_IMAGE) {
            const String requested = g_server.hasArg("folder")
                ? g_server.arg("folder") : String("局域网上传");
            if (!prepare_image_upload_folder(requested, image_folder,
                                             sizeof(image_folder))) {
                upload_fail("图片目标文件夹不合法或无法创建", filename);
                return;
            }
            folder = image_folder;
        }
        if (!choose_upload_path(folder, filename, g_upload_final,
                                sizeof(g_upload_final))) {
            upload_fail("无法生成保存文件名", filename);
            return;
        }
        const int n = snprintf(g_upload_temp, sizeof(g_upload_temp),
                               "%s.uploading", g_upload_final);
        if (n <= 0 || (size_t)n >= sizeof(g_upload_temp)) {
            upload_fail("保存路径过长", filename);
            return;
        }
        g_upload_file = fopen(g_upload_temp, "wb");
        if (!g_upload_file) {
            upload_fail("无法写入存储卡", filename);
            return;
        }
        const bool buffered = setvbuf(g_upload_file, g_upload_io_buffer,
                                      _IOFBF,
                                      sizeof(g_upload_io_buffer)) == 0;
        g_upload_active = true;
        upload_activity_begin();
        g_upload_bytes = 0;
        g_upload_next_progress = 1024 * 1024;
        g_upload_started_ms = millis();
        power_note_activity();
        Serial.printf("upload: start kind=%s buffered=%d chunk=%uKB target=%s\n",
                      kind == UPLOAD_IMAGE ? "image" : "book",
                      buffered ? 1 : 0,
                      (unsigned)(sizeof(g_upload_io_buffer) / 1024),
                      g_upload_final);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (!g_upload_active || !g_upload_file) return;
        upload_activity_poll();
        if (fwrite(upload.buf, 1, upload.currentSize, g_upload_file) !=
            upload.currentSize) {
            const char* base = strrchr(g_upload_final, '/');
            upload_fail("写入存储卡失败",
                        base ? base + 1 : g_upload_final);
            return;
        }
        g_upload_bytes += upload.currentSize;
        if (g_upload_bytes == upload.currentSize)
            Serial.printf("upload: first chunk bytes=%u\n",
                          (unsigned)upload.currentSize);
        if (g_upload_bytes >= g_upload_next_progress) {
            const uint32_t elapsed = millis() - g_upload_started_ms;
            const uint32_t speed_kib = elapsed
                ? (uint32_t)((g_upload_bytes / 1024ULL) * 1000ULL / elapsed)
                : 0;
            Serial.printf("upload: progress bytes=%u elapsed=%lums speed=%luKiB/s\n",
                          (unsigned)g_upload_bytes, (unsigned long)elapsed,
                          (unsigned long)speed_kib);
            do g_upload_next_progress += 1024 * 1024;
            while (g_upload_bytes >= g_upload_next_progress);
        }
        power_note_activity();
    } else if (upload.status == UPLOAD_FILE_END) {
        if (!g_upload_active || !g_upload_file) return;
        const uint32_t flush_started = millis();
        const bool closed = fflush(g_upload_file) == 0;
        fclose(g_upload_file);
        g_upload_file = nullptr;
        const uint32_t flush_ms = millis() - flush_started;
        if (!closed || g_upload_bytes == 0 ||
            rename(g_upload_temp, g_upload_final) != 0) {
            const char* base = strrchr(g_upload_final, '/');
            upload_fail(g_upload_bytes == 0 ? "不能上传空文件"
                                            : "完成文件保存失败",
                        base ? base + 1 : g_upload_final);
            return;
        }
        g_upload_temp[0] = 0;
        g_upload_active = false;
        upload_activity_end();
        // Rename preserves the temporary file timestamp. Stamp the final path
        // from the RTC explicitly so all gallery modes see uploads as newest.
        const uint64_t uploaded_at = sysmode_rtc_timestamp();
        if (uploaded_at) {
            utimbuf times = {};
            times.actime = (time_t)(uploaded_at - 8 * 3600ULL);
            times.modtime = (time_t)(uploaded_at - 8 * 3600ULL);
            if (utime(g_upload_final, &times) != 0)
                Serial.printf("upload: timestamp failed errno=%d target=%s\n",
                              errno, g_upload_final);
        }
        g_upload_ok = true;
        const char* base = strrchr(g_upload_final, '/');
        ++g_upload_success_count;
        append_upload_report(true, base ? base + 1 : g_upload_final,
                             kind == UPLOAD_IMAGE ? "已加入图库"
                                                  : "已加入普通书架待看");
        snprintf(g_upload_message, sizeof(g_upload_message),
                 "%s已上传：%s（%u 字节）",
                 kind == UPLOAD_IMAGE ? "图片" : "书籍",
                 base ? base + 1 : g_upload_final,
                 (unsigned)g_upload_bytes);
        Serial.printf("upload: complete bytes=%u total=%lums flush=%lums target=%s\n",
                      (unsigned)g_upload_bytes,
                      (unsigned long)(millis() - g_upload_started_ms),
                      (unsigned long)flush_ms, g_upload_final);
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        const char* base = strrchr(g_upload_final, '/');
        upload_fail("上传已中断", base ? base + 1 : nullptr);
    }
}

bool parse_u64_text(const String& text, uint64_t* value) {
    if (!value || !text.length()) return false;
    uint64_t parsed = 0;
    for (size_t i = 0; i < text.length(); ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        const unsigned digit = text[i] - '0';
        if (parsed > (UINT64_MAX - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    *value = parsed;
    return true;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool decode_upload_header(const String& encoded, String* decoded) {
    if (!decoded) return false;
    *decoded = "";
    decoded->reserve(encoded.length());
    for (size_t i = 0; i < encoded.length(); ++i) {
        if (encoded[i] != '%') {
            *decoded += encoded[i];
            continue;
        }
        if (i + 2 >= encoded.length()) return false;
        const int high = hex_digit(encoded[i + 1]);
        const int low = hex_digit(encoded[i + 2]);
        if (high < 0 || low < 0) return false;
        *decoded += (char)((high << 4) | low);
        i += 2;
    }
    return true;
}

void chunk_upload_error(int status, const char* code, const char* message) {
    g_chunk_request_ok = false;
    g_chunk_http_status = status;
    g_chunk_error = code;
    snprintf(g_upload_message, sizeof(g_upload_message), "%s", message);
}

void chunk_upload_fail(const char* message) {
    cleanup_current_upload();
    chunk_upload_error(500, "io", message);
    Serial.printf("upload-chunk: fail reason=%s\n", message);
}

UploadReceipt* find_upload_receipt(const String& id) {
    if (!id.length()) return nullptr;
    for (auto& receipt : g_upload_receipts)
        if (receipt.id == id) return &receipt;
    return nullptr;
}

void expire_chunk_upload() {
    const uint32_t now = millis();
    if (g_chunk_upload_id.length() &&
        uint32_t(now - g_chunk_last_activity) >= kUploadIdleMs) {
        Serial.printf("upload-chunk: idle cleanup committed=%u\n",
                      (unsigned)g_chunk_committed);
        cleanup_current_upload();
    }
    for (auto& receipt : g_upload_receipts)
        if (receipt.id.length() && uint32_t(now - receipt.at) >= kUploadIdleMs)
            receipt.clear();
}

void send_chunk_json(int status, uint64_t offset, bool complete,
                     const char* code = "") {
    // Messages are fixed firmware strings; file names never enter this JSON.
    char response[384];
    snprintf(response, sizeof(response),
             "{\"offset\":%llu,\"complete\":%s,\"code\":\"%s\",\"message\":\"%s\"}",
             (unsigned long long)offset, complete ? "true" : "false", code,
             g_upload_message);
    g_server.sendHeader("Cache-Control", "no-store");
    g_server.send(status, "application/json; charset=utf-8", response);
}

void send_chunk_upload_status() {
    expire_chunk_upload();
    g_upload_message[0] = 0;
    if (g_view != VIEW_NETWORK_TRANSFER) {
        send_chunk_json(403, 0, false, "closed");
        return;
    }
    const String id = g_server.arg("id");
    const UploadReceipt* receipt = find_upload_receipt(id);
    if (receipt) {
        send_chunk_json(200, receipt->total, true);
    } else if (id.length() && id == g_chunk_upload_id) {
        send_chunk_json(200, g_chunk_committed, g_chunk_completed);
    } else {
        send_chunk_json(404, 0, false, "missing");
    }
}

void acknowledge_chunk_upload() {
    if (g_view != VIEW_NETWORK_TRANSFER) {
        g_server.send(403, "application/json", "{}");
        return;
    }
    const String id = g_server.arg("id");
    UploadReceipt* receipt = find_upload_receipt(id);
    if (receipt) receipt->clear();
    if (id.length() && id == g_chunk_upload_id && g_chunk_completed)
        cleanup_current_upload();
    g_server.send(200, "application/json", "{}");
}

void handle_raw_upload_chunk() {
    HTTPRaw& raw = g_server.raw();
    if (raw.status == RAW_START) {
        expire_chunk_upload();
        g_chunk_writing = false;
        g_chunk_reply_offset = 0;
        g_chunk_reply_complete = false;
        chunk_upload_error(400, "invalid", "分块上传参数不合法");
        uint64_t offset = 0, total = 0;
        String filename_header, folder_header;
        const String id = g_server.header("X-Upload-Id");
        const String kind_header = g_server.header("X-Upload-Kind");
        const int length = g_server.clientContentLength();
        if (g_view != VIEW_NETWORK_TRANSFER) {
            chunk_upload_error(403, "closed", "网络传输页面未开启");
            return;
        }
        if (!id.length() || id.length() > 80 ||
            (kind_header != "book" && kind_header != "image") ||
            !decode_upload_header(g_server.header("X-Upload-Name"), &filename_header) ||
            !decode_upload_header(g_server.header("X-Upload-Folder"), &folder_header) ||
            !parse_u64_text(g_server.header("X-Upload-Offset"), &offset) ||
            !parse_u64_text(g_server.header("X-Upload-Total"), &total) ||
            !total || total > INT32_MAX || offset >= total || length <= 0 ||
            size_t(length) > kUploadMaxChunk || uint64_t(length) > total - offset)
            return;
        const UploadKind kind = kind_header == "book" ? UPLOAD_BOOK : UPLOAD_IMAGE;
        char filename[256] = {};
        if (!safe_upload_name(filename_header, filename, sizeof(filename)) ||
            !upload_extension_allowed(filename, kind) || folder_header.length() > 300)
            return;

        const UploadReceipt* receipt = find_upload_receipt(id);
        if (receipt) {
            if (total != receipt->total || kind != receipt->kind ||
                filename_header != receipt->name || folder_header != receipt->folder)
                return;
            // A replay of an already completed request only drains its body.
            g_chunk_reply_offset = total;
            g_chunk_reply_complete = true;
        } else {
            if (g_upload_active && id != g_chunk_upload_id) {
                chunk_upload_error(409, "busy", "另一项上传尚未结束，请稍后重试");
                return;
            }
            if (id != g_chunk_upload_id) {
                if (offset != 0) {
                    chunk_upload_error(410, "missing", "上传已过期，请重新选择文件");
                    return;
                }
                int slot = -1;
                for (int i = 0; i < 8; ++i)
                    if (!g_upload_receipts[i].id.length()) { slot = i; break; }
                if (slot < 0) {
                    chunk_upload_error(409, "busy", "等待前次上传确认后重试");
                    return;
                }
                reset_upload_state();
                g_chunk_receipt_slot = slot;
                if (!prepare_upload_folders()) {
                    chunk_upload_fail("无法创建目标目录");
                    return;
                }
                char image_folder[544] = {};
                const char* folder = "/sdcard/Books/Inbox";
                if (kind == UPLOAD_IMAGE) {
                    if (!prepare_image_upload_folder(folder_header, image_folder, sizeof(image_folder))) {
                        chunk_upload_error(400, "invalid", "图片目标文件夹不合法或无法创建");
                        return;
                    }
                    folder = image_folder;
                }
                if (!choose_upload_path(folder, filename, g_upload_final, sizeof(g_upload_final))) {
                    chunk_upload_fail("无法生成保存路径");
                    return;
                }
                const int n = snprintf(g_upload_temp, sizeof(g_upload_temp), "%s.uploading", g_upload_final);
                if (n <= 0 || size_t(n) >= sizeof(g_upload_temp)) {
                    g_upload_temp[0] = 0;
                    chunk_upload_fail("保存路径过长");
                    return;
                }
                g_upload_file = fopen(g_upload_temp, "wb");
                if (!g_upload_file) {
                    chunk_upload_fail("无法写入存储卡");
                    return;
                }
                const bool buffered = setvbuf(g_upload_file, g_upload_io_buffer, _IOFBF,
                                              sizeof(g_upload_io_buffer)) == 0;
                g_upload_active = true;
                upload_activity_begin();
                g_upload_started_ms = millis();
                g_upload_next_progress = 1024 * 1024;
                g_chunk_upload_id = id;
                g_chunk_expected_total = total;
                g_chunk_kind = kind;
                g_chunk_name = filename_header;
                g_chunk_folder = folder_header;
                Serial.printf("upload-chunk: start total=%llu buffered=%d target=%s\n",
                              (unsigned long long)total, buffered ? 1 : 0, g_upload_final);
            }
            if (total != g_chunk_expected_total || kind != g_chunk_kind ||
                filename_header != g_chunk_name || folder_header != g_chunk_folder) {
                chunk_upload_error(409, "identity", "上传标识对应的文件不匹配");
                return;
            }
            g_chunk_reply_offset = g_chunk_committed;
            g_chunk_reply_complete = g_chunk_completed;
            const size_t end = size_t(offset + length);
            if (offset < g_chunk_committed && end <= g_chunk_committed) {
                // Lost response: this complete range is already on disk.
            } else if (offset != g_chunk_committed || !g_upload_active || !g_upload_file) {
                chunk_upload_error(409, "offset", "请从设备确认的位置继续上传");
                return;
            } else {
                g_chunk_writing = true;
                g_chunk_request_end = end;
            }
            g_chunk_last_activity = millis();
        }
        g_chunk_request_ok = true;
        g_chunk_http_status = 200;
        g_chunk_error = "";
        g_upload_message[0] = 0;
        power_note_activity();
    } else if (raw.status == RAW_WRITE) {
        if (!g_chunk_request_ok || !g_chunk_writing || !g_upload_file) return;
        upload_activity_poll();
        if (raw.currentSize > g_chunk_request_end - g_upload_bytes ||
            fwrite(raw.buf, 1, raw.currentSize, g_upload_file) != raw.currentSize) {
            chunk_upload_fail("写入存储卡失败");
            return;
        }
        g_upload_bytes += raw.currentSize;
        g_chunk_last_activity = millis();
        if (g_upload_bytes >= g_upload_next_progress) {
            const uint32_t elapsed = millis() - g_upload_started_ms;
            const uint32_t speed = elapsed ? (g_upload_bytes / 1024ULL) * 1000ULL / elapsed : 0;
            Serial.printf("upload-chunk: progress bytes=%u speed=%luKiB/s\n",
                          (unsigned)g_upload_bytes, (unsigned long)speed);
            g_upload_next_progress = (g_upload_bytes / (1024 * 1024) + 1) * (1024 * 1024);
        }
        power_note_activity();
    } else if (raw.status == RAW_END) {
        if (!g_chunk_request_ok || !g_chunk_writing || !g_upload_file) return;
        if (g_upload_bytes != g_chunk_request_end || fflush(g_upload_file) != 0) {
            chunk_upload_fail("保存上传分块失败");
            return;
        }
        g_chunk_committed = g_upload_bytes;
        g_chunk_reply_offset = g_chunk_committed;
        g_chunk_writing = false;
        g_chunk_last_activity = millis();
        if (g_upload_bytes < g_chunk_expected_total) return;
        const bool closed = fclose(g_upload_file) == 0;
        g_upload_file = nullptr;
        if (!closed || rename(g_upload_temp, g_upload_final) != 0) {
            chunk_upload_fail("完成文件保存失败");
            return;
        }
        g_upload_temp[0] = 0;
        g_upload_active = false;
        upload_activity_end();
        const uint64_t uploaded_at = sysmode_rtc_timestamp();
        if (uploaded_at) {
            utimbuf times = {};
            times.actime = times.modtime = (time_t)(uploaded_at - 8 * 3600ULL);
            if (utime(g_upload_final, &times) != 0)
                Serial.printf("upload-chunk: timestamp failed errno=%d\n", errno);
        }
        g_chunk_completed = g_chunk_reply_complete = true;
        UploadReceipt& receipt = g_upload_receipts[g_chunk_receipt_slot];
        receipt.id = g_chunk_upload_id;
        receipt.name = g_chunk_name;
        receipt.folder = g_chunk_folder;
        receipt.kind = g_chunk_kind;
        receipt.total = g_chunk_expected_total;
        receipt.at = millis();
        snprintf(g_upload_message, sizeof(g_upload_message), "上传完成：%u 字节", (unsigned)g_upload_bytes);
        Serial.printf("upload-chunk: complete bytes=%u total=%lums target=%s\n",
                      (unsigned)g_upload_bytes, (unsigned long)(millis() - g_upload_started_ms), g_upload_final);
    } else if (raw.status == RAW_ABORTED) {
        if (!g_chunk_request_ok || !g_chunk_writing || !g_upload_file) return;
        // Ignore the unconfirmed suffix. A resumed request overwrites it from
        // the last committed position; no earlier confirmed data is discarded.
        if (fflush(g_upload_file) != 0 || fseek(g_upload_file, long(g_chunk_committed), SEEK_SET) != 0) {
            chunk_upload_fail("无法恢复上传位置");
            return;
        }
        g_upload_bytes = g_chunk_committed;
        g_chunk_last_activity = millis();
        g_chunk_writing = false;
        chunk_upload_error(408, "interrupted", "连接中断，可从已确认位置继续上传");
        Serial.printf("upload-chunk: paused committed=%u\n", (unsigned)g_chunk_committed);
    }
}

void send_chunk_upload_result() {
    send_chunk_json(g_chunk_http_status, g_chunk_reply_offset,
                    g_chunk_reply_complete, g_chunk_error);
    g_chunk_request_ok = false;
    g_chunk_writing = false;
}

void send_upload_result() {
    if (g_multipart_busy || (g_upload_active && g_chunk_upload_id.length())) {
        g_multipart_busy = false;
        g_server.send(409, "text/plain; charset=utf-8", "另一项上传尚未结束，请稍后重试");
        return;
    }
    if (g_upload_success_count == 0 && g_upload_failure_count == 0) {
        ++g_upload_failure_count;
        append_upload_report(false, nullptr, "没有收到文件");
    }
    const bool any_ok = g_upload_success_count > 0;
    const bool all_ok = any_ok && g_upload_failure_count == 0;
    String summary = "上传完成：成功 " + String(g_upload_success_count) +
                     " 个，失败 " + String(g_upload_failure_count) + " 个。\n" +
                     g_upload_report_text;
    if (g_server.hasArg("ajax")) {
        g_server.send(any_ok ? 200 : 400, "text/plain; charset=utf-8",
                      summary);
        cleanup_current_upload();
        g_upload_request_active = false;
        return;
    }
    String html = "<!doctype html><meta name=viewport content='width=device-width'>"
                  "<title>Terminator-V2</title><h2>";
    html += all_ok ? "上传成功" : (any_ok ? "部分上传成功" : "上传失败");
    html += "</h2><p>成功 ";
    html += String(g_upload_success_count);
    html += " 个，失败 ";
    html += String(g_upload_failure_count);
    html += " 个。</p><ul>" + g_upload_report +
            "</ul><p><a href='/'>继续上传</a></p><script>alert('上传完成：成功 ";
    html += String(g_upload_success_count);
    html += " 个，失败 ";
    html += String(g_upload_failure_count);
    html += " 个');</script>";
    g_server.send(any_ok ? 200 : 400, "text/html; charset=utf-8", html);
    cleanup_current_upload();
    g_upload_request_active = false;
}

bool screenshot_path_component_allowed(const String& name) {
    if (!name.length() || name.length() > 255 || name == "." || name == "..")
        return false;
    for (size_t i = 0; i < name.length(); ++i) {
        const uint8_t c = static_cast<uint8_t>(name[i]);
        if (c < 32 || c == '/' || c == '\\') return false;
    }
    return true;
}

bool screenshot_download_name_allowed(const String& name) {
    if (!screenshot_path_component_allowed(name)) return false;
    const int dot = name.lastIndexOf('.');
    return dot >= 0 && name.substring(dot).equalsIgnoreCase(".png");
}

String html_escape(const char* text) {
    String escaped;
    if (!text) return escaped;
    escaped.reserve(strlen(text) + 16);
    for (const char* p = text; *p; ++p) {
        switch (*p) {
            case '&': escaped += "&amp;"; break;
            case '<': escaped += "&lt;"; break;
            case '>': escaped += "&gt;"; break;
            case '"': escaped += "&quot;"; break;
            case '\'': escaped += "&#39;"; break;
            default: escaped += *p; break;
        }
    }
    return escaped;
}

String url_encode_component(const char* text) {
    static const char hex[] = "0123456789ABCDEF";
    String encoded;
    if (!text) return encoded;
    encoded.reserve(strlen(text) * 3 / 2 + 8);
    for (const uint8_t* p = reinterpret_cast<const uint8_t*>(text); *p; ++p) {
        const uint8_t c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 0x0f];
        }
    }
    return encoded;
}

struct ScreenshotListEntry {
    char book[241];
    char name[256];
    time_t modified;
    time_t group_modified;
};

bool append_screenshot_entry(ScreenshotListEntry** entries, size_t* count,
                             size_t* capacity, const char* book,
                             const char* name, time_t modified) {
    constexpr size_t kMaximumEntries = 512;
    if (!entries || !count || !capacity || *count >= kMaximumEntries)
        return false;
    if (*count == *capacity) {
        const size_t next = min(kMaximumEntries,
                                *capacity ? *capacity * 2 : (size_t)32);
        ScreenshotListEntry* grown = static_cast<ScreenshotListEntry*>(
            ps_malloc(next * sizeof(ScreenshotListEntry)));
        if (!grown) return false;
        if (*entries) {
            memcpy(grown, *entries, *count * sizeof(ScreenshotListEntry));
            free(*entries);
        }
        *entries = grown;
        *capacity = next;
    }
    ScreenshotListEntry& item = (*entries)[(*count)++];
    strncpy(item.book, book ? book : "", sizeof(item.book) - 1);
    item.book[sizeof(item.book) - 1] = 0;
    strncpy(item.name, name ? name : "", sizeof(item.name) - 1);
    item.name[sizeof(item.name) - 1] = 0;
    item.modified = modified;
    item.group_modified = modified;
    return true;
}

int compare_screenshot_entries(const void* lhs, const void* rhs) {
    const ScreenshotListEntry& a =
        *static_cast<const ScreenshotListEntry*>(lhs);
    const ScreenshotListEntry& b =
        *static_cast<const ScreenshotListEntry*>(rhs);
    if (a.group_modified != b.group_modified)
        return a.group_modified > b.group_modified ? -1 : 1;
    const int book = strcasecmp(a.book, b.book);
    if (book) return book;
    if (a.modified != b.modified) return a.modified > b.modified ? -1 : 1;
    return strcasecmp(b.name, a.name);
}

void send_screenshot_list() {
    if (g_view != VIEW_NETWORK_TRANSFER) {
        g_server.send(403, "text/plain; charset=utf-8", "网络传输页面未开启");
        return;
    }
    g_server.sendHeader("Cache-Control", "no-store");
    g_server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    g_server.send(200, "text/html; charset=utf-8", "");

    auto send_link = [](const char* book, const char* name) {
        String line = "<a class=shot href='/screenshot?name=";
        line += url_encode_component(name);
        if (book && book[0]) {
            line += "&amp;book=";
            line += url_encode_component(book);
        }
        line += "'>";
        line += html_escape(name);
        line += "</a>";
        g_server.sendContent(line);
    };

    ScreenshotListEntry* entries = nullptr;
    size_t entry_count = 0;
    size_t entry_capacity = 0;
    File dir = SD_MMC.open("/Screenshots");
    if (dir && dir.isDirectory()) {
        File entry = dir.openNextFile();
        while (entry) {
            const char* stored = entry.name();
            const char* root_name = strrchr(stored, '/');
            root_name = root_name ? root_name + 1 : stored;
            if (entry.isDirectory() &&
                screenshot_path_component_allowed(String(root_name))) {
                File shot = entry.openNextFile();
                while (shot) {
                    if (!shot.isDirectory()) {
                        const char* shot_stored = shot.name();
                        const char* shot_name = strrchr(shot_stored, '/');
                        shot_name = shot_name ? shot_name + 1 : shot_stored;
                        if (screenshot_download_name_allowed(String(shot_name))) {
                            append_screenshot_entry(
                                &entries, &entry_count, &entry_capacity,
                                root_name, shot_name, shot.getLastWrite());
                        }
                    }
                    shot.close();
                    shot = entry.openNextFile();
                    yield();
                }
            } else if (!entry.isDirectory() &&
                       screenshot_download_name_allowed(String(root_name))) {
                append_screenshot_entry(&entries, &entry_count,
                                        &entry_capacity, nullptr, root_name,
                                        entry.getLastWrite());
            }
            entry.close();
            entry = dir.openNextFile();
            yield();
        }
        dir.close();
    }

    // A book group follows the newest screenshot it contains. Within that
    // group, files are also newest-first.
    for (size_t i = 0; i < entry_count; ++i) {
        time_t newest = entries[i].modified;
        for (size_t j = 0; j < entry_count; ++j)
            if (strcmp(entries[i].book, entries[j].book) == 0 &&
                entries[j].modified > newest) newest = entries[j].modified;
        entries[i].group_modified = newest;
    }
    if (entry_count > 1)
        qsort(entries, entry_count, sizeof(ScreenshotListEntry),
              compare_screenshot_entries);

    char current_book[241] = {};
    bool group_open = false;
    for (size_t i = 0; i < entry_count; ++i) {
        const ScreenshotListEntry& item = entries[i];
        if (!group_open || strcmp(current_book, item.book) != 0) {
            if (group_open) g_server.sendContent("</div>");
            strncpy(current_book, item.book, sizeof(current_book) - 1);
            current_book[sizeof(current_book) - 1] = 0;
            String heading = "<div class=book><b>";
            heading += item.book[0] ? html_escape(item.book) : String("未分类");
            heading += "</b>";
            g_server.sendContent(heading);
            group_open = true;
        }
        send_link(item.book, item.name);
    }
    if (group_open) g_server.sendContent("</div>");
    if (!entry_count) g_server.sendContent("<span class=empty>暂无截图</span>");
    free(entries);
    g_server.sendContent("");
    power_note_activity();
}

void send_screenshot_download() {
    if (g_view != VIEW_NETWORK_TRANSFER || !g_server.hasArg("name") ||
        !screenshot_download_name_allowed(g_server.arg("name"))) {
        g_server.send(400, "text/plain; charset=utf-8", "截图文件名不合法");
        return;
    }
    const String name = g_server.arg("name");
    const String book = g_server.hasArg("book") ? g_server.arg("book") : String();
    if (book.length() && !screenshot_path_component_allowed(book)) {
        g_server.send(400, "text/plain; charset=utf-8", "截图目录名不合法");
        return;
    }
    const String sd_path = book.length()
        ? String("/Screenshots/") + book + "/" + name
        : String("/Screenshots/") + name;
    File file = SD_MMC.open(sd_path, FILE_READ);
    if (!file || file.isDirectory()) {
        if (file) file.close();
        g_server.send(404, "text/plain; charset=utf-8", "截图不存在");
        return;
    }

    // Keep a conservative ASCII fallback and add the UTF-8 filename using
    // RFC 5987 so Chinese book names download correctly on modern phones.
    String disposition = "attachment; filename=\"screenshot.png\"; filename*=UTF-8''";
    disposition += url_encode_component(name.c_str());
    g_server.sendHeader("Content-Disposition", disposition);
    g_server.sendHeader("Cache-Control", "no-store");
    power_note_activity();
    const size_t sent = g_server.streamFile(file, "image/png");
    Serial.printf("download: screenshot name=%s bytes=%u/%u\n",
                  name.c_str(), (unsigned)sent, (unsigned)file.size());
    file.close();
    power_note_activity();
}

void send_transfer_page() {
    g_server.send(200, "text/html; charset=utf-8",
        "<!doctype html><html><head><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>Terminator-V2 网络传输</title><style>"
        ":root{color-scheme:light}*{box-sizing:border-box}body{font-family:system-ui,sans-serif;max-width:860px;"
        "margin:0 auto;padding:24px 16px;background:#eef1f4;color:#17202a}h1{margin:0 0 8px}.sub{color:#5d6873}"
        ".grid{display:grid;grid-template-columns:1fr 1fr;gap:16px;margin-top:20px}.card,.status{background:#fff;"
        "padding:20px;border:1px solid #d9e0e6;border-radius:14px;box-shadow:0 3px 14px #0001}h2{margin-top:0}"
        "input{display:block;width:100%;padding:12px;border:1px solid #aeb8c2;border-radius:9px;background:#fff}"
        "button{width:100%;margin-top:14px;padding:12px;border:0;border-radius:9px;background:#17202a;color:#fff;"
        "font-size:16px;font-weight:700}button:disabled{opacity:.5}small{display:block;margin-top:12px;color:#66717c}"
        ".dest{display:block;margin-bottom:12px;font-size:14px;color:#56616c}.dest input{margin-top:6px;color:#17202a}"
        ".status{margin-top:16px}.segments{display:flex;width:100%;height:24px;overflow:hidden;border-radius:8px;"
        "background:#dfe5ea;margin-top:12px}.seg{position:relative;min-width:4px;background:#e7ebef;border-right:2px solid #fff}"
        ".seg:last-child{border-right:0}.fill{height:100%;width:0;transition:width .12s linear}.fileline{margin-top:10px;"
        "font-weight:600;overflow-wrap:anywhere}.legend{display:flex;flex-wrap:wrap;gap:7px;margin-top:10px}.tag{max-width:100%;"
        "font-size:12px;padding:4px 7px;border-radius:6px;background:#f2f4f6;overflow-wrap:anywhere}.result{white-space:pre-wrap;margin-top:10px}"
        ".downloads{display:flex;flex-direction:column;align-items:stretch;gap:12px;margin-top:12px}.book{display:flex;"
        "flex-direction:column;align-items:flex-start;gap:7px;padding:12px;border:1px solid #e2e8ee;border-radius:9px}.shot{color:#155eef;"
        "text-decoration:none;overflow-wrap:anywhere}.shot:active,.shot:hover{text-decoration:underline}.empty{color:#66717c}"
        "@media(max-width:640px){.grid{grid-template-columns:1fr}body{padding-top:16px}}</style></head><body>"
        "<h1>Terminator-V2</h1><div class=sub>本地网络传输 · 数据不会上传到云端</div><div class=grid>"
        "<section class=card><h2>图片 → 图库</h2><form method=post action='/upload/image' enctype='multipart/form-data'>"
        "<label class=dest>目标文件夹（/img/ 下）<input type=text name=folder value='局域网上传' maxlength=300 "
        "placeholder='局域网上传'></label>"
        "<input type=file name=file accept='.jpg,.jpeg,.png,image/jpeg,image/png' multiple required>"
        "<button type=submit>上传所选图片</button></form><small>支持中文和多级目录；不存在时自动创建。仅 JPG、JPEG、PNG</small></section>"
        "<section class=card><h2>书籍 → 待看</h2><form method=post action='/upload/book' enctype='multipart/form-data'>"
        "<input type=file name=file accept='.txt,.epub,text/plain,application/epub+zip' multiple required>"
        "<button type=submit>上传所选书籍</button></form><small>可多选；仅 TXT、EPUB</small></section></div>"
        "<section class=status><b id=state>等待选择文件</b><div id=segments class=segments></div>"
        "<div id=current class=fileline></div><div id=legend class=legend></div><div id=result class=result></div></section>"
        "<section class=status><h2>截图下载</h2><div id=shots class=downloads>正在读取……</div></section>"
        "<p class=sub>可连接 Terminator-V2 热点访问 192.168.4.1，"
        "或在同一 Wi-Fi 下使用阅读器屏幕显示的网址。</p><p id=t class=sub>正在同步手机时间……</p>"
        "<script>const state=document.getElementById('state'),segments=document.getElementById('segments'),"
        "current=document.getElementById('current'),legend=document.getElementById('legend'),result=document.getElementById('result'),"
        "colors=['#2563eb','#16a34a','#ea580c','#9333ea','#0891b2','#dc2626','#65a30d','#4f46e5'];"
#include "upload_client_script.h"
        "document.querySelectorAll('form').forEach(f=>f.addEventListener('submit',async e=>{e.preventDefault();"
        "const input=f.querySelector('input[type=file]'),files=Array.from(input.files);if(!files.length)return;"
        "document.querySelectorAll('button').forEach(b=>b.disabled=true);segments.textContent='';legend.textContent='';"
        "result.textContent='';current.textContent='';state.textContent='准备上传 '+files.length+' 个文件';const fills=[],segs=[];"
        "files.forEach((file,i)=>{const seg=document.createElement('div'),fill=document.createElement('div'),tag=document.createElement('span');"
        "seg.className='seg';fill.className='fill';seg.style.flexGrow=String(Math.max(1,file.size));seg.style.flexBasis='0';"
        "fill.style.background=colors[i%colors.length];seg.appendChild(fill);segments.appendChild(seg);tag.className='tag';"
        "tag.style.borderLeft='6px solid '+colors[i%colors.length];tag.textContent=(i+1)+'. '+file.name;legend.appendChild(tag);"
        "fills.push(fill);segs.push(seg);});const folderInput=f.querySelector('input[name=folder]'),folder=folderInput?folderInput.value.trim():'';"
        "let okCount=0,reports=[];for(let i=0;i<files.length;i++){"
        "const r=await sendOne(f.action,files[i],i,files.length,fills[i],segs[i],folder);if(r.ok)okCount++;reports.push(r.msg.trim());"
        "result.textContent=reports.join('\\n');}const failed=files.length-okCount;state.textContent='全部处理完成：成功 '+okCount+'，失败 '+failed;"
        "current.textContent=failed?'红框文件上传失败，可重新选择后重试':'所有文件均已由设备确认并写入';"
        "document.querySelectorAll('button').forEach(b=>b.disabled=false);if(!failed)f.reset();alert(state.textContent);}" 
        "));let d=new Date();fetch('/time?y='+d.getFullYear()+'&mo='+(d.getMonth()+1)"
        "+'&d='+d.getDate()+'&h='+d.getHours()+'&mi='+d.getMinutes()+'&s='+d.getSeconds()).then(r=>r.text())"
        ".then(x=>document.getElementById('t').textContent=x).catch(()=>document.getElementById('t').textContent='时间同步失败');"
        "fetch('/screenshots',{cache:'no-store'}).then(r=>{if(!r.ok)throw Error();return r.text();})"
        ".then(x=>document.getElementById('shots').innerHTML=x).catch(()=>document.getElementById('shots').textContent='截图列表读取失败');"
        "</script></body></html>");
}

bool station_connected() {
    if (WiFi.status() != WL_CONNECTED) return false;
    const IPAddress ip = WiFi.localIP();
    return ip != IPAddress(0, 0, 0, 0);
}

const char* title() {
    switch (g_view) {
        case VIEW_ACCOUNT: return "账号";
        case VIEW_UNBIND: return "取消绑定？";
        case VIEW_PRIVACY: return "隐私";
        case VIEW_SYNC: return "同步阅读记录";
        case VIEW_ROOT: return "设置";
        case VIEW_NETWORK_TRANSFER: return "网络传输";
        case VIEW_SYSTEM: return "系统设置";
        case VIEW_WIFI: return "联网";
        case VIEW_READER: return "阅读器设置";
        case VIEW_READING_STATS: return "阅读统计";
        case VIEW_READING_DETAIL: return "阅读详情";
        case VIEW_FOOTER_RIGHT: return "下方显示 / 右下角";
        case VIEW_FOOTER_CENTER: return "下方显示 / 中间";
        case VIEW_FONT: return "阅读器字体";
        case VIEW_GALLERY: return "图库设置";
        case VIEW_GALLERY_TYPE: return "图库显示类型";
        case VIEW_GALLERY_GRAY: return "图库默认类型";
        case VIEW_GALLERY_SIZE: return "图库默认大小";
        case VIEW_FOLDER: return "文件夹设置";
        case VIEW_MISC: return "其他设置";
        case VIEW_DEBUG: return "调试";
        case VIEW_DEBUG_GRAYSCALE: return "灰阶测试";
    }
    return "设置";
}

int item_count() {
    switch (g_view) {
        case VIEW_ACCOUNT: return 5;
        case VIEW_UNBIND: return 2;
        case VIEW_PRIVACY: return 4;
        case VIEW_SYNC: return 4;
        case VIEW_ROOT: return 9;
        case VIEW_NETWORK_TRANSFER: return 1;
        case VIEW_SYSTEM: return 3;
        case VIEW_WIFI: return 1;
        case VIEW_READER: return 7;
        case VIEW_READING_STATS: return 2 + (int)g_daily_record_count;
        case VIEW_READING_DETAIL: return 1;
        case VIEW_FOOTER_RIGHT: return 3;
        case VIEW_FOOTER_CENTER: return 4;
        case VIEW_FONT: return 3;
        case VIEW_GALLERY: return 8;
        case VIEW_GALLERY_TYPE: return 3;
        case VIEW_GALLERY_GRAY: return 2;
        case VIEW_GALLERY_SIZE: return 2;
        case VIEW_FOLDER:
        case VIEW_MISC: return 1;
        case VIEW_DEBUG: return 2;
        case VIEW_DEBUG_GRAYSCALE: return 1;
    }
    return 1;
}

const char* item_text(int index, char* out, size_t out_size) {
    out[0] = 0;
    switch (g_view) {
        case VIEW_ROOT: {
            static const char* const v[] = {
                "返回", "账号", "系统设置", "阅读器", "图库", "文件夹", "隐私", "其他", "调试"
            };
            return v[index];
        }
        case VIEW_UNBIND: return index == 0 ? "是" : "否";
        case VIEW_ACCOUNT:
            if (index == 0) return "返回";
            if (index == 1) {
                ui_fit_text(g_account_status, out, out_size, g_right - g_x);
                return out;
            }
            if (index == 2) snprintf(out, out_size, "唯一ID：%s", g_account_id);
            else if (index == 3) snprintf(out, out_size, "时间：%s", g_account_time);
            else snprintf(out, out_size, "WIFI：%s", g_account_wifi);
            return out;
        case VIEW_PRIVACY:
            if (index == 0) return "返回";
            if (index == 3) return "同步阅读记录";
            snprintf(out, out_size, "%s  [%s]",
                     index == 1 ? "统计每日阅读" : "隐藏少于5分钟",
                     (index == 1 ? g_daily_stats_enabled : g_hide_short_records) ? "开" : "关");
            return out;
        case VIEW_SYNC:
            if (index == 0) return "返回";
            if (index == 2) return "立刻同步（全量）";
            if (index == 3) return "删除云端";
            snprintf(out, out_size, "同步阅读记录  [%s]", g_sync_enabled ? "开" : "关");
            return out;
        case VIEW_NETWORK_TRANSFER:
            return "返回";
        case VIEW_SYSTEM:
            if (index == 0) return "返回";
            if (index == 1) return "联网";
            if (index == 2) {
                snprintf(out, out_size, g_ui.compact() ? "自动省电  [%s]" : "自动省电（非调试建议开启）  [%s]",
                         power_auto_sleep_enabled() ? "开" : "关");
                return out;
            }
        case VIEW_WIFI:
            return "返回";
        case VIEW_READER: {
            static const char* const v[] = {
                "返回", "下方显示 / 右下角", "下方显示 / 中间",
                "字体", "统计", "清理缓存", "清理截图"
            };
            if (index >= 5 && index == g_reader_cleanup_confirm) {
                snprintf(out, out_size, "%s  [再按一次确认]", v[index]);
                return out;
            }
            if (index >= 5 && index == g_reader_cleanup_result) {
                snprintf(out, out_size, "%s  [%s]", v[index],
                         g_reader_cleanup_result_ok ? "已清理" : "失败");
                return out;
            }
            return v[index];
        }
        case VIEW_READING_STATS:
            if (index == 0) return "返回";
            if (index == 1) {
                char duration[48];
                format_duration(reader_storage_total_time_load(), duration,
                                sizeof(duration));
                snprintf(out, out_size, "总阅读时间  %s", duration);
                return out;
            } else if (g_daily_records &&
                       static_cast<size_t>(index - 2) < g_daily_record_count) {
                const ReaderDailyRecord& record = g_daily_records[index - 2];
                char date[16], duration[48];
                format_reading_day(record.day_number, date, sizeof(date));
                format_duration(record.reading_seconds, duration,
                                sizeof(duration));
                snprintf(out, out_size, "%s  %s  · %s", date,
                         record.title, duration);
                return out;
            }
            return "暂无记录";
        case VIEW_READING_DETAIL:
            return "返回";
        case VIEW_FOOTER_RIGHT: {
            static const char* const v[] = {"默认（时间/阅读时间轮换）", "时间", "阅读时间"};
            snprintf(out, out_size, "[%c] %s", index == (int)g_footer_right ? 'x' : ' ', v[index]);
            return out;
        }
        case VIEW_FOOTER_CENTER: {
            static const char* const v[] = {"总页码", "章节内页码", "总百分比", "章节百分比"};
            snprintf(out, out_size, "[%c] %s", index == (int)g_footer_center ? 'x' : ' ', v[index]);
            return out;
        }
        case VIEW_FONT: {
            static const char* const v[] = {"正文80 / 大字100", "正文60 / 大字80", "正文40 / 大字60"};
            snprintf(out, out_size, "[%c] %s", index == g_font_pair ? 'x' : ' ', v[index]);
            return out;
        }
        case VIEW_GALLERY:
            if (index == 0) return "返回";
            if (index == 1) return "显示类型";
            if (index == 2) return "默认类型";
            if (index == 3) return "默认大小";
            if (index == 4) {
                snprintf(out, out_size, "显示文件名  [%s]",
                         g_gallery_show_filename ? "开" : "关");
                return out;
            }
            if (index == 5) {
                snprintf(out, out_size, "Floyd-Steinberg抖动  [%s]",
                         g_gallery_fs_dither ? "开" : "关");
                return out;
            }
            if (index == 6) {
                snprintf(out, out_size, g_ui.compact() ? "修改图片时更新缩略图  [%s]" : "图片设置修改缩略图缓存  [%s]",
                         g_gallery_update_thumbnail_on_edit ? "开" : "关");
                return out;
            }
            return "清除图库缓存";
        case VIEW_GALLERY_TYPE: {
            static const char* const v[] = {"文字", "小图", "大图"};
            snprintf(out, out_size, "[%c] %s", index == g_gallery_type ? 'x' : ' ', v[index]);
            return out;
        }
        case VIEW_GALLERY_GRAY: {
            static const char* const v[] = {"线性（推荐）", "非线性色阶1（兼容）"};
            const int selected = g_gallery_linear_gray ? 0 : 1;
            snprintf(out, out_size, "[%c] %s", index == selected ? 'x' : ' ', v[index]);
            return out;
        }
        case VIEW_GALLERY_SIZE: {
            static const char* const v[] = {"原大小", "全屏"};
            const int selected = g_gallery_fullscreen ? 1 : 0;
            snprintf(out, out_size, "[%c] %s", index == selected ? 'x' : ' ', v[index]);
            return out;
        }
        case VIEW_FOLDER:
        case VIEW_MISC: return "返回";
        case VIEW_DEBUG:
            return index == 0 ? "返回" : "灰阶测试";
        case VIEW_DEBUG_GRAYSCALE:
            return "返回";
    }
    return "";
}

int row_stride() { return g_line_h * 14 / 10; }

int rows_per_page() {
    int rows = (g_disp->height() - g_y - 4 * g_line_h) / row_stride();
    return max(1, rows);
}

int row_y(int item) {
    return g_y + g_line_h + g_line_h / 2 +
           (item - g_page * rows_per_page()) * row_stride();
}

int network_content_left() { return g_ui.px(120); }
int network_content_right() {
    return g_disp ? g_disp->width() - g_ui.px(120) : g_right;
}
int bar_w() { return g_line_h * 6 / 10; }
int bar_x() { return g_x - bar_w() - g_ui.px(12); }
bool choice_panel() {
    return g_view == VIEW_UNBIND || g_view == VIEW_FOOTER_RIGHT || g_view == VIEW_FOOTER_CENTER ||
           g_view == VIEW_FONT || g_view == VIEW_GALLERY_TYPE ||
           g_view == VIEW_GALLERY_GRAY || g_view == VIEW_GALLERY_SIZE;
}
View choice_parent() {
    if (g_view == VIEW_UNBIND) return VIEW_ACCOUNT;
    return (g_view == VIEW_GALLERY_TYPE || g_view == VIEW_GALLERY_GRAY ||
            g_view == VIEW_GALLERY_SIZE)
        ? VIEW_GALLERY : VIEW_READER;
}
int panel_x() {
    if (g_view == VIEW_UNBIND) return g_x + (g_right - g_x) * 55 / 100;
    return g_ui.compact() ? g_x : g_x + g_ui.px(1250);
}
int panel_top() {
    if (g_view == VIEW_UNBIND) return row_y(g_parent_select) + row_stride();
    return row_y(g_ui.compact() ? 0 : g_parent_select);
}
int selection_bar_x() {
    return choice_panel() ? panel_x() - bar_w() - g_ui.px(12) : bar_x();
}
int selection_y(int item) {
    return choice_panel() ? panel_top() + item * row_stride() : row_y(item);
}
void draw_bar(int item, uint8_t color) {
    if (!choice_panel() && item / rows_per_page() != g_page) return;
    const int x = selection_bar_x();
    const int y = selection_y(item);
    const int w = bar_w(), h = g_line_h * 4 / 5;
    g_disp->fillRect(x, y, w, h, color);
    g_disp->fillRect(x + 4, y + 4, w - 8, h - 8, BBEP_WHITE);
    if (color == BBEP_WHITE)
        g_disp->seed1bppPreviousBlackFrameMask(x, y, w, h, 4);
}

void partial_logical_x(int x, int width) {
    if (width <= 0) return;
    int start, end;
    const int rot = g_disp->getRotation();
    if (rot == 90 || rot == 270) {
        start = g_disp->width() - x - width - 1;
        end = g_disp->width() - x;
    } else {
        start = g_y;
        end = g_disp->height() - 1;
    }
    const int limit = (rot == 90 || rot == 270)
        ? g_disp->width() - 1 : g_disp->height() - 1;
    start = max(0, start);
    end = min(limit, end);
    if (start <= end) g_disp->partialUpdate(false, start, end);
}

void draw_qr_text(const char* text, int x, int y, int module) {
    if (!text || !text[0]) return;
    constexpr uint8_t version = 2;
    uint8_t data[qrcode_getBufferSize(version)];
    QRCode code;
    qrcode_initText(&code, data, version, ECC_LOW, text);
    const int side = code.size;
    g_disp->fillRect(x - 4 * module, y - 4 * module,
                     (side + 8) * module, (side + 8) * module, BBEP_WHITE);
    for (int r = 0; r < side; ++r)
        for (int c = 0; c < side; ++c)
            if (qrcode_getModule(&code, c, r))
                g_disp->fillRect(x + c * module, y + r * module,
                                 module, module, BBEP_BLACK);
}

void draw_binding_qr(const char* text, int x, int y, int available) {
    QRCode code;
    const uint8_t version = reader_cloud_qr_version(strlen(text));
    uint8_t* data = version ? static_cast<uint8_t*>(malloc(qrcode_getBufferSize(version))) : nullptr;
    const bool ok = data && qrcode_initText(&code, data, version, ECC_LOW, text) == 0;
    if (ok && available >= code.size + 8) {
        const int module = min(10, available / (code.size + 8));
        const int side = (code.size + 8) * module;
        g_disp->fillRect(x, y, side, side, BBEP_WHITE);
        for (int r = 0; r < code.size; ++r)
            for (int c = 0; c < code.size; ++c)
                if (qrcode_getModule(&code, c, r))
                    g_disp->fillRect(x + (c + 4) * module, y + (r + 4) * module,
                                     module, module, BBEP_BLACK);
    } else {
        utf8font_drawSingleLine_buf("二维码生成失败，请重试", x, y, g_right,
                                    g_line_h, g_disp->currentBuffer(),
                                    g_disp->width(), g_disp->height());
    }
    free(data);
}

int draw_wrapped_text(const char* text, int x, int y, int right,
                      int max_lines, int line_height, uint8_t* buf,
                      int buf_w, int buf_h) {
    if (!text || !text[0] || !buf || right <= x || max_lines <= 0) return 0;
    int line = 0;
    int cur_x = x;
    const char* p = text;
    while (*p && line < max_lines) {
        if (*p == '\n') {
            ++line;
            cur_x = x;
            ++p;
            continue;
        }
        const uint8_t len = utf8_char_length((uint8_t)*p);
        if (!len) {
            ++p;
            continue;
        }
        const uint16_t cp = decode_utf8_to_codepoint(p, len);
        int advance = get_glyph_adv_width(cp);
        if (cp == 0x20) advance = line_height / 2;
        else if (cp == 0x3000) advance = max(1, line_height);
        if (advance > 0 && cur_x > x && cur_x + advance > right) {
            ++line;
            cur_x = x;
            if (line >= max_lines) break;
        }
        const int drawn = cp == 0x3000
            ? advance
            : utf8font_draw_glyph_buf(cp, cur_x, y + line * line_height,
                                      buf, buf_w, buf_h);
        if (drawn > 0) cur_x += drawn;
        else if (advance > 0) cur_x += advance;
        p += len;
    }
    return min(max_lines, line + 1);
}

void draw_wrapped_row(const char* text, int x, int right, int max_lines,
                      int* y, int line_height, uint8_t* buf,
                      int buf_w, int buf_h) {
    if (!y) return;
    const int used = draw_wrapped_text(text, x, *y, right, max_lines,
                                       line_height, buf, buf_w, buf_h);
    *y += max(1, used) * line_height;
}

void render() {
    const int w = g_disp->width(), h = g_disp->height();
    uint8_t* buf = g_disp->currentBuffer();
    const View active_view = g_view;
    const bool panel = choice_panel() && (!g_ui.compact() || g_view == VIEW_UNBIND);
    const int unbind_x = g_view == VIEW_UNBIND ? panel_x() : 0;
    if (panel) g_view = choice_parent();
    utf8font_drawSingleLine_buf(title(), 2 * utf8font_font_height(UTF8FONT_BODY), g_y, g_right, g_line_h,
                                buf, w, h);
    const int rows = rows_per_page();
    const int first = g_page * rows;
    const int end = min(item_count(), first + rows);
    const int list_right = active_view == VIEW_UNBIND && panel ? unbind_x - bar_w() - g_ui.px(80) : g_right;
    char line[160];
    for (int i = first; i < end; ++i) {
        if (g_view == VIEW_READING_STATS && i >= 2 && g_daily_records &&
            static_cast<size_t>(i - 2) < g_daily_record_count) {
            const ReaderDailyRecord& record = g_daily_records[i - 2];
            char date[16], duration[48], name[256];
            format_reading_day(record.day_number, date, sizeof(date));
            format_duration(record.reading_seconds, duration, sizeof(duration));
            const int gap = g_line_h / 4;
            const int name_x = g_x + utf8font_measure_text(date) + gap;
            const int duration_x = g_right - utf8font_measure_text(duration);
            ui_fit_text(record.title, name, sizeof(name), duration_x - gap - name_x);
            utf8font_drawSingleLine_buf(date, g_x, row_y(i), name_x - gap,
                                        g_line_h, buf, w, h);
            utf8font_drawSingleLine_buf(name, name_x, row_y(i), duration_x - gap,
                                        g_line_h, buf, w, h);
            utf8font_drawSingleLine_buf(duration, duration_x, row_y(i), g_right,
                                        g_line_h, buf, w, h);
            continue;
        }
        const char* text = item_text(i, line, sizeof(line));
        char fitted[160];
        if (active_view == VIEW_UNBIND && panel) {
            ui_fit_text(text, fitted, sizeof(fitted), list_right - g_x);
            text = fitted;
        }
        utf8font_drawSingleLine_buf(text, g_x, row_y(i), list_right,
                                    g_line_h, buf, w, h);
    }
    if (panel) {
        g_view = active_view;
        const int count = item_count();
        if (g_view == VIEW_UNBIND)
            utf8font_drawSingleLine_buf("取消绑定？", panel_x(), panel_top() - row_stride(),
                                        g_right, g_line_h, buf, w, h);
        // A short rule visually attaches the parent item to its choices,
        // matching the bookmark side-panel interaction.
        const int connector_y = panel_top() + g_line_h * 2 / 5 -
            (g_view == VIEW_UNBIND ? row_stride() : 0);
        const int connector_x = g_view == VIEW_UNBIND
            ? list_right + g_ui.px(12) : g_x + g_ui.px(850);
        g_disp->fillRect(connector_x, connector_y,
                         panel_x() - connector_x - g_ui.px(15),
                         max(2, g_ui.px(4)), BBEP_BLACK);
        for (int i = 0; i < count; ++i) {
            const char* text = item_text(i, line, sizeof(line));
            utf8font_drawSingleLine_buf(text, panel_x(),
                                        panel_top() + i * row_stride(),
                                        g_right, g_line_h, buf, w, h);
        }
    }

    if (g_view == VIEW_WIFI && g_wifi_enabled) {
        const int info_x = g_x;
        const int info_y = row_y(0) + 2 * g_line_h;
        char status[64];
        snprintf(status, sizeof(status), "连接状态：%s",
                 station_connected() ? "已连接" : "未连接");
        utf8font_drawSingleLine_buf(status, info_x, info_y, g_right,
                                    g_line_h, buf, w, h);
        char connected_wifi[128];
        const String active_ssid = station_connected() ? WiFi.SSID() : String();
        snprintf(connected_wifi, sizeof(connected_wifi), "连接WIFI：%s",
                 active_ssid.length() ? active_ssid.c_str() : "--");
        char clipped_wifi[128];
        ui_fit_text(connected_wifi, clipped_wifi, sizeof(clipped_wifi), g_right - info_x);
        utf8font_drawSingleLine_buf(clipped_wifi, info_x,
                                    info_y + g_line_h, g_right, g_line_h,
                                    buf, w, h);
        utf8font_drawSingleLine_buf("手机连接热点：Terminator-V2", info_x,
                                    info_y + 2 * g_line_h, g_right, g_line_h,
                                    buf, w, h);
        utf8font_drawSingleLine_buf("http://192.168.4.1", info_x,
                                    info_y + 3 * g_line_h, g_right, g_line_h,
                                    buf, w, h);
        draw_qr_text("http://192.168.4.1",
                     info_x + g_ui.px(170), info_y + 5 * g_line_h,
                     max(8, g_ui.px(12)));
    }
    if (g_view == VIEW_NETWORK_TRANSFER) {
        // This is an information page, so its body does not need the menu's
        // large selection-marker gutter. Mirror both columns around the
        // center rule and keep only the normal screen-edge margin.
        const int edge_margin = network_content_left();
        const int center_gap = g_ui.px(80);
        const int left_x = edge_margin;
        const int col_right = w / 2 - center_gap;
        const int center_x = w / 2 + center_gap;
        const int content_right = network_content_right();
        const int info_y = row_y(0) + 2 * g_line_h;
        const int footer_y = h - g_line_h - 5;
        const int folder_hint_y = footer_y - 2 * g_line_h;
        const bool connected = station_connected();
        char line[192];
        int left_y = info_y;
        int right_y = info_y;
        draw_wrapped_row("路由器WIFI", left_x, col_right, 1, &left_y,
                         g_line_h, buf, w, h);
        snprintf(line, sizeof(line), "状态：%s",
                 connected ? "已连接" : "未连接");
        draw_wrapped_row(line, left_x, col_right, 2, &left_y,
                         g_line_h, buf, w, h);
        const String ssid = connected ? WiFi.SSID() : String();
        snprintf(line, sizeof(line), "名称：%s",
                 ssid.length() ? ssid.c_str() : "--");
        draw_wrapped_row(line, left_x, col_right, 2, &left_y,
                         g_line_h, buf, w, h);
        const IPAddress ip = connected ? WiFi.localIP()
                                       : IPAddress(0, 0, 0, 0);
        snprintf(line, sizeof(line), "http://%s",
                 ip.toString().c_str());
        draw_wrapped_row(line, left_x, col_right, 2, &left_y,
                         g_line_h, buf, w, h);

        draw_wrapped_row("设备热点WIFI", center_x, content_right, 1, &right_y,
                         g_line_h, buf, w, h);
        draw_wrapped_row("状态：已开启", center_x, content_right, 2, &right_y,
                         g_line_h, buf, w, h);
        draw_wrapped_row("名称：Terminator-V2", center_x, content_right, 2,
                         &right_y, g_line_h, buf, w, h);
        draw_wrapped_row("http://192.168.4.1", center_x, content_right, 2,
                         &right_y, g_line_h, buf, w, h);

        const int qr_y = max(left_y, right_y) + g_line_h / 2;
        if (connected) {
            char url[40];
            snprintf(url, sizeof(url), "http://%s", ip.toString().c_str());
            draw_qr_text(url, left_x + g_ui.px(170), qr_y,
                         max(7, g_ui.px(10)));
        } else {
            draw_wrapped_text("连接后显示二维码", left_x, qr_y, col_right,
                              2, g_line_h, buf, w, h);
        }
        draw_qr_text("http://192.168.4.1", center_x + g_ui.px(170), qr_y,
                     max(7, g_ui.px(10)));

        const int rule_x = w / 2;
        g_disp->fillRect(rule_x, info_y, max(2, g_ui.px(3)),
                         max(1, folder_hint_y - info_y - g_line_h / 2),
                         BBEP_BLACK);
        const char* folder_hint = g_ui.compact()
            ? "图片→/img/局域网上传\n书籍→/Books/Inbox（待看）"
            : "上传目录：图片→/img/局域网上传（图库）；书籍→/Books/Inbox（普通书架/待看）";
        draw_wrapped_text(folder_hint, left_x, folder_hint_y, content_right,
                          2, g_line_h, buf, w, h);
    }
    if (g_view == VIEW_ACCOUNT) {
        int info_y = row_y(item_count()) + g_line_h / 2;
        draw_wrapped_row(g_cloud_status, g_x, g_right, 2, &info_y,
                         g_line_h, buf, w, h);
        if (g_binding_qr[0]) {
            const int qr_y = info_y + g_line_h / 2;
            const int side = min(g_right - g_x, h - 2 * g_line_h - qr_y);
            draw_binding_qr(g_binding_qr, g_x, qr_y, side);
        }
    }
    if (g_view == VIEW_PRIVACY || g_view == VIEW_SYNC) {
        int note_y = row_y(item_count()) + g_line_h / 2;
        if (g_view == VIEW_PRIVACY) {
            draw_wrapped_row("不足5分钟的每日记录保留，仅隐藏显示。", g_x, g_right,
                             2, &note_y, g_line_h, buf, w, h);
        } else {
            draw_wrapped_row(g_sync_result ? g_sync_result : "退出书籍时增量同步；手动同步上传全部记录。",
                             g_x, g_right, 2, &note_y, g_line_h, buf, w, h);
            draw_wrapped_row("精细操作请登录网站。", g_x, g_right,
                             2, &note_y, g_line_h, buf, w, h);
        }
    }
    if (g_view == VIEW_FOLDER || g_view == VIEW_MISC) {
        utf8font_drawSingleLine_buf("暂无设置", g_x + g_ui.px(700), g_y + g_line_h,
                                    g_right, g_line_h, buf, w, h);
    }
    if (g_view == VIEW_GALLERY ||
        (panel && active_view == VIEW_GALLERY_TYPE)) {
        utf8font_drawSingleLine_buf("当前图库目录：/img",
                                    g_ui.compact() ? g_x : g_x + g_ui.px(700),
                                    g_ui.compact() ? row_y(item_count()) + g_line_h / 2 : g_y + g_line_h,
                                    g_right, g_line_h,
                                    buf, w, h);
    }
    if (active_view == VIEW_FONT) {
        utf8font_drawSingleLine_buf(g_ui.compact() ? "下次打开时应用并重建索引" : "下次打开书籍时生效并按需重建索引",
                                    g_x, h - 2 * g_line_h, g_right,
                                    g_line_h, buf, w, h);
    }
    if (g_view == VIEW_READING_DETAIL && g_daily_records &&
        g_daily_detail_index < g_daily_record_count) {
        const ReaderDailyRecord& record =
            g_daily_records[g_daily_detail_index];
        char date[16], duration[48], detail_line[320];
        format_reading_day(record.day_number, date, sizeof(date));
        format_duration(record.reading_seconds, duration, sizeof(duration));
        int detail_y = row_y(0) + g_line_h * 3 / 2;
        snprintf(detail_line, sizeof(detail_line),
                 "日期：%s（凌晨5点结算）", date);
        draw_wrapped_row(detail_line, g_x, g_right, 2, &detail_y, g_line_h,
                         buf, w, h);
        snprintf(detail_line, sizeof(detail_line), "TITLE：%s", record.title);
        draw_wrapped_row(detail_line, g_x, g_right, 2, &detail_y, g_line_h,
                         buf, w, h);
        snprintf(detail_line, sizeof(detail_line), "文件名：%s",
                 record.filename);
        draw_wrapped_row(detail_line, g_x, g_right, 2, &detail_y, g_line_h,
                         buf, w, h);
        snprintf(detail_line, sizeof(detail_line), "阅读时间：%s", duration);
        draw_wrapped_row(detail_line, g_x, g_right, 1, &detail_y, g_line_h,
                         buf, w, h);
    }

    const int footer_y = h - g_line_h - 5;
    const int mv = sysmode_read_battery_mv();
    char battery[16], time_text[16], page[32];
    sysmode_format_footer_battery(battery, sizeof(battery), mv);
    sysmode_format_rtc_time(time_text, sizeof(time_text));
    const int pages = max(1, (item_count() + rows - 1) / rows);
    snprintf(page, sizeof(page), "%d/%d页", g_page + 1, pages);
    const bool warning = sysmode_begin_footer_warning(*g_disp, footer_y, mv);
    sysmode_draw_footer_text(*g_disp, warning, battery, 5, footer_y,
                             g_right, g_line_h);
    const int page_w = utf8font_measure_text(page);
    sysmode_draw_footer_text(*g_disp, warning, page, (w - page_w) / 2,
                             footer_y, w - 5, g_line_h);
    const int time_w = utf8font_measure_text(time_text);
    sysmode_draw_footer_text(*g_disp, warning, time_text, w - time_w - 5,
                             footer_y, w - 5, g_line_h);
}

void refresh_full() {
    if (!g_disp) return;
    if (g_view == VIEW_DEBUG_GRAYSCALE) {
        t2_btn_capture_begin();
        g_disp->setMode(BB_MODE_4BPP);
        g_disp->fillScreen(15);

        const int width = g_disp->width();
        const int height = g_disp->height();
        const int margin_y = max(2, g_ui.px(12));
        const int row_h = max(1, (height - 2 * margin_y) / 16);
        const int label_w = max(g_ui.px(115),
                                utf8font_measure_text("15") + g_ui.px(16));
        const int gap = max(2, g_ui.px(8));
        const int contact_w = min(width / 4, g_ui.px(440));
        const int gray_x = label_w;
        const int contact_x = width - contact_w;
        const int gray_w = max(1, contact_x - gap - gray_x);

        char label[8];
        for (int gray = 0; gray < 16; ++gray) {
            const int y0 = margin_y + gray * row_h;
            const int y1 = (gray == 15) ? height - margin_y
                                        : margin_y + (gray + 1) * row_h;
            const int rh = max(1, y1 - y0);

            snprintf(label, sizeof(label), "%d", gray);
            utf8font_drawSingleLine_buf(label, g_ui.px(4), y0,
                                        label_w - gap, rh,
                                        g_disp->currentBuffer(), width,
                                        height);
            g_disp->fillRect(gray_x, y0, gray_w, rh, gray);

            // Each row compares this gray with the next one. The final row
            // closes the loop with 15/0. A comb-shaped boundary exercises
            // direct contact in both directions; the four rightmost pixels
            // reproduce the A/B/A single-pixel glitch seen in cached images.
            const int other = gray == 15 ? 0 : gray + 1;
            const int split = contact_x + contact_w / 2;
            const int tooth = max(2, contact_w / 8);
            g_disp->fillRect(contact_x, y0, split - contact_x, rh, gray);
            g_disp->fillRect(split, y0, width - split, rh, other);
            const int bands = 6;
            for (int band = 0; band < bands; ++band) {
                const int by0 = y0 + band * rh / bands;
                const int by1 = y0 + (band + 1) * rh / bands;
                if ((band & 1) == 0)
                    g_disp->fillRect(split - tooth, by0, tooth,
                                     max(1, by1 - by0), other);
                else
                    g_disp->fillRect(split, by0, tooth,
                                     max(1, by1 - by0), gray);
            }
            if (contact_w >= 8) {
                g_disp->fillRect(width - 4, y0, 1, rh, gray);
                g_disp->fillRect(width - 3, y0, 1, rh, other);
                g_disp->fillRect(width - 2, y0, 1, rh, gray);
                g_disp->fillRect(width - 1, y0, 1, rh, other);
            }
        }

        g_disp->fullUpdate(CLEAR_FAST, false);
        g_disp->backupPlane();
        t2_btn_capture_end();
        return;
    }
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    g_disp->fillScreen(BBEP_WHITE);
    render();
    draw_bar(g_select, BBEP_BLACK);
    g_previous = g_select;
    g_disp->fullUpdate(CLEAR_FAST, false);
    g_disp->backupPlane();
    t2_btn_capture_end();
}

// Same page/state changes use the partial waveform; full clearing belongs to
// directory transitions. Recompose in RAM without a visible white pre-clear.
void refresh_partial_page() {
    if (!g_disp) return;
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    g_disp->fillScreen(BBEP_WHITE);
    render();
    draw_bar(g_select, BBEP_BLACK);
    const int rotation = g_disp->getRotation();
    g_disp->partialUpdate(false, 0,
        (rotation == 90 || rotation == 270 ? g_disp->width() : g_disp->height()) - 1);
    g_disp->backupPlane();
    t2_btn_capture_end();
}

void refresh_cloud_area() {
    if (!g_disp) return;
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    const int x = bar_x();
    const int y = g_view == VIEW_ACCOUNT
        ? row_y(item_count()) + g_line_h / 2 : row_y(1);
    g_disp->fillRect(x, y, g_disp->width() - x, g_disp->height() - y, BBEP_WHITE);
    render();
    draw_bar(g_select, BBEP_BLACK);
    const int rotation = g_disp->getRotation();
    if (rotation == 90 || rotation == 270)
        partial_logical_x(x, g_disp->width() - x);
    else g_disp->partialUpdate(false, y, g_disp->height() - 1);
    t2_btn_capture_end();
}

void end_sync_loading() {
    if (!g_sync_loading) return;
    g_sync_loading = false;
    loading_ui_end();
    loading_ui_take_shown();
}

void refresh_selection() {
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    draw_bar(g_previous, BBEP_WHITE);
    draw_bar(g_select, BBEP_BLACK);
    partial_logical_x(selection_bar_x() - 1, bar_w() + 2);
    t2_btn_capture_end();
    g_previous = g_select;
}

void refresh_item_line(int item) {
    if (item / rows_per_page() != g_page) return;
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    g_disp->fillRect(g_x, row_y(item), g_right - g_x, g_line_h,
                     BBEP_WHITE);
    char line[160];
    const char* value = item_text(item, line, sizeof(line));
    utf8font_drawSingleLine_buf(value, g_x, row_y(item), g_right, g_line_h,
                                g_disp->currentBuffer(), g_disp->width(),
                                g_disp->height());
    partial_logical_x(g_x, g_right - g_x);
    t2_btn_capture_end();
}

void refresh_radio_marks(int choices) {
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    const int marker_w = utf8font_measure_text("[x]") + 10;
    char line[160];
    for (int i = 1; i <= choices; ++i) {
        g_disp->fillRect(g_x, row_y(i), marker_w, g_line_h, BBEP_WHITE);
        const char* value = item_text(i, line, sizeof(line));
        char marker[5] = {};
        memcpy(marker, value, min((size_t)3, strlen(value)));
        utf8font_drawSingleLine_buf(marker, g_x, row_y(i), g_x + marker_w,
                                    g_line_h, g_disp->currentBuffer(),
                                    g_disp->width(), g_disp->height());
    }
    partial_logical_x(g_x, marker_w);
    t2_btn_capture_end();
}

void refresh_wifi_area() {
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    const int refresh_x = g_view == VIEW_NETWORK_TRANSFER
        ? network_content_left() : g_x;
    g_disp->fillRect(refresh_x, g_y + g_line_h, g_right - refresh_x,
                     g_disp->height() - g_y - g_line_h, BBEP_WHITE);
    render();
    draw_bar(g_select, BBEP_BLACK);
    partial_logical_x(refresh_x, g_right - refresh_x);
    t2_btn_capture_end();
}

void update_account_wifi() {
    const bool connected = station_connected();
    const String ssid = connected ? WiFi.SSID() : String();
    char wifi[128];
    snprintf(wifi, sizeof(wifi), "%s%s", connected ? "已连接 " : "未连接", ssid.c_str());
    ui_fit_text(wifi, g_account_wifi, sizeof(g_account_wifi),
                g_right - g_x - utf8font_measure_text("WIFI："));
}

void set_view(View view) {
    if (view == VIEW_ACCOUNT) {
        snprintf(g_account_id, sizeof(g_account_id), "%s", reader_cloud_device_id());
        snprintf(g_account_status, sizeof(g_account_status), "%s", reader_cloud_account());
        const uint64_t now = sysmode_rtc_timestamp();
        if (now) {
            char date[16];
            format_reading_day(static_cast<uint32_t>(now / 86400ULL), date, sizeof(date));
            snprintf(g_account_time, sizeof(g_account_time), "%s-%02u:%02u", date,
                     static_cast<unsigned>((now % 86400ULL) / 3600ULL),
                     static_cast<unsigned>((now % 3600ULL) / 60ULL));
        } else snprintf(g_account_time, sizeof(g_account_time), "未设置");
        update_account_wifi();
    }
    if (view == VIEW_SYNC) g_sync_result = nullptr;
    const View previous = g_view;
    if (view == VIEW_READING_STATS && previous != VIEW_READING_DETAIL)
        load_daily_records();
    else if (view != VIEW_READING_STATS && view != VIEW_READING_DETAIL)
        release_daily_records();
    g_view = view;
    g_reader_cleanup_confirm = -1;
    g_reader_cleanup_result = -1;
    g_select = g_previous = 0;
    g_page = 0;
    refresh_full();
}

void open_choice_panel(View view, int selected) {
    g_parent_select = g_select;
    g_view = view;
    g_select = g_previous = max(0, min(item_count() - 1, selected));
    g_page = 0;
    if (view == VIEW_UNBIND) { refresh_partial_page(); return; }
    if (g_ui.compact()) { refresh_full(); return; }
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    render();
    draw_bar(g_select, BBEP_BLACK);
    const int panel_left = g_x + g_ui.px(850);
    partial_logical_x(panel_left, g_right - panel_left);
    t2_btn_capture_end();
}

void close_choice_panel() {
    const View parent = choice_parent();
    if (g_view == VIEW_UNBIND) {
        g_view = parent;
        g_select = g_previous = g_parent_select;
        g_page = 0;
        refresh_partial_page();
        return;
    }
    if (g_ui.compact()) {
        g_view = parent;
        g_select = g_previous = g_parent_select;
        g_page = 0;
        refresh_full();
        return;
    }
    const int left = g_x + g_ui.px(850);
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
    draw_bar(g_select, BBEP_WHITE);
    g_disp->fillRect(left, g_y + g_line_h,
                     g_right - left,
                     g_disp->height() - g_y - 2 * g_line_h,
                     BBEP_WHITE);
    partial_logical_x(left, g_right - left);
    t2_btn_capture_end();
    g_view = parent;
    g_select = g_previous = g_parent_select;
    g_page = 0;
}

void persist(const char* key, uint8_t value) {
    if (g_prefs_ready) g_prefs.putUChar(key, value);
}

void save_wifi_credentials() {
    if (!g_server.hasArg("ssid")) return;
    String ssid = g_server.arg("ssid");
    String password = g_server.arg("password");
    ssid.trim();
    if (!ssid.length()) return;
    if (g_prefs_ready) {
        g_prefs.putString("wifi_ssid", ssid);
        g_prefs.putString("wifi_pass", password);
    }
    WiFi.begin(ssid.c_str(), password.c_str());
}

void start_wifi() {
    g_wifi_ui = true;
    if (g_cloud_wifi_lease) { g_wifi_config_pending = true; return; }
    g_wifi_config_pending = false;
    if (g_server_ready) return;
    ++g_wifi_entry_count;
    if (g_wifi_driver_stopped) {
        const esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            Serial.printf("settings: WiFi radio restart failed=%d\n", (int)err);
            return;
        }
        g_wifi_driver_stopped = false;
    }
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP("Terminator-V2");
    if (g_prefs_ready) {
        const String ssid = g_prefs.getString("wifi_ssid", "");
        const String password = g_prefs.getString("wifi_pass", "");
        if (ssid.length()) WiFi.begin(ssid.c_str(), password.c_str());
    }
    if (!g_routes_ready) {
    const char* upload_headers[] = {
        "X-Upload-Id", "X-Upload-Kind", "X-Upload-Name",
        "X-Upload-Folder", "X-Upload-Offset", "X-Upload-Total"
    };
    g_server.collectHeaders(upload_headers,
                            sizeof(upload_headers) / sizeof(upload_headers[0]));
    g_server.on("/", HTTP_GET, []() {
        if (g_view == VIEW_NETWORK_TRANSFER) {
            send_transfer_page();
            return;
        }
        g_server.send(200, "text/html; charset=utf-8",
            "<!doctype html><meta name=viewport content='width=device-width'>"
            "<title>Terminator-V2 联网</title><h2>配置 Wi-Fi</h2>"
            "<form method=post action=/save>Wi-Fi：<input name=ssid required><br><br>"
            "密码：<input name=password type=password><br><br>"
            "<button>保存并连接</button></form>"
            "<p id=t>正在同步手机时间……</p>"
            "<script>let d=new Date();fetch('/time?y='+d.getFullYear()+'&mo='+(d.getMonth()+1)"
            "+'&d='+d.getDate()+'&h='+d.getHours()+'&mi='+d.getMinutes()+'&s='+d.getSeconds())"
            ".then(r=>r.text()).then(x=>document.getElementById('t').textContent=x)"
            ".catch(()=>document.getElementById('t').textContent='时间同步失败');</script>");
    });
    g_server.on("/time", HTTP_GET, []() {
        const bool ok = g_server.hasArg("y") && g_server.hasArg("mo") &&
            g_server.hasArg("d") && g_server.hasArg("h") &&
            g_server.hasArg("mi") && g_server.hasArg("s") &&
            sysmode_set_rtc_datetime(g_server.arg("y").toInt(),
                                      g_server.arg("mo").toInt(),
                                      g_server.arg("d").toInt(),
                                      g_server.arg("h").toInt(),
                                      g_server.arg("mi").toInt(),
                                      g_server.arg("s").toInt());
        if (ok) g_wifi_display_dirty = true;
        g_server.send(ok ? 200 : 400, "text/plain; charset=utf-8",
                      ok ? "时间已同步" : "时间同步失败");
    });
    g_server.on("/save", HTTP_POST, []() {
        if (!g_server.hasArg("ssid") || !g_server.arg("ssid").length()) {
            g_server.send(400, "text/html; charset=utf-8",
                          "<meta name=viewport content='width=device-width'>Wi-Fi名称不能为空。"
                          "<br><a href='/'>返回</a>");
            return;
        }
        save_wifi_credentials();
        const uint32_t started = millis();
        while (!station_connected() &&
               (uint32_t)(millis() - started) < 15000) delay(100);
        const bool connected = station_connected();
        g_last_connected = connected;
        g_wifi_display_dirty = true;
        g_server.send(connected ? 200 : 408, "text/html; charset=utf-8",
                      connected
                        ? "<meta name=viewport content='width=device-width'><h2>连接成功</h2>"
                          "Wi-Fi已连接，配置已保存。<br><a href='/'>返回</a>"
                        : "<meta name=viewport content='width=device-width'><h2>连接超时</h2>"
                          "请检查Wi-Fi名称和密码后重试。<br><a href='/'>返回</a>");
    });
    g_server.on("/upload/image", HTTP_POST, send_upload_result, []() {
        handle_upload_stream(UPLOAD_IMAGE);
    });
    g_server.on("/upload/book", HTTP_POST, send_upload_result, []() {
        handle_upload_stream(UPLOAD_BOOK);
    });
    // Raw requests use the project-local bounded bulk reader and resumable offsets.
    g_server.on("/upload/chunk", HTTP_POST, send_chunk_upload_result, []() {
        handle_raw_upload_chunk();
    });
    g_server.on("/upload/status", HTTP_GET, send_chunk_upload_status);
    g_server.on("/upload/ack", HTTP_POST, acknowledge_chunk_upload);
    g_server.on("/screenshots", HTTP_GET, send_screenshot_list);
    g_server.on("/screenshot", HTTP_GET, send_screenshot_download);
    const char* const probes[] = {
        "/favicon.ico", "/generate_204", "/gen_204",
        "/hotspot-detect.html", "/ncsi.txt", "/connecttest.txt",
        "/redirect", "/library/test/success.html", "/canonical.html",
        "/success.txt", "/apple-touch-icon.png",
        "/apple-touch-icon-precomposed.png"
    };
    for (const char* path : probes) {
        g_server.on(path, HTTP_ANY, []() {
            g_server.sendHeader("Location", "/");
            g_server.send(302, "text/plain", "");
        });
    }
    g_server.onNotFound([]() {
        g_server.sendHeader("Location", "/");
        g_server.send(302, "text/plain", "");
    });
    g_routes_ready = true;
    }
    g_server.begin();
    g_server_ready = true;
    g_last_connected = station_connected();
    g_wifi_display_dirty = false;
    g_wifi_debug_pending = true;
    g_wifi_debug_started = millis();
}

void start_saved_station(bool ui = true) {
    if (ui) g_wifi_ui = true;
    if (g_wifi_enabled) return;
    if (g_wifi_driver_stopped) {
        const esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            Serial.printf("network: WiFi radio restart failed=%d\n", (int)err);
            return;
        }
        g_wifi_driver_stopped = false;
    }
    WiFi.mode(WIFI_STA);
    String ssid, password;
    if (g_prefs_ready) {
        ssid = g_prefs.getString("wifi_ssid", "");
        password = g_prefs.getString("wifi_pass", "");
    }
    if (ssid.length()) WiFi.begin(ssid.c_str(), password.c_str());
    g_wifi_enabled = true;
    g_last_connected = station_connected();
    g_wifi_display_dirty = false;
    const IPAddress sta_ip = WiFi.localIP();
    Serial.printf(
        "NETWORK DEBUG status=%d connected=%d sta_ip=%s saved_ssid=%s\n",
        (int)WiFi.status(), g_last_connected ? 1 : 0,
        sta_ip.toString().c_str(), ssid.c_str());
}

void stop_wifi() {
    g_wifi_ui = false;
    g_wifi_config_pending = false;
    if (g_cloud_wifi_lease) return;
    reset_upload_state();
    for (auto& receipt : g_upload_receipts) receipt.clear();
    g_multipart_busy = false;
    if (g_server_ready) {
        g_server.stop();
        g_server_ready = false;
    }
    // Stop the radio but keep Arduino's low-level netif objects allocated.
    // Full deinit/reinit on this core can leave duplicate callbacks and fail
    // with "netstack cb reg failed" on the next entry.
    WiFi.disconnect(false, false);
    WiFi.softAPdisconnect(true);
    const esp_err_t stop_err = esp_wifi_stop();
    g_wifi_driver_stopped = stop_err == ESP_OK;
    if (!g_wifi_driver_stopped)
        Serial.printf("settings: WiFi radio stop failed=%d\n", (int)stop_err);
    g_wifi_enabled = false;
}

View parent_view() {
    switch (g_view) {
        case VIEW_ACCOUNT:
        case VIEW_PRIVACY: return VIEW_ROOT;
        case VIEW_SYNC: return VIEW_PRIVACY;
        case VIEW_NETWORK_TRANSFER: return VIEW_ROOT;
        case VIEW_SYSTEM: return VIEW_ROOT;
        case VIEW_WIFI: return VIEW_SYSTEM;
        case VIEW_READER: return VIEW_ROOT;
        case VIEW_READING_STATS: return VIEW_READER;
        case VIEW_READING_DETAIL: return VIEW_READING_STATS;
        case VIEW_FOOTER_RIGHT:
        case VIEW_FOOTER_CENTER:
        case VIEW_FONT: return VIEW_READER;
        case VIEW_GALLERY: return VIEW_ROOT;
        case VIEW_GALLERY_TYPE:
        case VIEW_GALLERY_GRAY:
        case VIEW_GALLERY_SIZE: return VIEW_GALLERY;
        case VIEW_FOLDER:
        case VIEW_MISC:
        case VIEW_DEBUG: return VIEW_ROOT;
        case VIEW_DEBUG_GRAYSCALE: return VIEW_DEBUG;
        case VIEW_ROOT: return VIEW_ROOT;
    }
    return VIEW_ROOT;
}

} // namespace

bool app_settings_blocks_deep_sleep_timeout() {
    return g_wifi_enabled || g_view == VIEW_NETWORK_TRANSFER ||
           g_view == VIEW_WIFI || g_view == VIEW_DEBUG ||
           g_view == VIEW_DEBUG_GRAYSCALE;
}

void app_settings_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_disp = &disp; g_x = x; g_y = y; g_right = max_w; g_line_h = line_h;
    g_ui = ui_layout(disp.width(), disp.height());
    g_prefs_ready = g_prefs.begin("reader", false);
    if (g_prefs_ready) {
        g_daily_stats_enabled = g_prefs.getBool("daily_stats", true);
        g_hide_short_records = g_prefs.getBool("hide_short", true);
        g_sync_enabled = g_prefs.getBool("sync_reading", false);
        g_footer_right = (ReaderFooterRightMode)min(2, (int)g_prefs.getUChar("foot_right", 0));
        g_footer_center = (ReaderFooterCenterMode)min(3, (int)g_prefs.getUChar("foot_center", 0));
        g_font_pair = min(2, (int)g_prefs.getUChar("font_pair", 0));
        g_gallery_type = min(2, (int)g_prefs.getUChar("gallery_type", 0));
        g_gallery_show_filename = g_prefs.getBool("gallery_name", false);
        g_gallery_linear_gray = g_prefs.getBool("gallery_linear", true);
        g_gallery_fullscreen = g_prefs.getBool("gallery_full", true);
        g_gallery_fs_dither = g_prefs.getBool("gallery_fs", true);
        g_gallery_update_thumbnail_on_edit =
            g_prefs.getBool("gal_thumb_edit", false);
        // One-time migration for the scanner-calibrated OC1 output curve.
        // Existing devices may have persisted the former false defaults; make
        // the newly calibrated linear+FS path active once, after which the
        // user's normal setting changes remain authoritative.
        if (READER_DISPLAY_PANEL == BBEP_DISPLAY_ED1150C1 &&
            g_prefs.getUChar("oc1_gray_cal", 0) < 1) {
            g_gallery_linear_gray = true;
            g_gallery_fs_dither = true;
            g_prefs.putBool("gallery_linear", true);
            g_prefs.putBool("gallery_fs", true);
            g_prefs.putUChar("oc1_gray_cal", 1);
        }
        power_set_auto_sleep_enabled(g_prefs.getBool("auto_sleep", true));
    }
    g_wifi_enabled = false;
    reader_cloud_init();
}

void app_settings_open() {
    g_direct_section = false;
    set_view(VIEW_ROOT);
}
void app_settings_open_section(AppSettingsSection section) {
    g_direct_section = true;
    View view = VIEW_SYSTEM;
    if (section == APP_SETTINGS_READER) view = VIEW_READER;
    else if (section == APP_SETTINGS_GALLERY) view = VIEW_GALLERY;
    else if (section == APP_SETTINGS_FOLDER) view = VIEW_FOLDER;
    set_view(view);
}
void app_network_transfer_open() {
    g_direct_section = false;
    g_view = VIEW_NETWORK_TRANSFER;
    g_select = g_previous = g_page = 0;
    g_wifi_enabled = true;
    start_wifi();
    refresh_full();
}
void app_settings_close() {
    end_sync_loading();
    reader_cloud_cancel_binding();
    if (g_server_ready || g_wifi_enabled) stop_wifi();
    g_view = VIEW_ROOT; g_select = g_previous = g_page = 0;
    g_direct_section = false;
    release_daily_records();
}

void app_settings_move_selection(int delta) {
    if (g_sync_loading) return;
    const int count = item_count();
    if (!delta || count <= 1) return;
    if (g_view == VIEW_READER &&
        (g_reader_cleanup_confirm >= 0 || g_reader_cleanup_result >= 0)) {
        const int changed = g_reader_cleanup_confirm >= 0
            ? g_reader_cleanup_confirm : g_reader_cleanup_result;
        g_reader_cleanup_confirm = -1;
        g_reader_cleanup_result = -1;
        refresh_item_line(changed);
    }
    const int old_page = g_page;
    g_previous = g_select;
    g_select = (g_select + delta) % count;
    if (g_select < 0) g_select += count;
    g_page = g_select / rows_per_page();
    if (g_page != old_page) refresh_partial_page(); else refresh_selection();
}

void app_settings_select_prev(bool page_only) {
    if (!page_only) { app_settings_move_selection(-1); return; }
    const int rows = rows_per_page();
    app_settings_move_selection(-rows);
}
void app_settings_select_next(bool page_only) {
    if (!page_only) { app_settings_move_selection(1); return; }
    const int rows = rows_per_page();
    app_settings_move_selection(rows);
}

bool app_settings_back() {
    end_sync_loading();
    if (g_view == VIEW_ROOT) return true;
    if (g_view == VIEW_ACCOUNT) reader_cloud_cancel_binding();
    if (g_view == VIEW_NETWORK_TRANSFER) {
        stop_wifi();
        return true;
    }
    if (choice_panel()) {
        close_choice_panel();
        return false;
    }
    if (g_direct_section && parent_view() == VIEW_ROOT) return true;
    if (g_view == VIEW_WIFI || g_view == VIEW_ACCOUNT) stop_wifi();
    set_view(parent_view());
    return false;
}

bool app_settings_enter() {
    if (g_sync_loading) return false;
    switch (g_view) {
        case VIEW_NETWORK_TRANSFER:
            stop_wifi();
            return true;
        case VIEW_ROOT:
            if (g_select == 0) return true;
            if (g_select == 1) {
                start_saved_station();
                reader_cloud_check_account();
                set_view(VIEW_ACCOUNT);
            }
            else if (g_select == 2) set_view(VIEW_SYSTEM);
            else if (g_select == 3) set_view(VIEW_READER);
            else if (g_select == 4) set_view(VIEW_GALLERY);
            else if (g_select == 5) set_view(VIEW_FOLDER);
            else if (g_select == 6) set_view(VIEW_PRIVACY);
            else if (g_select == 7) set_view(VIEW_MISC);
            else set_view(VIEW_DEBUG);
            break;
        case VIEW_ACCOUNT:
            if (g_select == 0) {
                reader_cloud_cancel_binding();
                stop_wifi();
                set_view(VIEW_ROOT);
            } else if (g_select == 1) {
                if (reader_cloud_bound()) open_choice_panel(VIEW_UNBIND, 1);
                else if (!reader_cloud_busy()) reader_cloud_start_binding();
            }
            break;
        case VIEW_UNBIND: {
            const bool confirmed = g_select == 0;
            close_choice_panel();
            if (confirmed) reader_cloud_unbind();
            break;
        }
        case VIEW_PRIVACY:
            if (g_select == 0) set_view(VIEW_ROOT);
            else if (g_select == 3) set_view(VIEW_SYNC);
            else {
                bool& value = g_select == 1 ? g_daily_stats_enabled : g_hide_short_records;
                value = !value;
                if (g_prefs_ready) g_prefs.putBool(g_select == 1 ? "daily_stats" : "hide_short", value);
                refresh_item_line(g_select);
            }
            break;
        case VIEW_SYNC:
            if (g_select == 0) set_view(VIEW_PRIVACY);
            else if (g_select == 1) {
                g_sync_enabled = !g_sync_enabled;
                if (g_prefs_ready) g_prefs.putBool("sync_reading", g_sync_enabled);
                refresh_item_line(1);
            } else {
                if (g_select == 2) {
                    if (reader_cloud_busy()) g_sync_result = "正在联网，请稍候再试";
                    else {
                        const bool accepted = reader_cloud_sync(true);
                        if (accepted) {
                            g_sync_loading = true;
                            loading_ui_set_default_name("");
                            loading_ui_begin();
                            loading_ui_promote(LOADING_UI_READING_SYNC);
                        }
                        snprintf(g_cloud_status, sizeof(g_cloud_status), "%s", reader_cloud_message());
                        g_sync_result = g_cloud_status;
                    }
                } else g_sync_result = "删除接口尚未开放，请到网站操作";
                if (!g_sync_loading) refresh_cloud_area();
            }
            break;
        case VIEW_SYSTEM:
            if (g_select == 0) {
                if (g_direct_section) return true;
                set_view(VIEW_ROOT);
            }
            else if (g_select == 1) {
                g_wifi_enabled = true;
                start_wifi();
                set_view(VIEW_WIFI);
            } else {
                power_set_auto_sleep_enabled(!power_auto_sleep_enabled());
                if (g_prefs_ready) g_prefs.putBool("auto_sleep", power_auto_sleep_enabled());
                refresh_item_line(2);
            }
            break;
        case VIEW_WIFI:
            stop_wifi();
            set_view(VIEW_SYSTEM);
            break;
        case VIEW_READER:
            if (g_select == 0) {
                if (g_direct_section) return true;
                set_view(VIEW_ROOT);
            }
            else if (g_select == 1)
                open_choice_panel(VIEW_FOOTER_RIGHT, (int)g_footer_right);
            else if (g_select == 2)
                open_choice_panel(VIEW_FOOTER_CENTER, (int)g_footer_center);
            else if (g_select == 3) open_choice_panel(VIEW_FONT, g_font_pair);
            else if (g_select == 4) set_view(VIEW_READING_STATS);
            else if (g_reader_cleanup_confirm != g_select) {
                g_reader_cleanup_result = -1;
                g_reader_cleanup_confirm = g_select;
                refresh_item_line(g_select);
            } else {
                const bool ok = g_select == 5
                    ? reader_storage_clear_all_caches()
                    : page_screenshot_clear_all();
                g_reader_cleanup_confirm = -1;
                g_reader_cleanup_result = g_select;
                g_reader_cleanup_result_ok = ok;
                refresh_item_line(g_select);
            }
            break;
        case VIEW_READING_STATS:
            if (g_select == 0) set_view(VIEW_READER);
            else if (g_select >= 2 && g_daily_records &&
                     static_cast<size_t>(g_select - 2) <
                         g_daily_record_count) {
                g_daily_detail_index = static_cast<size_t>(g_select - 2);
                set_view(VIEW_READING_DETAIL);
            }
            break;
        case VIEW_READING_DETAIL:
            set_view(VIEW_READING_STATS);
            break;
        case VIEW_FOOTER_RIGHT:
            g_daily_stats_enabled = g_prefs.getBool("daily_stats", true);
        g_hide_short_records = g_prefs.getBool("hide_short", true);
        g_sync_enabled = g_prefs.getBool("sync_reading", false);
        g_footer_right = (ReaderFooterRightMode)g_select;
            persist("foot_right", g_select);
            close_choice_panel();
            break;
        case VIEW_FOOTER_CENTER:
            g_footer_center = (ReaderFooterCenterMode)g_select;
            persist("foot_center", g_select);
            close_choice_panel();
            break;
        case VIEW_FONT:
            g_font_pair = g_select;
            persist("font_pair", g_select);
            close_choice_panel();
            break;
        case VIEW_GALLERY:
            if (g_select == 0) {
                if (g_direct_section) return true;
                set_view(VIEW_ROOT);
            }
            else if (g_select == 1)
                open_choice_panel(VIEW_GALLERY_TYPE, g_gallery_type);
            else if (g_select == 2)
                open_choice_panel(VIEW_GALLERY_GRAY,
                                  g_gallery_linear_gray ? 0 : 1);
            else if (g_select == 3)
                open_choice_panel(VIEW_GALLERY_SIZE,
                                  g_gallery_fullscreen ? 1 : 0);
            else if (g_select == 4) {
                g_gallery_show_filename = !g_gallery_show_filename;
                if (g_prefs_ready)
                    g_prefs.putBool("gallery_name", g_gallery_show_filename);
                refresh_item_line(4);
            } else if (g_select == 5) {
                g_gallery_fs_dither = !g_gallery_fs_dither;
                if (g_prefs_ready)
                    g_prefs.putBool("gallery_fs", g_gallery_fs_dither);
                img_clear_all_gallery_caches();
                refresh_item_line(5);
            } else if (g_select == 6) {
                g_gallery_update_thumbnail_on_edit =
                    !g_gallery_update_thumbnail_on_edit;
                if (g_prefs_ready)
                    g_prefs.putBool("gal_thumb_edit",
                                    g_gallery_update_thumbnail_on_edit);
                refresh_item_line(6);
            } else {
                img_clear_all_gallery_caches();
                refresh_item_line(7);
            }
            break;
        case VIEW_GALLERY_TYPE:
            g_gallery_type = g_select;
            persist("gallery_type", g_select);
            close_choice_panel();
            break;
        case VIEW_GALLERY_GRAY:
            g_gallery_linear_gray = g_select == 0;
            if (g_prefs_ready)
                g_prefs.putBool("gallery_linear", g_gallery_linear_gray);
            img_clear_all_gallery_caches();
            close_choice_panel();
            break;
        case VIEW_GALLERY_SIZE:
            g_gallery_fullscreen = g_select == 1;
            if (g_prefs_ready)
                g_prefs.putBool("gallery_full", g_gallery_fullscreen);
            close_choice_panel();
            break;
        case VIEW_FOLDER:
            if (g_direct_section) return true;
            set_view(VIEW_ROOT);
            break;
        case VIEW_MISC: set_view(VIEW_ROOT); break;
        case VIEW_DEBUG:
            if (g_select == 0) set_view(VIEW_ROOT);
            else set_view(VIEW_DEBUG_GRAYSCALE);
            break;
        case VIEW_DEBUG_GRAYSCALE:
            set_view(VIEW_DEBUG);
            break;
    }
    return false;
}

void app_settings_poll() {
    network_time_poll();
    reader_cloud_poll();
    if (g_wifi_config_pending && !g_cloud_wifi_lease) {
        start_wifi();
        if (g_disp && (g_view == VIEW_NETWORK_TRANSFER || g_view == VIEW_WIFI)) refresh_wifi_area();
    }
    if (g_cloud_seen != reader_cloud_revision()) {
        g_cloud_seen = reader_cloud_revision();
        const bool account_changed = strcmp(g_account_status, reader_cloud_account());
        const bool changed = strcmp(g_cloud_status, reader_cloud_message()) ||
            strcmp(g_account_status, reader_cloud_account()) ||
            strcmp(g_binding_qr, reader_cloud_qr_url());
        snprintf(g_cloud_status, sizeof(g_cloud_status), "%s", reader_cloud_message());
        snprintf(g_account_status, sizeof(g_account_status), "%s", reader_cloud_account());
        snprintf(g_binding_qr, sizeof(g_binding_qr), "%s", reader_cloud_qr_url());
        if (account_changed && g_disp && g_view == VIEW_ACCOUNT) refresh_item_line(1);
        if (changed && !g_sync_loading && g_disp &&
                 (g_view == VIEW_ACCOUNT ||
                  (g_view == VIEW_SYNC && g_sync_result == g_cloud_status)))
            refresh_cloud_area();
    }
    if (g_sync_loading) {
        loading_ui_poll();
        if (!reader_cloud_busy()) {
            end_sync_loading();
            if (reader_cloud_sync_succeeded()) set_view(VIEW_PRIVACY);
            else refresh_partial_page();
        }
    }
    expire_chunk_upload();
    if (g_wifi_enabled) power_note_activity();
    upload_activity_poll();
    if (g_server_ready) {
        // The configuration portal must remain reachable while a phone is
        // entering credentials. Wi-Fi is an explicit awake state; normal
        // automatic sleep resumes as soon as the switch is turned off.
        power_note_activity();
        g_server.handleClient();
        upload_activity_poll();
    }
    if (!g_disp || !g_wifi_enabled ||
        (g_view != VIEW_WIFI && g_view != VIEW_NETWORK_TRANSFER &&
         g_view != VIEW_ACCOUNT)) return;
    const uint32_t now = millis();
    if ((uint32_t)(now - g_last_wifi_poll) < 1000) return;
    g_last_wifi_poll = now;
    const bool connected = station_connected();
    if (g_view == VIEW_WIFI && g_wifi_debug_pending &&
        (connected || (uint32_t)(now - g_wifi_debug_started) >= 15000)) {
        const IPAddress sta_ip = WiFi.localIP();
        const IPAddress ap_ip = WiFi.softAPIP();
        Serial.printf(
            "WIFI DEBUG entry=%lu mode=%d status=%d connected=%d "
            "sta_ip=%s ap_ip=%s clients=%u ssid=%s\n",
            (unsigned long)g_wifi_entry_count, (int)WiFi.getMode(),
            (int)WiFi.status(), connected ? 1 : 0,
            sta_ip.toString().c_str(), ap_ip.toString().c_str(),
            (unsigned)WiFi.softAPgetStationNum(), WiFi.SSID().c_str());
        g_wifi_debug_pending = false;
    }
    if (connected != g_last_connected || g_wifi_display_dirty) {
        g_last_connected = connected;
        g_wifi_display_dirty = false;
        if (g_view == VIEW_ACCOUNT) {
            update_account_wifi();
            refresh_item_line(4);
        } else refresh_wifi_area();
    }
}

ReaderFooterRightMode app_settings_footer_right_mode() { return g_footer_right; }
ReaderFooterCenterMode app_settings_footer_center_mode() { return g_footer_center; }
int app_settings_reader_body_font_size() { static const int v[] = {80, 60, 40}; return v[g_font_pair]; }
int app_settings_reader_heading_font_size() { static const int v[] = {100, 80, 60}; return v[g_font_pair]; }
int app_settings_gallery_display_type() { return g_gallery_type; }
bool app_settings_gallery_show_filename() { return g_gallery_show_filename; }
bool app_settings_gallery_default_linear_gray() { return g_gallery_linear_gray; }
bool app_settings_gallery_default_fullscreen() { return g_gallery_fullscreen; }
bool app_settings_gallery_floyd_steinberg() { return g_gallery_fs_dither; }
bool app_settings_gallery_update_thumbnail_on_edit() {
    return g_gallery_update_thumbnail_on_edit;
}

bool app_settings_apply_reader_fonts() {
    const int body = app_settings_reader_body_font_size();
    const int heading = app_settings_reader_heading_font_size();
    if (utf8font_font_height(UTF8FONT_BODY) == body &&
        utf8font_font_height(UTF8FONT_HEADING) == heading) return true;
    char body_idx[64], body_fnt[64], heading_idx[64], heading_fnt[64];
    snprintf(body_idx, sizeof(body_idx), "/sdcard/font/default_font_%d.fdx", body);
    snprintf(body_fnt, sizeof(body_fnt), "/sdcard/font/default_font_%d.fnt", body);
    snprintf(heading_idx, sizeof(heading_idx), "/sdcard/font/default_font_%d.fdx", heading);
    snprintf(heading_fnt, sizeof(heading_fnt), "/sdcard/font/default_font_%d.fnt", heading);
    if (!SD_MMC.exists(body_idx + 7) || !SD_MMC.exists(body_fnt + 7) ||
        !SD_MMC.exists(heading_idx + 7) || !SD_MMC.exists(heading_fnt + 7)) {
        Serial.printf("settings: reader font files missing %d/%d\n", body, heading);
        return false;
    }
    if (!utf8font_init(body_idx, body_fnt)) return false;
    if (!utf8font_load_font(UTF8FONT_HEADING, heading_idx, heading_fnt)) {
        Serial.printf("settings: heading font load failed %d\n", heading);
        return false;
    }
    utf8font_select_font(UTF8FONT_BODY);
    Serial.printf("settings: reader fonts applied %d/%d\n", body, heading);
    return true;
}

bool app_settings_daily_stats_enabled() { return g_daily_stats_enabled; }

bool app_settings_sync_enabled() { return g_sync_enabled; }
void app_settings_cloud_wifi_acquire() {
    g_cloud_wifi_lease = true;
    start_saved_station(false);
}
void app_settings_cloud_wifi_release() {
    g_cloud_wifi_lease = false;
    if (!g_wifi_ui && g_wifi_enabled) stop_wifi();
}
