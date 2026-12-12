#include "local_network.h"
#include "local_portal.h"

#include "app_reader.h"
#include "btn.h"
#include "power.h"
#include "reader_storage.h"
#include "screenshot_browser.h"
#include "sysmode.h"
#include "utf8font.h"

#include <Arduino.h>
#include <Preferences.h>
#include <SD_MMC.h>
#include <WebServer.h>
#include <WiFi.h>
#include <errno.h>
#include <esp_wifi.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

namespace local_network {
namespace {

Preferences g_wifi_prefs;
WebServer g_server(80);
bool g_wifi_prefs_ready = false;
bool g_server_ready = false;
bool g_routes_ready = false;
bool g_wifi_driver_stopped = false;
bool g_wifi_enabled = false;
bool g_wifi_ui = false;
bool g_hotspot_only = false;
bool g_transfer_has_saved_wifi = false;
bool g_transfer_waiting_for_station = false;
uint32_t g_transfer_station_started = 0;
bool g_cloud_wifi_lease = false;
bool g_clock_wifi_lease = false;
uint32_t g_clock_wifi_started = 0;
bool g_wifi_config_pending = false;
bool g_wifi_start_error = false;
bool g_last_connected = false;
uint8_t g_last_hotspot_channel = 0;
bool g_wifi_display_dirty = false;
uint32_t g_last_wifi_poll = 0;
uint32_t g_wifi_entry_count = 0;
bool g_wifi_debug_pending = false;
uint32_t g_wifi_debug_started = 0;


constexpr uint32_t kWifiConnectTimeoutMs = 15000;
constexpr uint32_t kTransferStationWaitMs = 6000;
ConnectionAttempt g_wifi_attempt = ConnectionAttempt::Idle;
uint32_t g_wifi_attempt_id = 0;
uint32_t g_wifi_attempt_started = 0;
bool g_wifi_attempt_queued = false;
String g_pending_ssid, g_pending_password;

struct SavedWifi {
    char ssid[33];
    char password[65];
};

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
TransferStage g_transfer_stage = TransferStage::Waiting;
unsigned g_upload_success_count = 0;
unsigned g_upload_failure_count = 0;
String g_upload_report;
String g_upload_report_text;
String g_chunk_upload_id;
String g_cancelled_upload_id;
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
bool g_upload_cancelled = false;
uint32_t g_upload_poll_ms = 0;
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
    if (g_upload_file) fclose(g_upload_file);
    g_upload_file = nullptr;
    if (g_upload_temp[0]) remove(g_upload_temp);
    g_upload_temp[0] = 0;
    g_upload_active = false;
    g_upload_ok = false;
    snprintf(g_upload_message, sizeof(g_upload_message), "%s", message);
    g_transfer_stage = TransferStage::Failed;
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
        g_transfer_stage = TransferStage::Receiving;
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
        if (kind == UPLOAD_BOOK) reader_storage_invalidate_shelf_index();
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
        g_transfer_stage = TransferStage::Saved;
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
        if (g_upload_cancelled) {
            cleanup_current_upload();
            g_upload_request_active = false;
            return;
        }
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
    g_transfer_stage = TransferStage::Failed;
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
        if (g_upload_active) g_transfer_stage = TransferStage::Failed;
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
    const String id = g_server.arg("id");
    const UploadReceipt* receipt = find_upload_receipt(id);
    if (receipt) {
        send_chunk_json(200, receipt->total, true);
    } else if (id.length() && id == g_cancelled_upload_id) {
        snprintf(g_upload_message, sizeof(g_upload_message), "上传已取消");
        send_chunk_json(409, 0, false, "cancelled");
    } else if (id.length() && id == g_chunk_upload_id) {
        send_chunk_json(200, g_chunk_committed, g_chunk_completed);
    } else {
        send_chunk_json(404, 0, false, "missing");
    }
}

void acknowledge_chunk_upload() {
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
        if (id.length() && id == g_cancelled_upload_id) {
            chunk_upload_error(409, "cancelled", "上传已取消");
            return;
        }
        const String kind_header = g_server.header("X-Upload-Kind");
        const int length = g_server.clientContentLength();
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
                g_transfer_stage = TransferStage::Receiving;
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
        if (g_chunk_kind == UPLOAD_BOOK) reader_storage_invalidate_shelf_index();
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
        g_transfer_stage = TransferStage::Saved;
        Serial.printf("upload-chunk: complete bytes=%u total=%lums target=%s\n",
                      (unsigned)g_upload_bytes, (unsigned long)(millis() - g_upload_started_ms), g_upload_final);
    } else if (raw.status == RAW_ABORTED) {
        if (g_upload_cancelled && g_chunk_writing) {
            g_cancelled_upload_id = g_chunk_upload_id;
            cleanup_current_upload();
            return;
        }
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
        g_transfer_stage = TransferStage::Interrupted;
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

ScreenshotBrowser g_screenshot_browser("/sdcard/Screenshots");

void send_screenshot_list() {
    const bool books = !g_server.hasArg("book");
    const String book = books ? String() : g_server.arg("book");
    uint64_t cursor = 0;
    if (g_server.hasArg("cursor") &&
        (!parse_u64_text(g_server.arg("cursor").c_str(), &cursor) || !cursor || cursor > UINT32_MAX)) {
        g_server.send(400, "text/plain; charset=utf-8", "截图列表游标不合法");
        return;
    }
    utf8font_trim_glyph_cache();
    size_t buffer_size = 64 * 1024;
    char* buffer = static_cast<char*>(ps_malloc(buffer_size));
    if (!buffer) {
        buffer_size = 8 * 1024;
        buffer = static_cast<char*>(ps_malloc(buffer_size));
    }
    if (!buffer) {
        g_server.send(503, "text/plain; charset=utf-8", "截图列表内存不足，请稍后重试");
        return;
    }
    const auto error = g_screenshot_browser.begin(books ? nullptr : book.c_str(), cursor, millis(),
                                                 static_cast<time_t>(sysmode_rtc_timestamp()));
    if (error != ScreenshotBrowser::OK) {
        free(buffer);
        const int status = error == ScreenshotBrowser::INVALID ? 400 :
                           error == ScreenshotBrowser::EXPIRED ? 410 : 503;
        g_server.send(status, "text/plain; charset=utf-8",
                      status == 410 ? "列表已过期，请重新读取" : "截图目录读取失败");
        return;
    }
    power_note_activity();
    g_server.sendHeader("Cache-Control", "no-store");
    g_server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    g_server.send(200, "text/html; charset=utf-8", "");
    size_t buffered = 0;
    auto flush = [&]() {
        if (buffered && g_server.client().connected()) g_server.sendContent(buffer, buffered);
        buffered = 0;
        return g_server.client().connected() != 0;
    };
    const auto page = g_screenshot_browser.read(millis, [&](const char* name, time_t modified) {
        if (!g_server.client().connected()) return false;
        String line;
        if (books) {
            line = "<details class=book data-book='";
            line += html_escape(name);
            line += "'><summary>";
            line += name[0] ? html_escape(name) : String("未分类");
            line += "</summary><div class=shot-list></div></details>";
        } else {
            char date[16];
            screenshot_date_key(modified, date);
            line = "<a class=shot data-date='";
            line += date;
            line += "' href='/screenshot?name=";
            line += url_encode_component(name);
            if (book.length()) {
                line += "&amp;book=";
                line += url_encode_component(book.c_str());
            }
            line += "'>";
            line += html_escape(name);
            line += "</a>";
        }
        if (buffered + line.length() > buffer_size && !flush()) return false;
        if (line.length() > buffer_size) return false;
        memcpy(buffer + buffered, line.c_str(), line.length());
        buffered += line.length();
        return g_server.client().connected() != 0;
    }, [] { yield(); });
    flush();
    free(buffer);
    if (g_server.client().connected()) {
        String end = "<span class=shot-page data-next='";
        end += String(page.next);
        end += "' data-failed='";
        end += page.failed ? "1" : "0";
        end += "' data-scanning='";
        end += page.scanning ? "1" : "0";
        end += "'></span>";
        g_server.sendContent(end);
        g_server.sendContent("");
    }
    if (!g_server.client().connected()) g_screenshot_browser.cancel();
    power_note_activity();
}

void send_screenshot_download() {
    if (!g_server.hasArg("name") ||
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

void send_portal_page() {
    static const char page[] PROGMEM =
#include "local_portal_page.h"
    ;
    g_server.sendHeader("Cache-Control", "no-store");
    g_server.sendHeader("X-Content-Type-Options", "nosniff");
    g_server.send_P(200, PSTR("text/html; charset=utf-8"), page);
}

bool station_connected() {
    if (WiFi.status() != WL_CONNECTED) return false;
    const IPAddress ip = WiFi.localIP();
    return ip != IPAddress(0, 0, 0, 0);
}

uint8_t hotspot_channel() {
    uint8_t channel = 0;
    wifi_second_chan_t secondary;
    if (!g_server_ready || WiFi.getMode() == WIFI_STA ||
        esp_wifi_get_channel(&channel, &secondary) != ESP_OK) return 0;
    return channel;
}

int select_hotspot_channel() {
    // Prefer 20 MHz channels with no mutual overlap. Ties and scan failures
    // fall back to channel 6 so a failed scan doesn't prevent local transfer.
    constexpr int channels[] = {6, 11, 1};
    uint64_t scores[3] = {};
    const int count = WiFi.scanNetworks(false, true, false, 120);
    for (int i = 0; i < count; ++i) {
        const int channel = WiFi.channel(i);
        if (channel < 1 || channel > 14) continue;
        const int rssi = WiFi.RSSI(i);
        // Approximate received power by doubling the weight every 3 dB.
        const unsigned shift = rssi < -96 ? 0 : rssi > -30 ? 22 : (rssi + 96) / 3;
        for (int j = 0; j < 3; ++j) {
            const int distance = abs(channel - channels[j]);
            if (distance < 5) scores[j] += (uint64_t{1} << shift) * (5 - distance);
        }
    }
    WiFi.scanDelete();
    int best = 0;
    for (int j = 1; j < 3; ++j) {
        if (scores[j] < scores[best]) best = j;
    }
    Serial.printf("WiFi: hotspot scan results=%d selected_channel=%d\n", count, channels[best]);
    return channels[best];
}

bool start_wifi_portal_radio() {
    if (!WiFi.mode(WIFI_STA)) {
        g_wifi_start_error = true;
        return false;
    }
    g_wifi_enabled = true;
    if (!g_hotspot_only && station_connected()) return true;
    WiFi.disconnect(false, false);
    const int channel = select_hotspot_channel();
    // Stop STA auto-reconnect from moving the hotspot off the chosen channel.
    g_wifi_start_error = !WiFi.mode(WIFI_AP) ||
                         !WiFi.softAP("Terminator-V2", nullptr, channel);
    return !g_wifi_start_error;
}

SavedWifi saved_wifi() {
    SavedWifi credentials = {};
    if (!g_wifi_prefs_ready) return credentials;
    if (g_wifi_prefs.getBytesLength("wifi_v2") == sizeof(credentials) &&
        g_wifi_prefs.getBytes("wifi_v2", &credentials, sizeof(credentials)) == sizeof(credentials) &&
        credentials.ssid[32] == 0 && credentials.password[64] == 0) return credentials;
    snprintf(credentials.ssid, sizeof(credentials.ssid), "%s", g_wifi_prefs.getString("wifi_ssid", "").c_str());
    snprintf(credentials.password, sizeof(credentials.password), "%s", g_wifi_prefs.getString("wifi_pass", "").c_str());
    return credentials;
}

void submit_wifi_credentials() {
    String ssid = g_server.arg("ssid");
    ssid.trim();
    if (ssid.length() == 0 || ssid.length() > 32) {
        g_server.send(400, "text/html; charset=utf-8",
                      "<meta name=viewport content='width=device-width'>"
                      "Wi-Fi 名称须为 1 至 32 字节。<br><a href='/'>返回</a>");
        return;
    }
    const String password = g_server.arg("password");
    if (password.length() > 64) {
        g_server.send(400, "text/html; charset=utf-8",
                      "Wi-Fi 密码不能超过 64 字节。<br><a href='/'>返回</a>");
        return;
    }
    g_pending_ssid = ssid;
    g_pending_password = password;
    if (++g_wifi_attempt_id == 0) ++g_wifi_attempt_id;
    g_wifi_attempt = ConnectionAttempt::Connecting;
    g_wifi_attempt_queued = true;
    g_wifi_display_dirty = true;
    char location[32];
    snprintf(location, sizeof(location), "/wifi/status?id=%lu",
             static_cast<unsigned long>(g_wifi_attempt_id));
    g_server.sendHeader("Location", location);
    g_server.send(303, "text/plain", "");
}

void send_wifi_connection_status() {
    constexpr char content_type[] = "text/html; charset=utf-8";
    g_server.sendHeader("Cache-Control", "no-store");
    if (g_wifi_attempt == ConnectionAttempt::Idle ||
        g_server.arg("id") != String(g_wifi_attempt_id)) {
        g_server.send(404, content_type, "配网请求已结束。<br><a href='/'>返回</a>");
    } else if (g_wifi_attempt == ConnectionAttempt::Connecting) {
        g_server.send(202, content_type,
                      "<meta charset=utf-8><meta name=viewport content='width=device-width'>"
                      "<meta http-equiv=refresh content='1'><h2>正在连接 Wi-Fi…</h2>"
                      "<a href='/'>返回</a>");
    } else if (g_wifi_attempt == ConnectionAttempt::Connected) {
        g_server.send(200, content_type,
                      "<meta name=viewport content='width=device-width'><h2>连接成功</h2>"
                      "Wi-Fi 已连接。<br><a href='/'>返回</a>");
    } else if (g_wifi_attempt == ConnectionAttempt::SaveFailed) {
        g_server.send(503, content_type, "Wi-Fi 已连接，但保存失败。<br><a href='/'>返回</a>");
    } else {
        g_server.send(408, content_type,
                      "<meta name=viewport content='width=device-width'><h2>连接超时</h2>"
                      "请检查 Wi-Fi 名称和密码后重试。<br><a href='/'>返回</a>");
    }
}

void poll_wifi_connection() {
    if (g_wifi_attempt != ConnectionAttempt::Connecting) return;
    if (g_wifi_attempt_queued) {
        // Apply credentials after the response has been sent and the cloud
        // lease has released the current station connection.
        if (g_cloud_wifi_lease) return;
        g_wifi_attempt_queued = false;
        if (WiFi.getMode() == WIFI_AP && !WiFi.mode(WIFI_AP_STA)) {
            g_wifi_attempt = ConnectionAttempt::TimedOut;
            g_pending_ssid = g_pending_password = "";
            g_wifi_display_dirty = true;
            return;
        }
        WiFi.begin(g_pending_ssid.c_str(), g_pending_password.c_str());
        g_wifi_attempt_started = millis();
        return;
    }
    if (station_connected() && WiFi.SSID() == g_pending_ssid) {
        SavedWifi credentials = {};
        snprintf(credentials.ssid, sizeof(credentials.ssid), "%s", g_pending_ssid.c_str());
        snprintf(credentials.password, sizeof(credentials.password), "%s", g_pending_password.c_str());
        const bool saved = g_wifi_prefs_ready &&
            g_wifi_prefs.putBytes("wifi_v2", &credentials, sizeof(credentials)) == sizeof(credentials);
        if (saved) g_transfer_has_saved_wifi = true;
        g_wifi_attempt = saved ? ConnectionAttempt::Connected : ConnectionAttempt::SaveFailed;
    } else if (uint32_t(millis() - g_wifi_attempt_started) >= kWifiConnectTimeoutMs) {
        WiFi.disconnect(false, false);
        g_wifi_attempt = ConnectionAttempt::TimedOut;
    } else return;
    g_pending_ssid = g_pending_password = "";
    g_wifi_display_dirty = true;
}

size_t request_body_limit(const String& uri, bool multipart) {
    if (multipart)
        return uri == "/upload/book" || uri == "/upload/image" ? INT32_MAX : 0;
    if (uri == "/upload/chunk") return kUploadMaxChunk;
    if (uri == "/upload/ack") return 128;
    if (uri == "/save") return 512;
    return local_portal_body_limit(uri);
}

bool poll_upload(const String& uri) {
    const uint32_t now = millis();
    if (uint32_t(now - g_upload_poll_ms) < 20) return true;
    g_upload_poll_ms = now;
    if (uri != "/upload/book" && uri != "/upload/image" &&
        uri != "/upload/chunk" && uri != "/portal/image") return true;
    sysmode_alarm_poll();
    sysmode_alarm_update_footer();
    if (t2_btnReadAll() & BTN_BACK) return true;
    g_upload_cancelled = true;
    g_transfer_stage = TransferStage::Cancelled;
    return false;
}

void register_routes() {
    g_server.setBodyLimit(request_body_limit);
    g_server.setUploadPoll(poll_upload);
    const char* upload_headers[] = {
        "X-Upload-Id", "X-Upload-Kind", "X-Upload-Name",
        "X-Upload-Folder", "X-Upload-Offset", "X-Upload-Total", "X-Reader-Portal", "Content-Type"
    };
    g_server.collectHeaders(upload_headers,
                            sizeof(upload_headers) / sizeof(upload_headers[0]));
    g_server.on("/", HTTP_GET, send_portal_page);
    g_server.on("/save", HTTP_POST, [] {
        if (g_server.header("X-Reader-Portal") != "1") {
            g_server.send(403, "text/plain", "");
            return;
        }
        submit_wifi_credentials();
    });
    g_server.on("/wifi/status", HTTP_GET, send_wifi_connection_status);
    register_local_portal_routes(g_server);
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
}

void finish_portal_start() {
    g_transfer_waiting_for_station = false;
    g_wifi_display_dirty = true;
    if (!start_wifi_portal_radio()) return;
    if (!g_routes_ready) {
        register_routes();
        g_routes_ready = true;
    }
    g_server.begin();
    g_server_ready = true;
    g_last_connected = station_connected();
    g_last_hotspot_channel = hotspot_channel();
    g_wifi_debug_pending = true;
    g_wifi_debug_started = millis();
}

void start_portal() {
    g_wifi_start_error = false;
    if (g_cloud_wifi_lease) { g_wifi_config_pending = true; return; }
    g_wifi_config_pending = false;
    if (g_server_ready) return;
    ++g_wifi_entry_count;
    if (g_wifi_driver_stopped) {
        const esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            Serial.printf("settings: WiFi radio restart failed=%d\n", (int)err);
            g_wifi_start_error = true;
            return;
        }
        g_wifi_driver_stopped = false;
    }
    const auto credentials = saved_wifi();
    if (!g_hotspot_only && credentials.ssid[0] && !station_connected()) {
        if (!WiFi.mode(WIFI_STA)) {
            g_wifi_start_error = true;
            return;
        }
        g_wifi_enabled = true;
        WiFi.begin(credentials.ssid, credentials.password);
        g_transfer_waiting_for_station = true;
        g_transfer_station_started = millis();
        return;
    }
    finish_portal_start();
}

void start_saved_station() {
    if (g_wifi_enabled && (g_wifi_ui || WiFi.getMode() != WIFI_AP)) return;
    if (g_wifi_driver_stopped) {
        const esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            Serial.printf("network: WiFi radio restart failed=%d\n", (int)err);
            return;
        }
        g_wifi_driver_stopped = false;
    }
    if (!WiFi.mode(WIFI_STA)) return;
    const auto credentials = saved_wifi();
    if (credentials.ssid[0]) WiFi.begin(credentials.ssid, credentials.password);
    g_wifi_enabled = true;
    g_last_connected = station_connected();
    g_wifi_display_dirty = false;
    const IPAddress sta_ip = WiFi.localIP();
    Serial.printf(
        "NETWORK DEBUG status=%d connected=%d sta_ip=%s saved_ssid=%s\n",
        (int)WiFi.status(), g_last_connected ? 1 : 0,
        sta_ip.toString().c_str(), credentials.ssid);
}

void stop_portal() {
    g_wifi_config_pending = false;
    g_transfer_waiting_for_station = false;
    g_wifi_start_error = false;
    g_screenshot_browser.clear();
    g_wifi_attempt = ConnectionAttempt::Idle;
    g_pending_ssid = g_pending_password = "";
    g_wifi_attempt_queued = false;
    g_wifi_debug_pending = false;
    reset_upload_state();
    g_transfer_stage = TransferStage::Waiting;
    for (auto& receipt : g_upload_receipts) receipt.clear();
    g_cancelled_upload_id = "";
    g_multipart_busy = false;
    if (g_server_ready) {
        g_server.stop();
        g_server_ready = false;
    }
}

void stop_radio() {
    if (!g_wifi_enabled) return;
    // Stop the radio but keep Arduino's low-level netif objects allocated.
    // Full deinit/reinit on this core can leave duplicate callbacks and fail
    // with "netstack cb reg failed" on the next entry.
    if (WiFi.getMode() == WIFI_AP) {
        // Disabling the sole AP interface through Arduino would deinit Wi-Fi.
        WiFi.mode(WIFI_STA);
    } else {
        WiFi.disconnect(false, false);
        WiFi.softAPdisconnect(true);
    }
    const esp_err_t stop_err = esp_wifi_stop();
    g_wifi_driver_stopped = stop_err == ESP_OK;
    if (!g_wifi_driver_stopped)
        Serial.printf("settings: WiFi radio stop failed=%d\n", (int)stop_err);
    g_wifi_enabled = false;
}

}  // namespace

void init() {
    if (g_wifi_prefs_ready) return;
    WiFi.persistent(false);
    g_wifi_prefs_ready = g_wifi_prefs.begin("reader", false);
    if (sysmode_rtc_needs_sync() && saved_wifi().ssid[0]) {
        g_clock_wifi_lease = true;
        g_clock_wifi_started = millis();
        start_saved_station();
    }
}

void open_portal(bool hotspot_only) {
    g_hotspot_only = hotspot_only;
    g_transfer_has_saved_wifi = saved_wifi().ssid[0] != 0;
    g_wifi_ui = true;
    start_portal();
}

void open_station() {
    g_wifi_ui = true;
    start_saved_station();
}

void close_ui() {
    if (!g_wifi_ui) return;
    g_wifi_ui = false;
    stop_portal();
    if (!g_cloud_wifi_lease && !g_clock_wifi_lease) stop_radio();
    else start_saved_station();
}

void acquire_cloud_wifi() {
    g_cloud_wifi_lease = true;
    start_saved_station();
}

bool can_use_saved_station() {
    return station_connected() || ((!g_wifi_ui || !g_hotspot_only) && saved_wifi().ssid[0]);
}

void release_cloud_wifi() {
    g_cloud_wifi_lease = false;
    if (!g_wifi_ui && !g_clock_wifi_lease) stop_radio();
}

Status status() {
    const bool connected = g_wifi_enabled && station_connected();
    Status result{g_wifi_enabled, g_server_ready, g_wifi_config_pending,
                  g_wifi_start_error, connected, g_transfer_stage, g_wifi_attempt, {}, {},
                  hotspot_channel(), g_transfer_has_saved_wifi, g_transfer_waiting_for_station};
    if (connected) {
        snprintf(result.station_ip, sizeof(result.station_ip), "%s", WiFi.localIP().toString().c_str());
        snprintf(result.ssid, sizeof(result.ssid), "%s", WiFi.SSID().c_str());
    }
    return result;
}

bool poll() {
    if (g_clock_wifi_lease && (!sysmode_rtc_needs_sync() ||
        uint32_t(millis() - g_clock_wifi_started) >= 35000)) {
        g_clock_wifi_lease = false;
        if (!g_wifi_ui && !g_cloud_wifi_lease) stop_radio();
    }
    const TransferStage previous_stage = g_transfer_stage;
    g_screenshot_browser.expire(millis());
    if (g_wifi_config_pending && !g_cloud_wifi_lease) {
        start_portal();
        g_wifi_display_dirty = true;
    }
    if (g_transfer_waiting_for_station && !g_cloud_wifi_lease &&
        (station_connected() || uint32_t(millis() - g_transfer_station_started) >= kTransferStationWaitMs))
        finish_portal_start();
    if (g_server_ready && WiFi.getMode() == WIFI_STA &&
        g_wifi_attempt != ConnectionAttempt::Connecting && !station_connected() && !g_cloud_wifi_lease) {
        // Keep the upload session when changing interfaces after a router drops out.
        if (!start_wifi_portal_radio()) {
            g_server.stop();
            g_server_ready = false;
        }
        g_wifi_display_dirty = true;
    }
    expire_chunk_upload();
    if (g_wifi_enabled) power_note_activity();
    if (g_server_ready) {
        g_upload_cancelled = false;
        g_upload_poll_ms = millis() - 20;
        g_server.handleClient();
        poll_wifi_connection();
    }
    const bool immediate = g_wifi_display_dirty || previous_stage != g_transfer_stage;
    const uint32_t now = millis();
    if (!immediate && (!g_wifi_enabled || uint32_t(now - g_last_wifi_poll) < 1000)) return false;
    g_last_wifi_poll = now;
    const bool connected = g_wifi_enabled && station_connected();
    if (g_wifi_debug_pending &&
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
    const uint8_t channel = hotspot_channel();
    const bool changed = immediate || connected != g_last_connected || channel != g_last_hotspot_channel;
    g_last_connected = connected;
    g_last_hotspot_channel = channel;
    g_wifi_display_dirty = false;
    return changed;
}

}  // namespace local_network
