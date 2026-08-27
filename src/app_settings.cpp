#include "app_settings.h"

#include "FastEPD.h"
#include "btn.h"
#include "img.h"
#include "power.h"
#include "sysmode.h"
#include "utf8font.h"
#include "ui_layout.h"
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

namespace {

enum View : uint8_t {
    VIEW_ROOT,
    VIEW_NETWORK_TRANSFER,
    VIEW_SYSTEM,
    VIEW_WIFI,
    VIEW_READER,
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
bool g_last_connected = false;
bool g_wifi_display_dirty = false;
uint32_t g_last_wifi_poll = 0;
uint32_t g_wifi_entry_count = 0;
int g_x = 0, g_y = 0, g_right = 0, g_line_h = 100;
UiLayout g_ui = {2070};
int g_select = 0, g_previous = 0, g_page = 0;
int g_parent_select = 0;
View g_view = VIEW_ROOT;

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
bool g_wifi_debug_pending = false;
uint32_t g_wifi_debug_started = 0;

enum UploadKind : uint8_t { UPLOAD_IMAGE, UPLOAD_BOOK };
FILE* g_upload_file = nullptr;
bool g_upload_active = false;
bool g_upload_ok = false;
char g_upload_temp[640] = {};
char g_upload_final[640] = {};
char g_upload_message[192] = {};
size_t g_upload_bytes = 0;
bool g_upload_request_active = false;
bool g_upload_failure_counted = false;
unsigned g_upload_success_count = 0;
unsigned g_upload_failure_count = 0;
String g_upload_report;
String g_upload_report_text;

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
    if (!g_upload_failure_counted) {
        ++g_upload_failure_count;
        append_upload_report(false, filename, message);
        g_upload_failure_counted = true;
    }
}

void handle_upload_stream(UploadKind kind) {
    HTTPUpload& upload = g_server.upload();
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
        const char* folder = kind == UPLOAD_IMAGE
            ? "/sdcard/img" : "/sdcard/Books/Inbox";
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
        g_upload_active = true;
        g_upload_bytes = 0;
        Serial.printf("upload: start kind=%s target=%s\n",
                      kind == UPLOAD_IMAGE ? "image" : "book",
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
        power_note_activity();
    } else if (upload.status == UPLOAD_FILE_END) {
        if (!g_upload_active || !g_upload_file) return;
        const bool closed = fflush(g_upload_file) == 0;
        fclose(g_upload_file);
        g_upload_file = nullptr;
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
        Serial.printf("upload: complete bytes=%u target=%s\n",
                      (unsigned)g_upload_bytes, g_upload_final);
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        const char* base = strrchr(g_upload_final, '/');
        upload_fail("上传已中断", base ? base + 1 : nullptr);
    }
}

void send_upload_result() {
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
        ".status{margin-top:16px}progress{width:100%;height:18px}.result{white-space:pre-wrap;margin-top:10px}"
        "@media(max-width:640px){.grid{grid-template-columns:1fr}body{padding-top:16px}}</style></head><body>"
        "<h1>Terminator-V2</h1><div class=sub>本地网络传输 · 数据不会上传到云端</div><div class=grid>"
        "<section class=card><h2>图片 → 图库</h2><form method=post action='/upload/image' enctype='multipart/form-data'>"
        "<input type=file name=file accept='.jpg,.jpeg,.png,image/jpeg,image/png' multiple required>"
        "<button type=submit>上传所选图片</button></form><small>可从相册或文件中多选；仅 JPG、JPEG、PNG</small></section>"
        "<section class=card><h2>书籍 → 待看</h2><form method=post action='/upload/book' enctype='multipart/form-data'>"
        "<input type=file name=file accept='.txt,.epub,text/plain,application/epub+zip' multiple required>"
        "<button type=submit>上传所选书籍</button></form><small>可多选；仅 TXT、EPUB</small></section></div>"
        "<section class=status><b id=state>等待选择文件</b><progress id=progress max=100 value=0></progress>"
        "<div id=result class=result></div></section><p class=sub>可连接 Terminator-V2 热点访问 192.168.4.1，"
        "或在同一 Wi-Fi 下使用阅读器屏幕显示的网址。</p><p id=t class=sub>正在同步手机时间……</p>"
        "<script>const state=document.getElementById('state'),bar=document.getElementById('progress'),"
        "result=document.getElementById('result');document.querySelectorAll('form').forEach(f=>f.addEventListener('submit',e=>{"
        "e.preventDefault();const input=f.querySelector('input[type=file]');if(!input.files.length)return;"
        "const button=f.querySelector('button');button.disabled=true;bar.value=0;result.textContent='';"
        "state.textContent='正在上传 '+input.files.length+' 个文件…';const xhr=new XMLHttpRequest();"
        "xhr.open('POST',f.action+'?ajax=1');xhr.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded*100/e.total);"
        "bar.value=p;state.textContent='正在上传：'+p+'%';}};xhr.onload=()=>{button.disabled=false;bar.value=100;"
        "const ok=xhr.status>=200&&xhr.status<300;state.textContent=ok?'上传成功':'上传完成，部分或全部失败';"
        "result.textContent=xhr.responseText;alert(xhr.responseText);if(ok)f.reset();};xhr.onerror=()=>{button.disabled=false;"
        "state.textContent='上传失败';result.textContent='网络连接中断，请重试';alert('上传失败：网络连接中断');};"
        "xhr.send(new FormData(f));}));let d=new Date();fetch('/time?y='+d.getFullYear()+'&mo='+(d.getMonth()+1)"
        "+'&d='+d.getDate()+'&h='+d.getHours()+'&mi='+d.getMinutes()+'&s='+d.getSeconds()).then(r=>r.text())"
        ".then(x=>document.getElementById('t').textContent=x).catch(()=>document.getElementById('t').textContent='时间同步失败');"
        "</script></body></html>");
}

bool station_connected() {
    if (WiFi.status() != WL_CONNECTED) return false;
    const IPAddress ip = WiFi.localIP();
    return ip != IPAddress(0, 0, 0, 0);
}

const char* title() {
    switch (g_view) {
        case VIEW_ROOT: return "设置";
        case VIEW_NETWORK_TRANSFER: return "网络传输";
        case VIEW_SYSTEM: return "系统设置";
        case VIEW_WIFI: return "联网";
        case VIEW_READER: return "阅读器设置";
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
        case VIEW_ROOT: return 7;
        case VIEW_NETWORK_TRANSFER: return 1;
        case VIEW_SYSTEM: return 3;
        case VIEW_WIFI: return 1;
        case VIEW_READER: return 4;
        case VIEW_FOOTER_RIGHT: return 3;
        case VIEW_FOOTER_CENTER: return 4;
        case VIEW_FONT: return 3;
        case VIEW_GALLERY: return 7;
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
                "返回", "系统设置", "阅读器", "图库", "文件夹", "其他", "调试"
            };
            return v[index];
        }
        case VIEW_NETWORK_TRANSFER:
            return "返回";
        case VIEW_SYSTEM:
            if (index == 0) return "返回";
            if (index == 1) return "联网";
            if (index == 2) {
                snprintf(out, out_size, "自动省电（非调试建议开启）  [%s]",
                         power_auto_sleep_enabled() ? "开" : "关");
                return out;
            }
        case VIEW_WIFI:
            return "返回";
        case VIEW_READER: {
            static const char* const v[] = {"返回", "下方显示 / 右下角", "下方显示 / 中间", "字体"};
            return v[index];
        }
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

int rows_per_page() {
    int rows = (g_disp->height() - g_y - 4 * g_line_h) / g_line_h;
    return max(1, rows);
}

int row_y(int item) {
    return g_y + g_line_h + g_line_h / 2 +
           (item - g_page * rows_per_page()) * g_line_h;
}
int bar_w() { return g_line_h * 6 / 10; }
int bar_x() { return g_x - bar_w() - g_ui.px(12); }
bool choice_panel() {
    return g_view == VIEW_FOOTER_RIGHT || g_view == VIEW_FOOTER_CENTER ||
           g_view == VIEW_FONT || g_view == VIEW_GALLERY_TYPE ||
           g_view == VIEW_GALLERY_GRAY || g_view == VIEW_GALLERY_SIZE;
}
View choice_parent() {
    return (g_view == VIEW_GALLERY_TYPE || g_view == VIEW_GALLERY_GRAY ||
            g_view == VIEW_GALLERY_SIZE)
        ? VIEW_GALLERY : VIEW_READER;
}
int panel_x() { return g_x + g_ui.px(1250); }
int panel_top() { return row_y(g_parent_select); }
int selection_bar_x() {
    return choice_panel() ? panel_x() - bar_w() - g_ui.px(12) : bar_x();
}
int selection_y(int item) {
    return choice_panel() ? panel_top() + item * g_line_h : row_y(item);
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
    int start, end;
    const int rot = g_disp->getRotation();
    if (rot == 90 || rot == 270) {
        start = g_disp->width() - x - width - 1;
        end = g_disp->width() - x;
    } else {
        start = g_y;
        end = g_disp->height() - 1;
    }
    g_disp->partialUpdate(false, max(0, start), max(start, end));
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

void render() {
    const int w = g_disp->width(), h = g_disp->height();
    uint8_t* buf = g_disp->currentBuffer();
    const View active_view = g_view;
    const bool panel = choice_panel();
    if (panel) g_view = choice_parent();
    utf8font_drawSingleLine_buf(title(), g_x, g_y, g_right, g_line_h,
                                buf, w, h);
    const int rows = rows_per_page();
    const int first = g_page * rows;
    const int end = min(item_count(), first + rows);
    char line[160];
    for (int i = first; i < end; ++i) {
        const char* text = item_text(i, line, sizeof(line));
        utf8font_drawSingleLine_buf(text, g_x, row_y(i), g_right,
                                    g_line_h, buf, w, h);
    }
    if (panel) {
        g_view = active_view;
        const int count = item_count();
        // A short rule visually attaches the parent item to its choices,
        // matching the bookmark side-panel interaction.
        const int connector_y = panel_top() + g_line_h * 2 / 5;
        const int connector_x = g_x + g_ui.px(850);
        g_disp->fillRect(connector_x, connector_y,
                         panel_x() - connector_x - g_ui.px(15),
                         max(2, g_ui.px(4)), BBEP_BLACK);
        for (int i = 0; i < count; ++i) {
            const char* text = item_text(i, line, sizeof(line));
            utf8font_drawSingleLine_buf(text, panel_x(),
                                        panel_top() + i * g_line_h,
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
        utf8font_drawSingleLine_buf(connected_wifi, info_x,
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
        const int left_x = g_x;
        const int center_x = w / 2 + g_ui.px(80);
        const int col_right = w / 2 - g_ui.px(40);
        const int info_y = row_y(0) + 2 * g_line_h;
        const bool connected = station_connected();
        char line[192];
        utf8font_drawSingleLine_buf("路由器WIFI", left_x, info_y,
                                    col_right, g_line_h, buf, w, h);
        snprintf(line, sizeof(line), "状态：%s",
                 connected ? "已连接" : "未连接");
        utf8font_drawSingleLine_buf(line, left_x, info_y + g_line_h,
                                    col_right,
                                    g_line_h, buf, w, h);
        const String ssid = connected ? WiFi.SSID() : String();
        snprintf(line, sizeof(line), "名称：%s",
                 ssid.length() ? ssid.c_str() : "--");
        utf8font_drawSingleLine_buf(line, left_x, info_y + 2 * g_line_h,
                                    col_right, g_line_h, buf, w, h);
        const IPAddress ip = connected ? WiFi.localIP()
                                       : IPAddress(0, 0, 0, 0);
        snprintf(line, sizeof(line), "http://%s",
                 ip.toString().c_str());
        utf8font_drawSentance_buf(line, left_x, info_y + 3 * g_line_h,
                                  col_right, g_line_h, buf, w, h);
        if (connected) {
            char url[40];
            snprintf(url, sizeof(url), "http://%s", ip.toString().c_str());
            draw_qr_text(url, left_x + g_ui.px(170),
                         info_y + 6 * g_line_h, max(7, g_ui.px(10)));
        } else {
            utf8font_drawSingleLine_buf("连接后显示二维码", left_x,
                                        info_y + 6 * g_line_h, col_right,
                                        g_line_h, buf, w, h);
        }

        utf8font_drawSingleLine_buf("设备热点WIFI", center_x, info_y,
                                    g_right, g_line_h, buf, w, h);
        utf8font_drawSingleLine_buf("状态：已开启", center_x,
                                    info_y + g_line_h, g_right,
                                    g_line_h, buf, w, h);
        utf8font_drawSingleLine_buf("名称：Terminator-V2", center_x,
                                    info_y + 2 * g_line_h, g_right,
                                    g_line_h, buf, w, h);
        utf8font_drawSentance_buf("http://192.168.4.1", center_x,
                                  info_y + 3 * g_line_h, g_right,
                                  g_line_h, buf, w, h);
        draw_qr_text("http://192.168.4.1", center_x + g_ui.px(170),
                     info_y + 6 * g_line_h, max(7, g_ui.px(10)));

        const int rule_x = w / 2;
        g_disp->fillRect(rule_x, info_y, max(2, g_ui.px(3)),
                         min(h - info_y - 2 * g_line_h,
                             g_ui.px(1100)), BBEP_BLACK);
        utf8font_drawSingleLine_buf("图片→图库　书籍→普通书架/待看",
                                    left_x, info_y + 10 * g_line_h,
                                    g_right, g_line_h, buf, w, h);
    }
    if (g_view == VIEW_FOLDER || g_view == VIEW_MISC) {
        utf8font_drawSingleLine_buf("暂无设置", g_x + g_ui.px(700), g_y + g_line_h,
                                    g_right, g_line_h, buf, w, h);
    }
    if (g_view == VIEW_GALLERY ||
        (panel && active_view == VIEW_GALLERY_TYPE)) {
        utf8font_drawSingleLine_buf("当前图库目录：/img", g_x + g_ui.px(700),
                                    g_y + g_line_h, g_right, g_line_h,
                                    buf, w, h);
    }
    if (active_view == VIEW_FONT) {
        utf8font_drawSingleLine_buf("下次打开书籍时生效并按需重建索引",
                                    g_x, h - 2 * g_line_h, g_right,
                                    g_line_h, buf, w, h);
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
    g_disp->clearWhite(true);
    g_disp->setMode(BB_MODE_1BPP);
    render();
    draw_bar(g_select, BBEP_BLACK);
    g_previous = g_select;
    g_disp->fullUpdate(false, false);
    g_disp->backupPlane();
    t2_btn_capture_end();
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
    g_disp->fillRect(g_x, g_y + g_line_h, g_right - g_x,
                     g_disp->height() - g_y - g_line_h, BBEP_WHITE);
    render();
    draw_bar(g_select, BBEP_BLACK);
    partial_logical_x(g_x, g_right - g_x);
    t2_btn_capture_end();
}

void set_view(View view) {
    g_view = view;
    g_select = g_previous = 0;
    g_page = 0;
    refresh_full();
}

void open_choice_panel(View view, int selected) {
    g_parent_select = g_select;
    g_view = view;
    g_select = g_previous = max(0, min(item_count() - 1, selected));
    g_page = 0;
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
    const int left = g_x + g_ui.px(850);
    t2_btn_capture_begin();
    g_disp->setMode(BB_MODE_1BPP);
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

void start_saved_station() {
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
    reset_upload_state();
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
        case VIEW_NETWORK_TRANSFER: return VIEW_ROOT;
        case VIEW_SYSTEM: return VIEW_ROOT;
        case VIEW_WIFI: return VIEW_SYSTEM;
        case VIEW_READER: return VIEW_ROOT;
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

void app_settings_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_disp = &disp; g_x = x; g_y = y; g_right = max_w; g_line_h = line_h;
    g_ui = ui_layout(disp.width(), disp.height());
    g_prefs_ready = g_prefs.begin("reader", false);
    if (g_prefs_ready) {
        g_footer_right = (ReaderFooterRightMode)min(2, (int)g_prefs.getUChar("foot_right", 0));
        g_footer_center = (ReaderFooterCenterMode)min(3, (int)g_prefs.getUChar("foot_center", 0));
        g_font_pair = min(2, (int)g_prefs.getUChar("font_pair", 0));
        g_gallery_type = min(2, (int)g_prefs.getUChar("gallery_type", 0));
        g_gallery_show_filename = g_prefs.getBool("gallery_name", false);
        g_gallery_linear_gray = g_prefs.getBool("gallery_linear", true);
        g_gallery_fullscreen = g_prefs.getBool("gallery_full", true);
        g_gallery_fs_dither = g_prefs.getBool("gallery_fs", true);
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
}

void app_settings_open() { set_view(VIEW_ROOT); }
void app_network_transfer_open() {
    g_view = VIEW_NETWORK_TRANSFER;
    g_select = g_previous = g_page = 0;
    g_wifi_enabled = true;
    start_wifi();
    refresh_full();
}
void app_settings_close() {
    if (g_server_ready || g_wifi_enabled) stop_wifi();
    g_view = VIEW_ROOT; g_select = g_previous = g_page = 0;
}

void app_settings_move_selection(int delta) {
    const int count = item_count();
    if (!delta || count <= 1) return;
    const int old_page = g_page;
    g_previous = g_select;
    g_select = (g_select + delta) % count;
    if (g_select < 0) g_select += count;
    g_page = g_select / rows_per_page();
    if (g_page != old_page) refresh_full(); else refresh_selection();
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
    if (g_view == VIEW_ROOT) return true;
    if (g_view == VIEW_NETWORK_TRANSFER) {
        stop_wifi();
        return true;
    }
    if (choice_panel()) {
        close_choice_panel();
        return false;
    }
    if (g_view == VIEW_WIFI) stop_wifi();
    set_view(parent_view());
    return false;
}

bool app_settings_enter() {
    switch (g_view) {
        case VIEW_NETWORK_TRANSFER:
            stop_wifi();
            return true;
        case VIEW_ROOT:
            if (g_select == 0) return true;
            if (g_select == 1) set_view(VIEW_SYSTEM);
            else if (g_select == 2) set_view(VIEW_READER);
            else if (g_select == 3) set_view(VIEW_GALLERY);
            else if (g_select == 4) set_view(VIEW_FOLDER);
            else if (g_select == 5) set_view(VIEW_MISC);
            else set_view(VIEW_DEBUG);
            break;
        case VIEW_SYSTEM:
            if (g_select == 0) set_view(VIEW_ROOT);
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
            if (g_select == 0) set_view(VIEW_ROOT);
            else if (g_select == 1)
                open_choice_panel(VIEW_FOOTER_RIGHT, (int)g_footer_right);
            else if (g_select == 2)
                open_choice_panel(VIEW_FOOTER_CENTER, (int)g_footer_center);
            else open_choice_panel(VIEW_FONT, g_font_pair);
            break;
        case VIEW_FOOTER_RIGHT:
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
            if (g_select == 0) set_view(VIEW_ROOT);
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
            } else {
                img_clear_all_gallery_caches();
                refresh_item_line(6);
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
    if (g_wifi_enabled) power_note_activity();
    if (g_server_ready) {
        // The configuration portal must remain reachable while a phone is
        // entering credentials. Wi-Fi is an explicit awake state; normal
        // automatic sleep resumes as soon as the switch is turned off.
        power_note_activity();
        g_server.handleClient();
    }
    if (!g_disp || !g_wifi_enabled ||
        (g_view != VIEW_WIFI && g_view != VIEW_NETWORK_TRANSFER)) return;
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
        refresh_wifi_area();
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
