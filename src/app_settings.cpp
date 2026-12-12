#include "reader_cover_log.h"
#include "boot_cover.h"
#include "app_settings.h"
#include "app_reader.h"
#include "app_reader_txt.h"

#include "FastEPD.h"
#include "btn.h"
#include "img.h"
#include "loading_ui.h"
#include "power.h"
#include "sleep_timeout.h"
#include "page_screenshot.h"
#include "local_network.h"
#include "reader_storage.h"
#include "reader_cloud.h"
#include "reader_document.h"
#include "reader_alarm.h"
#include "reader_weather.h"
#include "network_time.h"
#include "reader_cloud_protocol.h"
#include "sysmode.h"
#include "utf8font.h"
#include "ui_layout.h"
#include "ui_text.h"
#include <Arduino.h>
#include <Preferences.h>
#include <qrcode.h>
#include <SD_MMC.h>
#include <stdio.h>
#include <string.h>

namespace {

enum View : uint8_t {
    VIEW_ROOT,
    VIEW_NETWORK_TRANSFER,
    VIEW_SYSTEM,
    VIEW_READER,
    VIEW_READING_STATS,
    VIEW_READING_DETAIL,
    VIEW_FOOTER_RIGHT,
    VIEW_FOOTER_CENTER,
    VIEW_FOOTER_CENTER_FORMAT,
    VIEW_FOOTER_BATTERY,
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
    VIEW_SLEEP_TIMEOUT,
    VIEW_NETWORK,
    VIEW_DEVICE_CLOUD,
    VIEW_TIMING,
    VIEW_COVER_SYNC,
    VIEW_COVER_IMAGES,
    VIEW_SCHEDULE,
    VIEW_STORAGE,
    VIEW_CARD_RESET,
    VIEW_SYNC_FULL_CONFIRM,
    VIEW_SYNC_DOWNLOAD_CONFIRM,
    VIEW_SYNC_CONFLICT,
    VIEW_NETWORK_LOG,
    VIEW_RECENT_SYNC,
    VIEW_SYNC_REPORT,
    VIEW_BOOK_SYNC_LIST,
    VIEW_BOOK_SYNC_DETAIL,
    VIEW_SYNC_ADVANCED,
    VIEW_ALARM_PREVIEW,
    VIEW_DEBUG_THIN_LINES,
};

bool g_cover_alarm=false;
CoverPurpose g_cover_preview = CoverPurpose::Alarm;
int g_cover_preview_parent_row = 4;
bool g_has_uploads=false;
int g_network_job=0,g_compare_index=0;
ReaderBookSnapshot* g_compare_books=nullptr;
size_t g_compare_count=0;
FASTEPD* g_disp = nullptr;
Preferences g_prefs;
bool g_prefs_ready = false;
bool g_transfer_prefer_hotspot = false;
ReaderCoverLog g_portal_log;
local_network::Status g_portal_previous = {};
int g_x = 0, g_y = 0, g_right = 0, g_line_h = 100;
UiLayout g_ui = {2070};
int g_select = 0, g_previous = 0, g_page = 0;
int g_parent_select = 0;
View g_view = VIEW_ROOT;
bool g_track_sync_result = false;
char g_last_sync_status[160] = {};
bool g_direct_section = false;
int g_reader_cleanup_confirm = -1;
int g_reader_cleanup_result = -1;
bool g_reader_cleanup_result_ok = false;

bool g_daily_stats_enabled = true;
bool g_hide_short_records = true;
bool g_sync_enabled = true;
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
ReaderFooterCenterMode g_footer_center = READER_FOOTER_CENTER_BOOK_PAGES;
constexpr const char* FOOTER_CENTER_LABELS[] = {"章节/书本", "章节", "书本"};
constexpr const char* FOOTER_CENTER_FORMAT_LABELS[] = {"绝对页数", "百分比"};
constexpr const char* FOOTER_BATTERY_LABELS[] = {"百分比", "电压"};
bool g_footer_center_percent = false;
bool g_footer_battery_voltage = false;
uint8_t g_font_pair = 0;
bool g_reader_table_enhancement = true;
uint8_t g_gallery_type = 0;
bool g_gallery_show_filename = false;
// The calibrated OC1 LUT no longer needs the old shadow-lifting workaround.
// Keep nonlinear mapping selectable for compatibility, but default images to
// their original continuous 8-bit gray curve.
bool g_gallery_linear_gray = true;
bool g_gallery_fullscreen = true;
bool g_gallery_fs_dither = true;
bool g_gallery_update_thumbnail_on_edit = false;
const char* title() {
    switch (g_view) {
        case VIEW_ACCOUNT: return "账号";
        case VIEW_UNBIND: return "取消绑定？";
        case VIEW_PRIVACY: return "阅读记录";
        case VIEW_SYNC: return "阅读同步选项";
        case VIEW_SYNC_ADVANCED: return "高级同步";
        case VIEW_DEVICE_CLOUD:return "开机与待机";
        case VIEW_NETWORK: return g_direct_section ? "传书与同步" : "同步";
        case VIEW_COVER_IMAGES:return g_cover_alarm?"闹钟图片（本地本版本）":"开机图片（本地本版本）";
        case VIEW_COVER_SYNC: return "同步开机封面";
        case VIEW_TIMING: return "闹钟";
        case VIEW_ALARM_PREVIEW: return "查看封面";
        case VIEW_SYNC_DOWNLOAD_CONFIRM:return "从云端恢复到本机";
        case VIEW_SYNC_CONFLICT:return "云端记录有变化";
        case VIEW_SYNC_FULL_CONFIRM:return "用本机覆盖云端";
        case VIEW_NETWORK_LOG: return "同步进度";
        case VIEW_RECENT_SYNC: return "最近同步结果";
        case VIEW_SYNC_REPORT:return "本次同步结果";
        case VIEW_BOOK_SYNC_LIST: return "本地与云端进度";
        case VIEW_BOOK_SYNC_DETAIL: return "书籍备份详情";
        case VIEW_SCHEDULE: return "手机端定时配置";
        case VIEW_CARD_RESET: return "清除TF卡记录及账号";
        case VIEW_STORAGE: return "存储管理";
        case VIEW_ROOT: return "设置";
        case VIEW_NETWORK_TRANSFER: return "本地连接";
        case VIEW_SYSTEM: return "闹钟与休眠";
        case VIEW_READER: return "阅读器设置";
        case VIEW_READING_STATS: return "阅读统计";
        case VIEW_READING_DETAIL: return "阅读详情";
        case VIEW_FOOTER_RIGHT: return "页脚右侧";
        case VIEW_FOOTER_CENTER: return "页脚中间";
        case VIEW_FOOTER_CENTER_FORMAT: return "页脚中间格式";
        case VIEW_FOOTER_BATTERY: return "电量显示";
        case VIEW_FONT: return "阅读字号";
        case VIEW_SLEEP_TIMEOUT: return "定时息屏（无操作后）";
        case VIEW_GALLERY: return "图库设置";
        case VIEW_GALLERY_TYPE: return "图库列表样式";
        case VIEW_GALLERY_GRAY: return "图片灰阶方案";
        case VIEW_GALLERY_SIZE: return "图库默认大小";
        case VIEW_FOLDER: return "文件夹设置";
        case VIEW_MISC: return "其他设置";
        case VIEW_DEBUG: return "高级";
        case VIEW_DEBUG_GRAYSCALE: return "灰阶测试";
        case VIEW_DEBUG_THIN_LINES: return "细线测试";
    }
    return "设置";
}

int item_count() {
    switch (g_view) {
        case VIEW_ACCOUNT: return 5;
        case VIEW_UNBIND: return 2;
        case VIEW_PRIVACY: return 4;
        case VIEW_SYNC: return 4;
        case VIEW_SYNC_ADVANCED: return 5;
        case VIEW_ROOT: return 6;
        case VIEW_NETWORK: return g_direct_section ? 6 : 8;
        case VIEW_DEVICE_CLOUD:return 7;
        case VIEW_COVER_SYNC: return 2;
        case VIEW_TIMING: return 5+reader_alarm_config().count;
        case VIEW_ALARM_PREVIEW: return 1;
        case VIEW_SYNC_DOWNLOAD_CONFIRM:return 2;
        case VIEW_SYNC_CONFLICT:return 3;
        case VIEW_SYNC_FULL_CONFIRM:return 2;
        case VIEW_NETWORK_LOG: return 2;
        case VIEW_RECENT_SYNC: return 1;
        case VIEW_SYNC_REPORT:return 2+reader_cloud_report_count();
        case VIEW_BOOK_SYNC_LIST: return 1+g_compare_count;
        case VIEW_BOOK_SYNC_DETAIL: return 1;
        case VIEW_SCHEDULE: return 2;
        case VIEW_STORAGE: return 8;
        case VIEW_CARD_RESET: return 2;
        case VIEW_NETWORK_TRANSFER: return 2;
        case VIEW_SYSTEM: return 4;
        case VIEW_COVER_IMAGES:
            return 2+int(CoverImageOption::Count)*boot_cover_image_count(g_cover_alarm);
        case VIEW_READER: return 9;
        case VIEW_SLEEP_TIMEOUT: return 1 + SLEEP_TIMEOUT_COUNT;
        case VIEW_READING_STATS: return 2 + (int)g_daily_record_count;
        case VIEW_READING_DETAIL: return 1;
        case VIEW_FOOTER_RIGHT: return 3;
        case VIEW_FOOTER_CENTER: return READER_FOOTER_CENTER_BOOK_PAGES + 1;
        case VIEW_FOOTER_CENTER_FORMAT:
        case VIEW_FOOTER_BATTERY: return 2;
        case VIEW_FONT: return 3;
        case VIEW_GALLERY: return 7;
        case VIEW_GALLERY_TYPE: return 3;
        case VIEW_GALLERY_GRAY: return 2;
        case VIEW_GALLERY_SIZE: return 2;
        case VIEW_FOLDER:
        case VIEW_MISC: return 1;
        case VIEW_DEBUG: return 4;
        case VIEW_DEBUG_GRAYSCALE: return 1;
        case VIEW_DEBUG_THIN_LINES: return 1;
    }
    return 1;
}

const char* item_text(int index, char* out, size_t out_size) {
    out[0] = 0;
    switch (g_view) {
        case VIEW_ROOT: {
            static const char* const v[] = {
                "返回", "阅读", "图库", "同步", "高级", "关机"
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
        case VIEW_NETWORK: {
            static const char* const v[] = {"返回", "本地连接", "立即同步云端", "阅读同步选项", "最近同步结果"};
            if (index == 1 && !g_direct_section) {
                snprintf(out, out_size, "离线模式  [%s]", reader_cloud_offline() ? "开" : "关");
                return out;
            }
            if (index < 5) return v[index];
            if (index == 6) return "闹钟与休眠";
            if (index == 7) return "开机与待机";
            char status[160];
            snprintf(status, sizeof(status), "%s · %s",
                     g_direct_section ? "登录状态" : "账号", reader_cloud_account());
            ui_fit_text(status, out, out_size, g_right - g_x);
            return out;
        }
        case VIEW_DEVICE_CLOUD:
            if (index == 0) return "返回";
            if (index == 1) return "同步开机封面";
            if (index == 2) return "开机封面图片";
            if (index == 5) return "查看开机封面";
            if (index == 6) return "查看待机封面";
            if (index == 3)
                snprintf(out, out_size, "待机画面 [%s]", sysmode_keep_boot_cover() ? "沿用开机封面" : "自定义");
            else
                snprintf(out, out_size, "跳过开机页面 [%s]", sysmode_skip_boot_cover() ? "开" : "关");
            return out;
        case VIEW_COVER_SYNC:
            return index == 0 ? "返回" : (reader_cloud_busy() ? "同步进行中…" : "重新同步");
        case VIEW_TIMING:{
            if(!index)return "返回";
            if(index==1){snprintf(out,out_size,"本机闹钟开关  [%s]",reader_alarm_local_enabled()?"开":"关");return out;}
            if(index==2)return "同步网站闹钟";
            if(index==3)return "闹钟背景图片";
            if(index==4)return "查看默认闹钟封面";
            auto c=reader_alarm_config();const auto& a=c.alarms[index-5];char repeat[40]={};
            if(a.once_day)snprintf(repeat,sizeof(repeat),"一次性%s",a.once_day*86400ULL+a.minutes*60<=sysmode_rtc_timestamp()?"·已到期":"");
            else if(a.weekdays==127)strcpy(repeat,"每天");else{strcpy(repeat,"周");const char* day[]={"一","二","三","四","五","六","日"};for(int i=0;i<7;++i)if(a.weekdays&(1<<i))strcat(repeat,day[i]);}
            snprintf(out,out_size,"闹钟 %d %02u:%02u %s [%s]",index-4,a.minutes/60,a.minutes%60,repeat,a.enabled&&c.enabled?"开":"关");return out;
        }
        case VIEW_ALARM_PREVIEW: return "没有可预览的自定义封面，确认返回";
        case VIEW_SYNC_DOWNLOAD_CONFIRM:return index==0?"取消 / 返回":"确认下载覆盖待看、书架、完成";
        case VIEW_SYNC_CONFLICT:return index==0?"暂不处理（保留两边）":index==1?(reader_cloud_conflict_is_batch()?"全部上传本地记录":"上传本地记录"):(reader_cloud_conflict_is_batch()?"全部下载云端记录":"下载云端记录");
        case VIEW_SYNC_FULL_CONFIRM:return index==0?"取消 / 返回":"确认上传待看、书架、完成";
        case VIEW_NETWORK_LOG:return index==0?"返回":(reader_cloud_busy()?"同步中…":"重新同步");
        case VIEW_RECENT_SYNC:case VIEW_BOOK_SYNC_DETAIL:return "返回";
        case VIEW_SYNC_REPORT:{
            if(!index)return "返回";
            if(index==1)return "查看本次同步日志";
            ReaderCloudBookResult result={};reader_cloud_report_item(index-2,&result);
            const char* status[]={"未完成","已上传","已下载","无变化","云端无记录","有冲突"};
            snprintf(out,out_size,"[%s] %s",status[result.status<6?result.status:0],result.title);return out;
        }
        case VIEW_BOOK_SYNC_LIST:return index==0?"返回":(g_compare_books[index-1].title[0]?g_compare_books[index-1].title:g_compare_books[index-1].book_id);
        case VIEW_SCHEDULE: return index==0?"返回":(reader_cloud_busy()?"正在同步…":"同步网站闹钟");
        case VIEW_CARD_RESET: return index==0?"取消 / 返回":(reader_cloud_busy()?"正在解绑清理…":"确认删除（仅保留font和test）");
        case VIEW_STORAGE: {
            static const char* const v[] = {"返回", "清理普通书架缓存", "清理图库缓存", "删除全部阅读截图", "格式化卡（保留font和test）", "清理S2书架缓存", "删除普通书架本地阅读记录", "删除S2本地阅读记录"};
            if (index > 0 && index == g_reader_cleanup_confirm)
                snprintf(out, out_size, "%s  [再按确认]", v[index]);
            else if (index > 0 && index == g_reader_cleanup_result)
                snprintf(out, out_size, "%s  [%s]", v[index], g_reader_cleanup_result_ok ? "已清理" : "失败");
            else return v[index];
            return out;
        }
        case VIEW_PRIVACY:
            if (index == 0) return "返回";
            if (index == 1) return "阅读统计";
            snprintf(out, out_size, "%s  [%s]",
                     index == 2 ? "记录每日阅读" : "隐藏不足5分钟的记录",
                     (index == 2 ? g_daily_stats_enabled : g_hide_short_records) ? "开" : "关");
            return out;
        case VIEW_SYNC:
            if (index == 0) return "返回";
            if (index == 1) return "同步阅读数据";
            if (index == 3) return "高级同步";
            snprintf(out, out_size, "退出本书后自动上传  [%s]", g_sync_enabled ? "开" : "关");
            return out;
        case VIEW_SYNC_ADVANCED: {
            static const char* const labels[] = {"返回", "查看书籍备份状态", "对比后同步",
                                                "用本机覆盖云端", "从云端恢复到本机"};
            return labels[index];
        }
        case VIEW_NETWORK_TRANSFER: {
            if (index == 0) return "返回";
            const auto network = local_network::status();
            if (network.start_error) return "重新启动本地连接";
            if (!g_transfer_prefer_hotspot && !network.hotspot_channel)
                return "改用设备热点";
            return network.has_saved_wifi ? "改用同一 Wi-Fi" : "正在使用设备热点";
        }
        case VIEW_COVER_IMAGES:{
            if(index==0)return "返回";
            const int options=int(CoverImageOption::Count);
            if(index==1+boot_cover_image_count(g_cover_alarm)*options)return "恢复手机配置";
            const int image=(index-1)/options,option=(index-1)%options;
            const char* labels[]={"FS 抖动","线性灰阶","细线增强"};
            bool enabled[int(CoverImageOption::Count)]={};
            boot_cover_image_options(g_cover_alarm,image,enabled[0],enabled[1],enabled[2]);
            snprintf(out,out_size,"图片 %d · %s [%s]",image+1,labels[option],enabled[option]?"开":"关");
            return out;
        }
        case VIEW_SYSTEM:
            if (index == 0) return "返回";
            if (index == 3) return "闹钟";
            if (index == 2) {
                if (!power_sleep_timeout_minutes()) return "定时息屏  [关闭]";
                snprintf(out, out_size, "定时息屏  [%u分钟%s]", power_sleep_timeout_minutes(),
                         power_auto_sleep_enabled() ? "" : " · 暂停");
                return out;
            }
            snprintf(out, out_size, "自动省电  [%s]", power_auto_sleep_enabled() ? "开" : "关");
            return out;
        case VIEW_READER: {
            static const char* const right[] = {"时间/阅读时间", "时间", "阅读时间"};
            static const char* const fonts[] = {"大", "中", "小"};
            if (index == 0) return "返回";
            if (index == 1) snprintf(out, out_size, "页脚右侧  [%s]", right[(int)g_footer_right]);
            if (index == 2) snprintf(out, out_size, "页脚中间  [%s]", FOOTER_CENTER_LABELS[g_footer_center]);
            if (index == 3)
                snprintf(out, out_size, "页脚中间格式  [%s]", FOOTER_CENTER_FORMAT_LABELS[g_footer_center_percent]);
            if (index == 4)
                snprintf(out, out_size, "电量显示  [%s]", FOOTER_BATTERY_LABELS[g_footer_battery_voltage]);
            if (index == 5) snprintf(out, out_size, "阅读字号  [%s]", fonts[g_font_pair]);
            if (index == 6) return "阅读记录";
            if (index == 7) return "存储管理";
            if (index == 8)
                snprintf(out, out_size, "表格增强  [%s]", g_reader_table_enhancement ? "开" : "关");
            return out;
        }
        case VIEW_SLEEP_TIMEOUT: {
            if (index == 0) return "返回";
            const uint8_t minutes = SLEEP_TIMEOUT_MINUTES[index - 1];
            const char selected = minutes == power_sleep_timeout_minutes() ? 'x' : ' ';
            if (!minutes) snprintf(out, out_size, "[%c] 关闭", selected);
            else snprintf(out, out_size, "[%c] %u分钟", selected, minutes);
            return out;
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
                         record.title[0] ? record.title : record.filename, duration);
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
            snprintf(out, out_size, "[%c] %s", index == g_footer_center ? 'x' : ' ',
                     FOOTER_CENTER_LABELS[index]);
            return out;
        }
        case VIEW_FOOTER_CENTER_FORMAT: {
            snprintf(out, out_size, "[%c] %s", index == g_footer_center_percent ? 'x' : ' ',
                     FOOTER_CENTER_FORMAT_LABELS[index]);
            return out;
        }
        case VIEW_FOOTER_BATTERY: {
            snprintf(out, out_size, "[%c] %s", index == g_footer_battery_voltage ? 'x' : ' ',
                     FOOTER_BATTERY_LABELS[index]);
            return out;
        }
        case VIEW_FONT: {
            static const char* const v[] = {"正文80 / 大字100", "正文60 / 大字80", "正文40 / 大字60"};
            snprintf(out, out_size, "[%c] %s", index == g_font_pair ? 'x' : ' ', v[index]);
            return out;
        }
        case VIEW_GALLERY:
            if (index == 0) return "返回";
            if (index == 1) return "列表样式";
            if (index == 2) return "图片灰阶方案";
            if (index == 3) return "默认图片大小";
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
                snprintf(out, out_size, "修改图片时更新缩略图  [%s]",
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
            if (index == 0) return "返回";
            if (index == 1) return "灰阶测试";
            if (index == 3) return "细线测试";
            snprintf(out, out_size, "整数5分钟触发闹钟 [%s]", reader_alarm_test_enabled() ? "开" : "关");
            return out;
        case VIEW_DEBUG_GRAYSCALE:
        case VIEW_DEBUG_THIN_LINES:
            return "返回";
    }
    return "";
}

int row_stride() { return g_line_h * (g_view==VIEW_SYNC_REPORT?36:14) / 10; }

int rows_per_page() {
    int rows = (g_disp->height() - g_y - 4 * g_line_h) / row_stride();
    return max(1, rows);
}

int row_y(int item) {
    return g_y + g_line_h + g_line_h / 2 +
           (item - g_page * rows_per_page()) * row_stride();
}

void update_portal_log(const local_network::Status& network) {
    const auto& previous = g_portal_previous;
    if (network.portal_pending && !previous.portal_pending)
        g_portal_log.append("等待后台同步结束…");
    if (network.transfer_starting && !previous.transfer_starting)
        g_portal_log.append("正在连接已保存的 Wi-Fi…");
    if (network.start_error && !previous.start_error)
        g_portal_log.append("启动失败，请重试");
    const bool lan = network.connected && !network.hotspot_channel;
    const bool previous_lan = previous.connected && !previous.hotspot_channel;
    if (network.portal_ready && (!previous.portal_ready || lan != previous_lan)) {
        char line[96];
        if (lan)
            snprintf(line, sizeof(line), "局域网已就绪 · %s", network.ssid);
        else if (previous.transfer_starting || previous_lan)
            snprintf(line, sizeof(line), "已改用设备热点");
        else
            snprintf(line, sizeof(line), "设备热点已就绪 · 信道 %u", unsigned(network.hotspot_channel));
        g_portal_log.append(line);
    }
    if (network.attempt != previous.attempt) {
        using local_network::ConnectionAttempt;
        switch (network.attempt) {
            case ConnectionAttempt::Idle: break;
            case ConnectionAttempt::Connecting: g_portal_log.append("正在配置 Wi-Fi…"); break;
            case ConnectionAttempt::Connected: g_portal_log.append("Wi-Fi 已连接并保存"); break;
            case ConnectionAttempt::TimedOut: g_portal_log.append("连接超时，请在网页重试"); break;
            case ConnectionAttempt::SaveFailed: g_portal_log.append("已连接，配置保存失败"); break;
        }
    }
    if (network.transfer != previous.transfer) {
        using local_network::TransferStage;
        switch (network.transfer) {
            case TransferStage::Waiting: break;
            case TransferStage::Receiving: g_portal_log.append("正在接收文件…"); break;
            case TransferStage::Interrupted: g_portal_log.append("传输中断，等待续传"); break;
            case TransferStage::Saved: g_portal_log.append("已保存到 TF 卡"); break;
            case TransferStage::Failed: g_portal_log.append("传输失败，请在网页重试"); break;
            case TransferStage::Cancelled: g_portal_log.append("已取消上传"); break;
        }
    }
    g_portal_previous = network;
}
View network_log_parent(){
    if (g_network_job == 2) return VIEW_SYNC;
    if (g_network_job == 3 || g_network_job == 5 || g_network_job == 6) return VIEW_SYNC_ADVANCED;
    if(g_network_job==4)return VIEW_TIMING;
    return VIEW_NETWORK;
}
int portal_top() { return row_y(item_count()) + g_line_h / 3; }
int portal_bottom() { return g_disp->height() - utf8font_footer_height(g_line_h) - 5; }
int portal_divider_y() { return portal_bottom() - 5 * g_line_h; }
int portal_divider_inset() {
    const int width = g_right - g_x - 2 * g_ui.px(60);
    return (g_disp->width() - width) / 2;
}
int bar_w() { return g_line_h * 6 / 10; }
int bar_x() { return g_x - bar_w() - g_ui.px(12); }
bool choice_panel() {
    return g_view == VIEW_UNBIND || g_view == VIEW_FOOTER_RIGHT || g_view == VIEW_FOOTER_CENTER ||
           g_view == VIEW_FOOTER_CENTER_FORMAT || g_view == VIEW_FOOTER_BATTERY ||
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
    return g_x + (g_right - g_x) * 55 / 100;
}
int panel_top() {
    return row_y(g_parent_select) + row_stride();
}
int selection_bar_x() {
    return g_view == VIEW_UNBIND ? panel_x() - bar_w() - g_ui.px(12) : bar_x();
}
int selection_y(int item) {
    return g_view == VIEW_UNBIND ? panel_top() + item * row_stride() : row_y(item);
}
void draw_bar(int item, uint8_t color) {
    if (g_view != VIEW_UNBIND && item / rows_per_page() != g_page) return;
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

bool draw_network_qr(const char* text, uint8_t version, int x, int y, int side) {
    QRCode code;
    uint8_t* data = version ? static_cast<uint8_t*>(malloc(qrcode_getBufferSize(version))) : nullptr;
    const bool encoded = data && qrcode_initText(&code, data, version, ECC_LOW, text) == 0;
    const int module = encoded ? side / (code.size + 8) : 0;
    if (module > 0) {
        y += (side - (code.size + 8) * module) / 2;
        g_disp->fillRect(x, y, (code.size + 8) * module, (code.size + 8) * module, BBEP_WHITE);
        for (int r = 0; r < code.size; ++r)
            for (int c = 0; c < code.size; ++c)
                if (qrcode_getModule(&code, c, r))
                    g_disp->fillRect(x + (c + 4) * module, y + (r + 4) * module,
                                     module, module, BBEP_BLACK);
    }
    free(data);
    return module > 0;
}

int draw_wrapped_text(const char* text, int x, int y, int right,
                      int max_lines, int line_height, uint8_t* buf,
                      int buf_w, int buf_h) {
    if (!text || !text[0] || right <= x || max_lines <= 0) return 0;
    int line = 0;
    int cur_x = x;
    const char* p = text;
    const char* end = text + strlen(text);
    while (p < end && line < max_lines) {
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
        if (len > end - p) break;
        const uint32_t cp = decode_utf8_to_codepoint(p, len);
        const int advance = cp == 0x3000 ? line_height : get_glyph_adv_width(cp);
        const int wrap_advance = cp == 0x20 ? max(advance, line_height / 2) : advance;
        if (wrap_advance > 0 && cur_x > x && cur_x + wrap_advance > right) {
            ++line;
            cur_x = x;
            if (line >= max_lines) break;
        }
        if (buf && cp != 0x3000)
            utf8font_draw_glyph_buf(cp, cur_x, y + line * line_height, buf, buf_w, buf_h);
        cur_x += advance;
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

void draw_network_log(ReaderCoverLog& log, int top, int bottom) {
    const int available = (bottom - top) / g_line_h;
    if (available <= 0) return;
    const int max_lines = min(2, available);
    const int width = g_disp->width(), height = g_disp->height();
    uint8_t* buf = g_disp->currentBuffer();
    auto entry = [&](const char* line, int y, uint8_t* target) {
        int x = g_x;
        if (!strncmp(line, "校准失败", sizeof("校准失败") - 1)) {
            if (target) utf8font_draw_missing_buf(x, y, target, width, height);
            x += utf8font_font_height(UTF8FONT_BODY) + utf8font_measure_text(" ");
        }
        return draw_wrapped_text(line, x, y, g_right, max_lines, g_line_h, target, width, height);
    };
    log.retain_page(available, [&](const char* line) { return entry(line, 0, nullptr); });
    for (unsigned i = 0; i < log.count; ++i) {
        top += entry(log.lines[i], top, buf) * g_line_h;
    }
}

void draw_network_qr_panel(const char* url, uint8_t version, const char* link, const char* hint) {
    const int divider_y = portal_divider_y();
    const int inset = portal_divider_inset();
    g_disp->fillRect(inset, divider_y, g_disp->width() - 2 * inset,
                     max(3, g_ui.px(5)), BBEP_BLACK);

    const int panel_y = divider_y + g_line_h / 2;
    const int side = min(4 * g_line_h, min(g_ui.px(420), (g_right - g_x) / 3));
    const int text_x = g_x + side + g_ui.px(42);
    const int width = g_disp->width(), height = g_disp->height();
    uint8_t* buf = g_disp->currentBuffer();
    if (!draw_network_qr(url, version, g_x, panel_y, side))
        draw_wrapped_text("二维码生成失败", g_x, panel_y, g_x + side, 2, g_line_h, buf, width, height);
    int y = panel_y;
    draw_wrapped_row(link, text_x, g_right, 2, &y, g_line_h, buf, width, height);
    draw_wrapped_text(hint, text_x, y + g_line_h / 5, g_right, 2, g_line_h, buf, width, height);
}

void draw_portal_steps() {
    const auto network = local_network::status();
    const int log_bottom = network.portal_ready ? portal_divider_y() : portal_bottom();
    draw_network_log(g_portal_log, portal_top(), log_bottom);
    if (!network.portal_ready) return;

    const bool lan = network.connected && !network.hotspot_channel;
    char url[40] = "http://192.168.4.1";
    if (lan) snprintf(url, sizeof(url), "http://%s", network.station_ip);
    draw_network_qr_panel(url, 2, url, lan ? "连接同一 Wi-Fi 后扫码"
                                          : "连接 Terminator-V2 后扫码");
}

void render() {
    const int w = g_disp->width(), h = g_disp->height();
    uint8_t* buf = g_disp->currentBuffer();
    const bool panel = g_view == VIEW_UNBIND;
    const int unbind_x = panel ? panel_x() : 0;
    if (panel) g_view = choice_parent();
    utf8font_drawSingleLine_buf(title(), 2 * utf8font_font_height(UTF8FONT_BODY), g_y, g_right, g_line_h,
                                buf, w, h);
    const int rows = rows_per_page();
    const int first = g_page * rows;
    const int end = min(item_count(), first + rows);
    const int list_right = panel ? unbind_x - bar_w() - g_ui.px(80) : g_right;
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
            ui_fit_text(record.title[0] ? record.title : record.filename,
                        name, sizeof(name), duration_x - gap - name_x);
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
        if (panel) {
            ui_fit_text(text, fitted, sizeof(fitted), list_right - g_x);
            text = fitted;
        }
        utf8font_drawSingleLine_buf(text, g_x, row_y(i), list_right,
                                    g_line_h, buf, w, h);
        if(g_view==VIEW_SYNC_REPORT&&i>1){
            ReaderCloudBookResult result={};reader_cloud_report_item(i-2,&result);
            if (result.status == 5) {
                utf8font_drawSingleLine_buf("云端进度有变化，保留两边", g_x, row_y(i) + g_line_h,
                                            list_right, g_line_h, buf, w, h);
                continue;
            }
            for(int side=0;side<2;++side){
                char duration[64],detail[160];
                format_duration(side?result.cloud_seconds:result.local_seconds,duration,sizeof(duration));
                snprintf(detail,sizeof(detail),"%s时长：%s",side?"云端":"本地",duration);
                utf8font_drawSingleLine_buf(detail,g_x,row_y(i)+(side+1)*g_line_h,list_right,g_line_h,buf,w,h);
            }
        }
    }
    if (panel) {
        g_view = VIEW_UNBIND;
        const int count = item_count();
        utf8font_drawSingleLine_buf("取消绑定？", unbind_x, row_y(g_parent_select),
                                    g_right, g_line_h, buf, w, h);
        // A short rule visually attaches the parent item to its choices,
        // matching the bookmark side-panel interaction.
        const int connector_y = row_y(g_parent_select) + g_line_h * 2 / 5;
        const int connector_x = list_right + g_ui.px(12);
        g_disp->fillRect(connector_x, connector_y,
                         unbind_x - connector_x - g_ui.px(15),
                         max(2, g_ui.px(4)), BBEP_BLACK);
        for (int i = 0; i < count; ++i) {
            const char* text = item_text(i, line, sizeof(line));
            utf8font_drawSingleLine_buf(text, unbind_x,
                                        panel_top() + i * row_stride(),
                                        g_right, g_line_h, buf, w, h);
        }
    }

    if (g_view == VIEW_NETWORK_TRANSFER) draw_portal_steps();

    if(g_view==VIEW_SYNC_CONFLICT||g_view==VIEW_SYNC_DOWNLOAD_CONFIRM){
        int y=row_y(item_count())+g_line_h/2;
        if(g_view==VIEW_SYNC_CONFLICT)draw_wrapped_row(reader_cloud_conflict_title(),g_x,g_right,2,&y,g_line_h,buf,w,h);
        draw_wrapped_row(g_view==VIEW_SYNC_CONFLICT?(reader_cloud_conflict_is_batch()?"本次范围内的书籍统一处理，选择一次即可。上传使用本地进度与书签；下载应用云端进度与书签，时长取较大值。":"云端与本机上次确认的版本不同。上传使用本地进度与书签；下载应用云端进度与书签。时长取较大值，不重复累计。"):"使用云端时长、进度和书签覆盖待看、书架、完成中的现有书籍，不做差异确认。云端无记录的书保留本地。S2不参与，每日记录不导入。",g_x,g_right,6,&y,g_line_h,buf,w,h);
    }
    if(g_view==VIEW_SYNC_FULL_CONFIRM){int y=row_y(item_count())+g_line_h/2;draw_wrapped_row("覆盖待看、书架、完成对应的云端书籍快照。每日时长按原规则合并。保留云端其他书籍，S2不参与。",g_x,g_right,5,&y,g_line_h,buf,w,h);}
    if(g_view==VIEW_NETWORK && (reader_cloud_offline() || reader_cloud_bound())){
        int info_y=row_y(min(item_count(),(g_page+1)*rows_per_page()))+g_line_h/2;
        const char* status=reader_cloud_offline()?"离线模式已开启":g_has_uploads?"有未上传的书籍状态或阅读记录":"书籍状态与阅读记录已上传";
        draw_wrapped_row(status,g_x,g_right,2,&info_y,g_line_h,buf,w,h);
    }
    if (g_view == VIEW_BOOK_SYNC_DETAIL && g_compare_books &&
        g_compare_index < static_cast<int>(g_compare_count)) {
        const auto& book = g_compare_books[g_compare_index];
        ReaderBookReceipt receipt = {};
        const bool known = reader_storage_book_receipt(reader_cloud_user_id(), book.book_id, &receipt);
        int info_y = row_y(1) + g_line_h / 2;
        char line[256], duration[64];
        draw_wrapped_row(book.title[0] ? book.title : book.book_id,
                         g_x, g_right, 2, &info_y, g_line_h, buf, w, h);
        format_duration(book.state.reading_seconds, duration, sizeof(duration));
        snprintf(line, sizeof(line), "本地  %s", duration);
        draw_wrapped_row(line, g_x, g_right, 2, &info_y, g_line_h, buf, w, h);
        if (known) {
            format_duration(receipt.reading_seconds, duration, sizeof(duration));
            snprintf(line, sizeof(line), "云端  %s", duration);
        } else {
            snprintf(line, sizeof(line), "云端暂无记录");
        }
        draw_wrapped_row(line, g_x, g_right, 2, &info_y, g_line_h, buf, w, h);
        const uint64_t timestamps[] = {reader_storage_book_updated(book.book_id), receipt.synced_at};
        for (int i = 0; i < 2; ++i) {
            const uint64_t timestamp = timestamps[i];
            if (!timestamp) continue;
            char date[20];
            format_reading_day(timestamp / 86400, date, sizeof(date));
            snprintf(line, sizeof(line), "%s  %s %02u:%02u",
                     i ? "云端确认" : "本地更新", date,
                     static_cast<unsigned>(timestamp / 3600 % 24),
                     static_cast<unsigned>(timestamp / 60 % 60));
            draw_wrapped_row(line, g_x, g_right, 2, &info_y, g_line_h, buf, w, h);
        }
        if (!known || receipt.revision < book.revision)
            draw_wrapped_row("待同步", g_x, g_right, 2, &info_y, g_line_h, buf, w, h);
    }
    if(g_view==VIEW_CARD_RESET||g_view==VIEW_SCHEDULE){
        int info_y=row_y(item_count())+g_line_h/2;
        if(g_view==VIEW_CARD_RESET){
            draw_wrapped_row("将删除TF卡上的书籍、阅读记录、进度、书签、图片和缓存。仅保留根目录font、test。先联网解绑，失败不删卡；云端历史保留。",g_x,g_right,6,&info_y,g_line_h,buf,w,h);
        }else{
            const ReaderAlarmConfig config=reader_alarm_config();char text[128];
            if(config.configured)snprintf(text,sizeof(text),"每日 %02u:%02u  [%s]  版本%lu",config.minutes/60,config.minutes%60,config.enabled?"开启":"关闭",(unsigned long)config.revision);
            else snprintf(text,sizeof(text),"尚未同步云端闹钟");
            draw_wrapped_row(text,g_x,g_right,2,&info_y,g_line_h,buf,w,h);
            draw_wrapped_row("请在晨昏线网站选择本机设置时间，再按同步。使用默认界面，时间为北京时间。",g_x,g_right,3,&info_y,g_line_h,buf,w,h);
        }
        draw_wrapped_row(reader_cloud_message(),g_x,g_right,3,&info_y,g_line_h,buf,w,h);
    }
    if (g_view == VIEW_COVER_SYNC || g_view == VIEW_NETWORK_LOG)
        draw_network_log(reader_cloud_cover_log(), portal_top(), portal_bottom());
    if (g_view == VIEW_RECENT_SYNC) {
        int info_y = row_y(item_count()) + g_line_h / 2;
        draw_wrapped_row(g_last_sync_status[0] ? g_last_sync_status : "本次开机还没有同步结果",
                         g_x, g_right, 3, &info_y, g_line_h, buf, w, h);
    }
    if (g_view == VIEW_ACCOUNT) {
        const int info_y = portal_top();
        const int log_bottom = g_binding_qr[0] ? portal_divider_y() : portal_bottom();
        auto& log = reader_cloud_cover_log();
        if (log.count) draw_network_log(log, info_y, log_bottom);
        else draw_wrapped_text(g_cloud_status, g_x, info_y, g_right,
                               min(2, (log_bottom - info_y) / g_line_h), g_line_h, buf, w, h);
        if (g_binding_qr[0]) {
            char link[96];
            snprintf(link, sizeof(link), "%.*s", int(strcspn(g_binding_qr, "?")), g_binding_qr);
            draw_network_qr_panel(g_binding_qr, reader_cloud_qr_version(strlen(g_binding_qr)),
                                  link, "扫码打开绑定页\n登录 VP 后确认");
        }
    }
    if (g_view == VIEW_SYNC && g_sync_result) {
        int note_y = row_y(item_count()) + g_line_h / 2;
        draw_wrapped_row(g_sync_result, g_x, g_right, 2, &note_y, g_line_h, buf, w, h);
    }

    if (g_view == VIEW_FOLDER || g_view == VIEW_MISC) {
        utf8font_drawSingleLine_buf("暂无设置", g_x + g_ui.px(700), g_y + g_line_h,
                                    g_right, g_line_h, buf, w, h);
    }
    if (g_view == VIEW_GALLERY) {
        utf8font_drawSingleLine_buf("当前图库目录：/img",
                                    g_ui.compact() ? g_x : g_x + g_ui.px(700),
                                    g_ui.compact() ? row_y(item_count()) + g_line_h / 2 : g_y + g_line_h,
                                    g_right, g_line_h,
                                    buf, w, h);
    }
    if (g_view == VIEW_FONT) {
        utf8font_drawSingleLine_buf(g_ui.compact() ? "下次打开时应用并重建索引" : "下次打开书籍时生效并按需重建索引",
                                    g_x, h - 2 * g_line_h, g_right,
                                    g_line_h, buf, w, h);
    }
    if (g_view == VIEW_SLEEP_TIMEOUT) {
        const char* hint = power_auto_sleep_enabled()
            ? "无操作后休眠，按键重新计时"
            : "省电已关闭，息屏计时暂停";
        utf8font_drawSingleLine_buf(hint, g_x, h - 2 * g_line_h, g_right,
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
        draw_wrapped_row(record.title[0] ? record.title : record.filename,
                         g_x, g_right, 2, &detail_y, g_line_h, buf, w, h);
        draw_wrapped_row(date, g_x, g_right, 1, &detail_y, g_line_h, buf, w, h);
        snprintf(detail_line, sizeof(detail_line), "阅读时间  %s", duration);
        draw_wrapped_row(detail_line, g_x, g_right, 1, &detail_y, g_line_h,
                         buf, w, h);
    }

    const int footer_y = h - utf8font_footer_height(g_line_h) - 5;
    const int mv = sysmode_read_battery_mv();
    char battery[16], time_text[16], page[32];
    sysmode_format_footer_battery(battery, sizeof(battery), mv);
    sysmode_format_rtc_time(time_text, sizeof(time_text));
    const int pages = max(1, (item_count() + rows - 1) / rows);
    snprintf(page, sizeof(page), "%d/%d页", g_page + 1, pages);
    const bool warning = sysmode_begin_footer_warning(*g_disp, footer_y, mv);
    sysmode_draw_footer_text(*g_disp, warning, battery, 5, footer_y,
                             g_right, g_line_h);
    const int page_w = utf8font_measure_footer_text(page);
    sysmode_draw_footer_text(*g_disp, warning, page, (w - page_w) / 2,
                             footer_y, w - 5, g_line_h);
    const int time_w = utf8font_measure_footer_text(time_text);
    sysmode_draw_footer_text(*g_disp, warning, time_text, w - time_w - 5,
                             footer_y, w - 5, g_line_h);
}

void draw_thin_line_test(FASTEPD& display) {
    display.setMode(BB_MODE_4BPP);
    display.fillScreen(15);

    const uint8_t previous_font = utf8font_current_font();
    utf8font_select_font(UTF8FONT_ASCII_60);
    const int font_h = utf8font_font_height(utf8font_current_font());
    const int width = display.width(), height = display.height();
    const int margin = max(12, min(width, height) / 36);
    const int chart_x = 2 * margin + utf8font_measure_text("GRAY");
    const int chart_w = width - chart_x - margin;
    const int chart_y = margin + font_h + margin / 2;
    const int footer_y = height - margin - font_h;
    const int row_h = (footer_y - margin / 2 - chart_y) / 16;
    const bool rings = row_h >= 60 && chart_w / 6 >= utf8font_measure_text("RING") + margin / 2;
    const int cell_w = chart_w / (rings ? 6 : 5);
    const int sample_w = cell_w * 3 / 5;
    auto label = [&](const char* text, int x, int y, int right) {
        utf8font_drawSingleLine_buf(text, x, y, right, font_h, display.currentBuffer(), width, height);
    };
    auto column_label = [&](const char* text, int column) {
        const int left = chart_x + column * cell_w;
        label(text, left + (cell_w - utf8font_measure_text(text)) / 2, margin, left + cell_w);
    };

    label("GRAY", margin, margin, chart_x);
    for (int thickness = 1; thickness <= 5; ++thickness) {
        const char text[] = {char('0' + thickness), ' ', 'p', 'x', '\0'};
        column_label(text, thickness - 1);
    }
    if (rings) column_label("RING", 5);

    const int radius = min(row_h / 5, cell_w / 4);
    for (int gray = 0; gray < 16; ++gray) {
        const int center_y = chart_y + gray * row_h + row_h / 2;
        char text[4];
        snprintf(text, sizeof(text), "%d", gray);
        label(text, margin, center_y - font_h / 2, chart_x);
        // The white sample needs a contrasting field to be visible.
        if (gray == 15)
            display.fillRect(chart_x, center_y - row_h / 3, chart_w, 2 * (row_h / 3), 8);
        for (int thickness = 1; thickness <= 5; ++thickness) {
            const int x = chart_x + (thickness - 1) * cell_w + (cell_w - sample_w) / 2;
            display.fillRect(x, center_y - thickness / 2, sample_w, thickness, gray);
        }
        if (rings) display.drawCircle(chart_x + 5 * cell_w + cell_w / 2, center_y, radius, gray);
    }
    label("15 ON GRAY 8 / OK: BACK", margin, footer_y, width - margin);
    utf8font_select_font(previous_font);
}

void refresh_full() {
    if (!g_disp) return;
    if (g_view == VIEW_ALARM_PREVIEW) {
        t2_btn_capture_begin();
        bool drawn = false;
        if (boot_cover_is_alarm(g_cover_preview))
            drawn = boot_cover_draw(*g_disp, true, boot_cover_alarm_id(g_cover_preview));
        else if (g_cover_preview != CoverPurpose::Standby || sysmode_keep_boot_cover())
            drawn = boot_cover_draw(*g_disp);
        else
            drawn = boot_cover_draw_standby(*g_disp) || boot_cover_draw(*g_disp);
        if (drawn) {
            g_disp->fullUpdate(CLEAR_NONE, false);
            g_disp->backupPlane();
            t2_btn_capture_end();
            return;
        }
        t2_btn_capture_end();
    }
    if (g_view == VIEW_DEBUG_THIN_LINES) {
        t2_btn_capture_begin();
        draw_thin_line_test(*g_disp);
        g_disp->fullUpdate(CLEAR_FAST, false);
        g_disp->backupPlane();
        t2_btn_capture_end();
        return;
    }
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
    const int x = g_view == VIEW_ACCOUNT ? min(bar_x(), portal_divider_inset()) : bar_x();
    const int y = g_view == VIEW_ACCOUNT ? portal_top() : row_y(1);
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
    const int top = row_y(1), bottom = portal_bottom();
    if (bottom > top) {
        const int x = min(g_x, portal_divider_inset());
        const int right = max(g_right, g_disp->width() - portal_divider_inset());
        g_disp->fillRect(x, top, right - x, bottom - top, BBEP_WHITE);
        char line[160];
        const char* value = item_text(1, line, sizeof(line));
        utf8font_drawSingleLine_buf(value, g_x, top, g_right, g_line_h,
                                    g_disp->currentBuffer(), g_disp->width(), g_disp->height());
        draw_portal_steps();
        draw_bar(g_select, BBEP_BLACK);
        const int rotation = g_disp->getRotation();
        if (rotation == 90 || rotation == 270) partial_logical_x(x, right - x);
        else g_disp->partialUpdate(false, top, bottom - 1);
    }
    t2_btn_capture_end();
}

void update_account_wifi() {
    const auto network = local_network::status();
    char wifi[128];
    snprintf(wifi, sizeof(wifi), "%s%s", network.connected ? "已连接 " : "未连接", network.ssid);
    ui_fit_text(wifi, g_account_wifi, sizeof(g_account_wifi),
                g_right - g_x - utf8font_measure_text("WIFI："));
}

void set_view(View view, int selected = 0) {
    if (view == VIEW_ACCOUNT) {
        snprintf(g_account_id, sizeof(g_account_id), "%s", reader_cloud_device_id());
        snprintf(g_account_status, sizeof(g_account_status), "%s", reader_cloud_account());
        snprintf(g_cloud_status, sizeof(g_cloud_status), "%s", reader_cloud_message());
        snprintf(g_binding_qr, sizeof(g_binding_qr), "%s", reader_cloud_qr_url());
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
    if(view==VIEW_NETWORK)g_has_uploads=reader_cloud_has_local_changes();
    if(view==VIEW_BOOK_SYNC_LIST){
        if(!g_compare_books)g_compare_books=(ReaderBookSnapshot*)ps_malloc(64*sizeof(ReaderBookSnapshot));
        reader_storage_refresh_primary_shelf();
        g_compare_count=g_compare_books?reader_storage_snapshots(g_compare_books,64,nullptr,0,true):0;
    }
    if (view == VIEW_SYNC) g_sync_result = nullptr;
    if ((view == VIEW_NETWORK_LOG && g_view != VIEW_SYNC_REPORT) || view == VIEW_COVER_SYNC)
        g_track_sync_result = true;
    const View previous = g_view;
    if (previous == VIEW_NETWORK_TRANSFER && view != previous) g_portal_log.clear();
    if (view == VIEW_READING_STATS && previous != VIEW_READING_DETAIL)
        load_daily_records();
    else if (view != VIEW_READING_STATS && view != VIEW_READING_DETAIL)
        release_daily_records();
    g_view = view;
    g_reader_cleanup_confirm = -1;
    g_reader_cleanup_result = -1;
    g_select = g_previous = max(0, min(item_count() - 1, selected));
    g_page = g_select / rows_per_page();
    refresh_full();
}

void start_local_connection(bool hotspot) {
    if (g_view == VIEW_NETWORK_TRANSFER) local_network::close_ui();
    g_transfer_prefer_hotspot = hotspot;
    g_portal_log.clear();
    g_portal_previous = {};
    g_portal_log.append(hotspot ? "正在启动设备热点…" : "正在启动本地连接…");
    if (g_view == VIEW_NETWORK_TRANSFER) refresh_wifi_area();
    else set_view(VIEW_NETWORK_TRANSFER);
    local_network::open_portal(hotspot);
    const unsigned before = g_portal_log.count;
    update_portal_log(local_network::status());
    if (before != g_portal_log.count) refresh_wifi_area();
}

void open_account_view() {
    if (!reader_cloud_offline()) local_network::open_station();
    reader_cloud_check_account();
    set_view(VIEW_ACCOUNT);
}

void open_choice_panel(View view, int selected) {
    g_parent_select = g_select;
    g_view = view;
    g_select = g_previous = max(0, min(item_count() - 1, selected));
    g_page = 0;
    if (view == VIEW_UNBIND) refresh_partial_page();
    else refresh_full();
}

void close_choice_panel() {
    const bool unbind = g_view == VIEW_UNBIND;
    g_view = choice_parent();
    g_select = g_previous = g_parent_select;
    g_page = 0;
    if (unbind) refresh_partial_page();
    else refresh_full();
}

bool persist(const char* key, uint8_t value) {
    return g_prefs_ready && g_prefs.putUChar(key, value) == 1;
}

bool save_toggle(const char* key, bool& setting, bool value) {
    if (!g_prefs_ready || g_prefs.putBool(key, value) != 1) return false;
    setting = value;
    return true;
}

View parent_view() {
    switch (g_view) {
        case VIEW_ACCOUNT: return VIEW_NETWORK;
        case VIEW_PRIVACY: return VIEW_READER;
        case VIEW_NETWORK: return VIEW_ROOT;
        case VIEW_COVER_SYNC: return VIEW_DEVICE_CLOUD;
        case VIEW_TIMING: return VIEW_SYSTEM;
        case VIEW_ALARM_PREVIEW: return boot_cover_is_alarm(g_cover_preview) ? VIEW_TIMING : VIEW_DEVICE_CLOUD;
        case VIEW_SCHEDULE: return VIEW_TIMING;
        case VIEW_STORAGE: return VIEW_READER;
        case VIEW_CARD_RESET: return VIEW_STORAGE;
        case VIEW_SYNC: return VIEW_NETWORK;
        case VIEW_SYNC_ADVANCED:return VIEW_SYNC;
        case VIEW_SYNC_DOWNLOAD_CONFIRM:case VIEW_SYNC_CONFLICT:
        case VIEW_SYNC_FULL_CONFIRM:return VIEW_SYNC_ADVANCED;
        case VIEW_NETWORK_LOG:return network_log_parent();
        case VIEW_RECENT_SYNC:return VIEW_NETWORK;
        case VIEW_SYNC_REPORT:return network_log_parent();
        case VIEW_BOOK_SYNC_LIST:return VIEW_SYNC_ADVANCED;
        case VIEW_BOOK_SYNC_DETAIL:return VIEW_BOOK_SYNC_LIST;
        case VIEW_NETWORK_TRANSFER: return VIEW_NETWORK;
        case VIEW_COVER_IMAGES:return g_cover_alarm ? VIEW_TIMING : VIEW_DEVICE_CLOUD;
        case VIEW_SYSTEM: return g_direct_section ? VIEW_ROOT : VIEW_NETWORK;
        case VIEW_DEVICE_CLOUD: return VIEW_NETWORK;
        case VIEW_READER: return VIEW_ROOT;
        case VIEW_READING_STATS: return VIEW_PRIVACY;
        case VIEW_SLEEP_TIMEOUT: return VIEW_SYSTEM;
        case VIEW_READING_DETAIL: return VIEW_READING_STATS;
        case VIEW_FOOTER_RIGHT:
        case VIEW_FOOTER_CENTER:
        case VIEW_FOOTER_CENTER_FORMAT:
        case VIEW_FOOTER_BATTERY:
        case VIEW_FONT: return VIEW_READER;
        case VIEW_GALLERY: return VIEW_ROOT;
        case VIEW_GALLERY_TYPE:
        case VIEW_GALLERY_GRAY:
        case VIEW_GALLERY_SIZE: return VIEW_GALLERY;
        case VIEW_FOLDER:
        case VIEW_MISC:
        case VIEW_DEBUG: return VIEW_ROOT;
        case VIEW_DEBUG_GRAYSCALE: return VIEW_DEBUG;
        case VIEW_DEBUG_THIN_LINES: return VIEW_DEBUG;
        case VIEW_ROOT: return VIEW_ROOT;
    }
    return VIEW_ROOT;
}

} // namespace

bool app_settings_blocks_deep_sleep_timeout() {
    return local_network::status().radio_enabled || g_view == VIEW_NETWORK_TRANSFER ||
           g_view == VIEW_DEBUG ||
           g_view == VIEW_DEBUG_GRAYSCALE || g_view == VIEW_DEBUG_THIN_LINES;
}

bool app_settings_log_refresh_active() {
    if (app_get_mode() != APP_MODE_SET) return false;
    switch (g_view) {
        case VIEW_NETWORK_LOG:
        case VIEW_COVER_SYNC:
        case VIEW_ACCOUNT:
            return reader_cloud_busy();
        case VIEW_NETWORK_TRANSFER: {
            const auto& network = g_portal_previous;
            return network.portal_pending || network.transfer_starting ||
                   network.attempt == local_network::ConnectionAttempt::Connecting ||
                   network.transfer == local_network::TransferStage::Receiving;
        }
        default:
            return false;
    }
}

void app_settings_refresh() { refresh_full(); }

void app_settings_init(FASTEPD& disp, int x, int y, int max_w, int line_h) {
    g_disp = &disp; g_x = x; g_y = y; g_right = max_w; g_line_h = line_h;
    g_ui = ui_layout(disp.width(), disp.height());
    g_prefs_ready = g_prefs.begin("reader", false);
    if (g_prefs_ready) {
        g_daily_stats_enabled = g_prefs.getBool("daily_stats", true);
        g_hide_short_records = g_prefs.getBool("hide_short", true);
        g_sync_enabled = g_prefs.getBool("sync_reading", true);
        g_footer_right = (ReaderFooterRightMode)min(2, (int)g_prefs.getUChar("foot_right", 0));
        // Use the combined legacy setting as the default for each separate control.
        const uint8_t legacy_center = g_prefs.getUChar("foot_center", 0);
        const uint8_t default_center = (legacy_center == 1 || legacy_center == 3)
            ? READER_FOOTER_CENTER_CHAPTER_PAGES : READER_FOOTER_CENTER_BOOK_PAGES;
        const uint8_t footer_center = g_prefs.getUChar("foot_page_mode", default_center);
        g_footer_center = footer_center <= READER_FOOTER_CENTER_BOOK_PAGES
            ? static_cast<ReaderFooterCenterMode>(footer_center)
            : static_cast<ReaderFooterCenterMode>(default_center);
        g_footer_center_percent = g_prefs.getBool("foot_page_pct", legacy_center == 2 || legacy_center == 3);
        g_footer_battery_voltage = g_prefs.getBool("foot_bat_volt", false);
        g_font_pair = min(2, (int)g_prefs.getUChar("font_pair", 0));
        g_reader_table_enhancement = g_prefs.getBool("table_enhance", true);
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
        if (READER_DISPLAY_PANEL == BBEP_DISPLAY_ED115OC1 &&
            g_prefs.getUChar("oc1_gray_cal", 0) < 1) {
            g_gallery_linear_gray = true;
            g_gallery_fs_dither = true;
            g_prefs.putBool("gallery_linear", true);
            g_prefs.putBool("gallery_fs", true);
            g_prefs.putUChar("oc1_gray_cal", 1);
        }
    }
    local_network::init();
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
    g_direct_section = true;
    set_view(VIEW_NETWORK);
}
void app_settings_close() {
    end_sync_loading();
    reader_cloud_cancel_binding();
    local_network::close_ui();
    g_portal_log.clear();
    g_view = VIEW_ROOT; g_select = g_previous = g_page = 0;
    g_direct_section = false;
    release_daily_records();
}

void app_settings_move_selection(int delta) {
    if (g_sync_loading) return;
    const int count = item_count();
    if (!delta || count <= 1) return;
    if (g_view == VIEW_STORAGE &&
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

namespace {
int parent_selection(){
    switch(g_view){
        case VIEW_READER: return 1;
        case VIEW_GALLERY: return 2;
        case VIEW_NETWORK: return 3;
        case VIEW_DEBUG: return 4;
        case VIEW_SYSTEM: return 6;
        case VIEW_DEVICE_CLOUD: return 7;
        case VIEW_TIMING:return 3;
        case VIEW_ALARM_PREVIEW:return g_cover_preview_parent_row;
        case VIEW_PRIVACY: return 6;
        case VIEW_READING_STATS: return 1;
        case VIEW_READING_DETAIL: return static_cast<int>(g_daily_detail_index) + 2;
        case VIEW_STORAGE: return 7;
        case VIEW_SYNC: return 3;
        case VIEW_ACCOUNT: return 5;
        case VIEW_NETWORK_TRANSFER: return 1;
        case VIEW_COVER_SYNC:return 1;
        case VIEW_COVER_IMAGES:return g_cover_alarm ? 3 : 2;
        case VIEW_RECENT_SYNC:return 4;
        case VIEW_SYNC_ADVANCED:return 3;
        case VIEW_SYNC_FULL_CONFIRM:return 3;
        case VIEW_SYNC_DOWNLOAD_CONFIRM:return 4;
        case VIEW_SYNC_CONFLICT:return 2;
        case VIEW_BOOK_SYNC_LIST:return 1;
        case VIEW_BOOK_SYNC_DETAIL:return g_compare_index+1;
        case VIEW_SYNC_REPORT:
        case VIEW_NETWORK_LOG:
            switch (g_network_job) {
                case 2: return 1;
                case 3: return 3;
                case 5: return 4;
                default: return 2;
            }
        case VIEW_DEBUG_GRAYSCALE: return 1;
        case VIEW_DEBUG_THIN_LINES: return 3;
        default:return 0;
    }
}
}

bool app_settings_back() {
    if(g_view==VIEW_SYNC_CONFLICT)reader_cloud_resolve_conflict(0);
    end_sync_loading();
    if (g_view == VIEW_ROOT) return true;
    if (g_view == VIEW_ACCOUNT) reader_cloud_cancel_binding();
    if (choice_panel()) {
        close_choice_panel();
        return false;
    }
    if (g_view == VIEW_SLEEP_TIMEOUT) {
        set_view(VIEW_SYSTEM, 2);
        return false;
    }
    if (g_direct_section && parent_view() == VIEW_ROOT) return true;
    if (g_view == VIEW_ACCOUNT || g_view == VIEW_NETWORK_TRANSFER) local_network::close_ui();
    set_view(parent_view(),parent_selection());
    return false;
}

bool app_settings_enter() {
    if (g_sync_loading) return false;
    if (g_select == 0 && !choice_panel()) return app_settings_back();
    switch (g_view) {
        case VIEW_NETWORK_TRANSFER: {
            const auto network = local_network::status();
            bool hotspot = g_transfer_prefer_hotspot;
            if (!network.start_error) {
                const bool use_hotspot = g_transfer_prefer_hotspot ||
                    network.hotspot_channel;
                if (use_hotspot && !network.has_saved_wifi) break;
                hotspot = !use_hotspot;
            }
            start_local_connection(hotspot);
            break;
        }
        case VIEW_ROOT:
            if (g_select == 1) set_view(VIEW_READER);
            else if (g_select == 2) set_view(VIEW_GALLERY);
            else if (g_select == 3) set_view(VIEW_NETWORK);
            else if (g_select == 4) set_view(VIEW_DEBUG);
            else power_request_deep_sleep();
            break;
        case VIEW_NETWORK:
            if (g_select == 1) {
                if (g_direct_section) {
                    start_local_connection(false);
                } else {
                    app_settings_set(ReaderSetting::Offline, !reader_cloud_offline());
                }
            } else if (g_select == 2 && g_disp) {
                g_network_job = 1;
                reader_cloud_sync_all(g_disp->width(), g_disp->height());
                set_view(VIEW_NETWORK_LOG);
            } else if (g_select == 3) {
                set_view(VIEW_SYNC);
            } else if (g_select == 4) set_view(VIEW_RECENT_SYNC);
            else if (g_select == 5) open_account_view();
            else if (g_select == 6) set_view(VIEW_SYSTEM);
            else if (g_select == 7) set_view(VIEW_DEVICE_CLOUD);
            break;
        case VIEW_DEVICE_CLOUD:
            if (g_select == 1 && g_disp) {
                reader_cloud_sync_cover(g_disp->width(), g_disp->height());
                set_view(VIEW_COVER_SYNC);
            } else if (g_select == 2) {
                g_cover_alarm = false;
                set_view(VIEW_COVER_IMAGES);
            } else if (g_select == 3) {
                app_settings_set(ReaderSetting::KeepBootCover, !sysmode_keep_boot_cover());
                refresh_item_line(3);
            } else if (g_select == 4) {
                app_settings_set(ReaderSetting::SkipBootCover, !sysmode_skip_boot_cover());
                refresh_item_line(4);
            } else if (g_select == 5 || g_select == 6) {
                g_cover_preview = g_select == 5 ? CoverPurpose::Boot : CoverPurpose::Standby;
                g_cover_preview_parent_row = g_select;
                set_view(VIEW_ALARM_PREVIEW);
            }
            break;
        case VIEW_COVER_SYNC:
            if(g_select == 1 && g_disp && !reader_cloud_busy()) {
                reader_cloud_sync_cover(g_disp->width(),g_disp->height());
                g_track_sync_result = true;
                refresh_cloud_area();
            }
            break;
        case VIEW_TIMING:
            if(g_select==1){app_settings_set(ReaderSetting::AlarmEnabled,!reader_alarm_local_enabled());refresh_partial_page();}
            else if(g_select==2){g_network_job=4;reader_cloud_sync_alarm(g_disp->width(),g_disp->height());set_view(VIEW_NETWORK_LOG);}
            else if (g_select == 3) { g_cover_alarm = true; set_view(VIEW_COVER_IMAGES); }
            else if (g_select >= 4) {
                const auto config = reader_alarm_config();
                g_cover_preview = boot_cover_alarm_purpose(g_select == 4 ? 0 : config.alarms[g_select - 5].cover_id);
                g_cover_preview_parent_row = g_select;
                set_view(VIEW_ALARM_PREVIEW);
            }
            break;
        case VIEW_ALARM_PREVIEW: break;
        case VIEW_NETWORK_LOG:
            if(!reader_cloud_busy()){
                if(g_network_job==1&&g_disp)reader_cloud_sync_all(g_disp->width(),g_disp->height());
                else if(g_network_job==2)reader_cloud_sync_incremental();
                else if(g_network_job==3){set_view(VIEW_SYNC_FULL_CONFIRM);break;}
                else if(g_network_job==4)reader_cloud_sync_alarm(g_disp->width(),g_disp->height());
                else if(g_network_job==6)reader_cloud_sync_normal();
                else if(g_network_job==5){set_view(VIEW_SYNC_DOWNLOAD_CONFIRM);break;}
                g_track_sync_result = true;
                refresh_partial_page();
            }break;
        case VIEW_SYNC_REPORT:if(g_select==1)set_view(VIEW_NETWORK_LOG);break;
        case VIEW_RECENT_SYNC:case VIEW_BOOK_SYNC_DETAIL:break;
        case VIEW_BOOK_SYNC_LIST:g_compare_index=g_select-1;set_view(VIEW_BOOK_SYNC_DETAIL);break;
        case VIEW_SCHEDULE: reader_cloud_sync_alarm(g_disp->width(),g_disp->height());refresh_partial_page();break;
        case VIEW_CARD_RESET: reader_cloud_reset_card();refresh_partial_page();break;
        case VIEW_STORAGE:
            if(g_select==4){set_view(VIEW_CARD_RESET);break;}
            if (reader_cloud_busy() || reader_document_is_open()) break;
            if (g_reader_cleanup_confirm != g_select) {
                g_reader_cleanup_result = -1;
                g_reader_cleanup_confirm = g_select;
            } else {
                bool ok = true;
                if (g_select == 1) ok = reader_storage_clear_caches(false);
                else if (g_select == 5) ok = reader_storage_clear_caches(true);
                else if (g_select == 6 || g_select == 7) ok = reader_storage_clear_reading_data(g_select == 7);
                else if (g_select == 2) ok = img_clear_all_gallery_caches();
                else ok = page_screenshot_clear_all();
                g_reader_cleanup_confirm = -1;
                g_reader_cleanup_result = g_select;
                g_reader_cleanup_result_ok = ok;
            }
            refresh_item_line(g_select);
            break;
        case VIEW_ACCOUNT:
            if (g_select == 1) {
                if (reader_cloud_configured() && reader_cloud_bound()) open_choice_panel(VIEW_UNBIND, 1);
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
            if (g_select == 1) set_view(VIEW_READING_STATS);
            else {
                const auto setting = g_select == 2 ? ReaderSetting::DailyStats : ReaderSetting::HideShortRecords;
                app_settings_set(setting, !app_settings_value(setting));
                refresh_item_line(g_select);
            }
            break;
        case VIEW_SYNC:
            if (g_select == 1) {
                g_network_job = 2;
                reader_cloud_sync_incremental();
                set_view(VIEW_NETWORK_LOG);
            } else if (g_select == 2) {
                app_settings_set(ReaderSetting::AutoSync, !g_sync_enabled);
                refresh_item_line(2);
            } else set_view(VIEW_SYNC_ADVANCED);
            break;
        case VIEW_SYNC_ADVANCED:
            if (g_select == 1) {
                if (!reader_cloud_busy()) set_view(VIEW_BOOK_SYNC_LIST);
            } else if (g_select == 2) {
                g_network_job = 6;
                reader_cloud_sync_normal();
                set_view(VIEW_NETWORK_LOG);
            } else if (g_select == 3) set_view(VIEW_SYNC_FULL_CONFIRM);
            else if (g_select == 4) set_view(VIEW_SYNC_DOWNLOAD_CONFIRM);
            break;
        case VIEW_SYNC_CONFLICT:
            g_network_job = 6;
            reader_cloud_resolve_conflict(g_select);
            set_view(VIEW_NETWORK_LOG);
            break;
        case VIEW_SYNC_DOWNLOAD_CONFIRM:g_network_job=5;reader_cloud_download();set_view(VIEW_NETWORK_LOG);break;
        case VIEW_SYNC_FULL_CONFIRM:g_network_job=3;reader_cloud_sync(true);set_view(VIEW_NETWORK_LOG);break;
        case VIEW_COVER_IMAGES:
            if(!reader_cloud_busy()){
                const int options=int(CoverImageOption::Count),selected=g_select-1;
                if(selected==options*boot_cover_image_count(g_cover_alarm))
                    boot_cover_reset_image_options(g_cover_alarm);
                else if(!boot_cover_toggle_image_option(g_cover_alarm,selected/options,
                            static_cast<CoverImageOption>(selected%options)))
                    Serial.println("cover: local image setting save failed");
                refresh_partial_page();
            }break;
        case VIEW_SYSTEM:
            if (g_select == 3) set_view(VIEW_TIMING);
            else if (g_select == 2) {
                int selected = 1;
                for (int i = 0; i < SLEEP_TIMEOUT_COUNT; ++i)
                    if (SLEEP_TIMEOUT_MINUTES[i] == power_sleep_timeout_minutes()) selected = i + 1;
                set_view(VIEW_SLEEP_TIMEOUT, selected);
            }
            else {
                app_settings_set(ReaderSetting::AutoSleep, !power_auto_sleep_enabled());
                refresh_item_line(1);
            }
            break;
        case VIEW_READER:
            if (g_select == 1) open_choice_panel(VIEW_FOOTER_RIGHT, (int)g_footer_right);
            else if (g_select == 2) open_choice_panel(VIEW_FOOTER_CENTER, (int)g_footer_center);
            else if (g_select == 3) open_choice_panel(VIEW_FOOTER_CENTER_FORMAT, g_footer_center_percent);
            else if (g_select == 4) open_choice_panel(VIEW_FOOTER_BATTERY, g_footer_battery_voltage);
            else if (g_select == 5) open_choice_panel(VIEW_FONT, g_font_pair);
            else if (g_select == 6) set_view(VIEW_PRIVACY);
            else if (g_select == 7) set_view(VIEW_STORAGE);
            else if (g_select == 8) {
                save_toggle("table_enhance", g_reader_table_enhancement,
                            !g_reader_table_enhancement);
                refresh_item_line(8);
            }
            break;
        case VIEW_SLEEP_TIMEOUT:
            if (g_select > 0) {
                app_settings_set(ReaderSetting::SleepMinutes, SLEEP_TIMEOUT_MINUTES[g_select - 1]);
            }
            set_view(VIEW_SYSTEM, 2);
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
            app_settings_set(ReaderSetting::FooterRight, g_select);
            close_choice_panel();
            break;
        case VIEW_FOOTER_CENTER:
            app_settings_set(ReaderSetting::FooterCenter, g_select);
            close_choice_panel();
            break;
        case VIEW_FOOTER_CENTER_FORMAT:
            app_settings_set(ReaderSetting::FooterCenterFormat, g_select);
            close_choice_panel();
            break;
        case VIEW_FOOTER_BATTERY:
            app_settings_set(ReaderSetting::FooterBattery, g_select);
            close_choice_panel();
            break;
        case VIEW_FONT:
            app_settings_set(ReaderSetting::Font, g_select);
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
                app_settings_set(ReaderSetting::GalleryNames, !g_gallery_show_filename);
                refresh_item_line(4);
            } else if (g_select == 5) {
                app_settings_set(ReaderSetting::GalleryDither, !g_gallery_fs_dither);
                refresh_item_line(5);
            } else if (g_select == 6) {
                app_settings_set(ReaderSetting::GalleryRefreshThumbnails, !g_gallery_update_thumbnail_on_edit);
                refresh_item_line(6);
            } else {
                img_clear_all_gallery_caches();
                refresh_item_line(7);
            }
            break;
        case VIEW_GALLERY_TYPE:
            app_settings_set(ReaderSetting::GalleryLayout, g_select);
            close_choice_panel();
            break;
        case VIEW_GALLERY_GRAY:
            app_settings_set(ReaderSetting::GalleryLinear, g_select == 0);
            close_choice_panel();
            break;
        case VIEW_GALLERY_SIZE:
            app_settings_set(ReaderSetting::GalleryFullscreen, g_select == 1);
            close_choice_panel();
            break;
        case VIEW_FOLDER:
            if (g_direct_section) return true;
            set_view(VIEW_ROOT);
            break;
        case VIEW_MISC: set_view(VIEW_ROOT); break;
        case VIEW_DEBUG:
            if (g_select == 0) set_view(VIEW_ROOT);
            else if (g_select == 1) set_view(VIEW_DEBUG_GRAYSCALE);
            else if (g_select == 3) set_view(VIEW_DEBUG_THIN_LINES);
            else if (reader_alarm_set_test_enabled(!reader_alarm_test_enabled())) {
                sysmode_alarm_reconfigure();
                refresh_item_line(g_select);
            }
            break;
        case VIEW_DEBUG_GRAYSCALE:
            set_view(VIEW_DEBUG);
            break;
        case VIEW_DEBUG_THIN_LINES:
            return app_settings_back();
    }
    return false;
}

void app_settings_poll() {
    network_time_poll();
    reader_cloud_poll();
    reader_weather_poll();
    if (g_track_sync_result && !reader_cloud_busy()) {
        g_track_sync_result = false;
        snprintf(g_last_sync_status, sizeof(g_last_sync_status), "%s", reader_cloud_message());
        if (g_view == VIEW_RECENT_SYNC && g_disp) refresh_partial_page();
    }
    if (reader_cloud_take_report_ready() && g_disp && g_view == VIEW_NETWORK_LOG &&
        app_get_mode() == APP_MODE_SET) set_view(VIEW_SYNC_REPORT);
    const bool portal_open = g_view == VIEW_NETWORK_TRANSFER;
    if (reader_cloud_conflict_pending() && g_view != VIEW_SYNC_CONFLICT && !portal_open &&
        !reader_document_is_open() && g_disp && app_get_mode() != APP_MODE_IMAGE) {
        if (app_get_mode() != APP_MODE_SET) {
            g_direct_section = true;
            app_set_mode(APP_MODE_SET);
        }
        set_view(VIEW_SYNC_CONFLICT);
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
        if(changed&&g_disp&&(g_view==VIEW_CARD_RESET||g_view==VIEW_SCHEDULE))refresh_partial_page();
        if(g_disp&&(g_view==VIEW_NETWORK_LOG))refresh_cloud_area();
        if(g_disp&&g_view==VIEW_NETWORK&&!reader_cloud_busy()){g_has_uploads=reader_cloud_has_local_changes();refresh_partial_page();}
        if (g_disp && g_view == VIEW_COVER_SYNC) refresh_cloud_area();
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
    if (local_network::poll() && g_disp) {
        if (g_view == VIEW_ACCOUNT) {
            update_account_wifi();
            refresh_item_line(4);
        } else if (g_view == VIEW_NETWORK_TRANSFER) {
            update_portal_log(local_network::status());
            refresh_wifi_area();
        }
    }
}

ReaderFooterRightMode app_settings_footer_right_mode() { return g_footer_right; }
ReaderFooterCenterMode app_settings_footer_center_mode() { return g_footer_center; }
int app_settings_reader_body_font_size() { return READER_BODY_FONT_PX; }
int app_settings_reader_heading_font_size() { return READER_TITLE_FONT_PX; }
bool app_settings_reader_table_enhancement() { return g_reader_table_enhancement; }
int app_settings_gallery_display_type() { return g_gallery_type; }
bool app_settings_gallery_show_filename() { return g_gallery_show_filename; }
bool app_settings_gallery_default_linear_gray() { return g_gallery_linear_gray; }
bool app_settings_gallery_default_fullscreen() { return g_gallery_fullscreen; }
bool app_settings_gallery_floyd_steinberg() { return g_gallery_fs_dither; }
bool app_settings_gallery_update_thumbnail_on_edit() {
    return g_gallery_update_thumbnail_on_edit;
}

bool app_settings_apply_reader_fonts() {
    if (utf8font_font_height(UTF8FONT_BODY) != READER_BODY_FONT_PX &&
        !utf8font_init("/sdcard/font/default_font_80.fdx", "/sdcard/font/default_font_80.fnt"))
        return false;
    utf8font_select_font(UTF8FONT_BODY);
    return utf8font_load_reader_small();
}

bool app_settings_daily_stats_enabled() { return g_daily_stats_enabled; }

bool app_settings_sync_enabled() { return g_sync_enabled; }

uint8_t app_settings_value(ReaderSetting setting) {
    switch (setting) {
        case ReaderSetting::Font: return g_font_pair;
        case ReaderSetting::FooterRight: return g_footer_right;
        case ReaderSetting::FooterCenter: return g_footer_center;
        case ReaderSetting::FooterCenterFormat: return g_footer_center_percent;
        case ReaderSetting::FooterBattery: return g_footer_battery_voltage;
        case ReaderSetting::GalleryLayout: return g_gallery_type;
        case ReaderSetting::GalleryLinear: return g_gallery_linear_gray;
        case ReaderSetting::GalleryFullscreen: return g_gallery_fullscreen;
        case ReaderSetting::GalleryNames: return g_gallery_show_filename;
        case ReaderSetting::GalleryDither: return g_gallery_fs_dither;
        case ReaderSetting::GalleryRefreshThumbnails: return g_gallery_update_thumbnail_on_edit;
        case ReaderSetting::DailyStats: return g_daily_stats_enabled;
        case ReaderSetting::HideShortRecords: return g_hide_short_records;
        case ReaderSetting::AutoSync: return g_sync_enabled;
        case ReaderSetting::AutoSleep: return power_auto_sleep_enabled();
        case ReaderSetting::SleepMinutes: return power_sleep_timeout_minutes();
        case ReaderSetting::KeepBootCover: return sysmode_keep_boot_cover();
        case ReaderSetting::SkipBootCover: return sysmode_skip_boot_cover();
        case ReaderSetting::AlarmEnabled: return reader_alarm_local_enabled();
        case ReaderSetting::Offline: return reader_cloud_offline();
    }
    return 0;
}

ReaderSettingResult app_settings_set(ReaderSetting setting, uint8_t value) {
    using Result = ReaderSettingResult;
    uint8_t maximum = 1;
    switch (setting) {
        case ReaderSetting::Font:
        case ReaderSetting::FooterRight:
        case ReaderSetting::GalleryLayout: maximum = 2; break;
        case ReaderSetting::FooterCenter: maximum = READER_FOOTER_CENTER_BOOK_PAGES; break;
        case ReaderSetting::SleepMinutes:
            if (normalize_sleep_timeout(value) != value) return Result::Invalid;
            maximum = value;
            break;
        default: break;
    }
    if (value > maximum) return Result::Invalid;
    if (app_settings_value(setting) == value) return Result::Saved;
    bool saved = false;
    switch (setting) {
        case ReaderSetting::Font:
            if ((saved = persist("font_pair", value))) g_font_pair = value;
            break;
        case ReaderSetting::FooterRight:
            if ((saved = persist("foot_right", value))) g_footer_right = static_cast<ReaderFooterRightMode>(value);
            break;
        case ReaderSetting::FooterCenter:
            if ((saved = persist("foot_page_mode", value)))
                g_footer_center = static_cast<ReaderFooterCenterMode>(value);
            break;
        case ReaderSetting::FooterCenterFormat:
            saved = save_toggle("foot_page_pct", g_footer_center_percent, value);
            break;
        case ReaderSetting::FooterBattery:
            saved = save_toggle("foot_bat_volt", g_footer_battery_voltage, value);
            break;
        case ReaderSetting::GalleryLayout:
            if ((saved = persist("gallery_type", value))) g_gallery_type = value;
            break;
        case ReaderSetting::GalleryLinear:
            saved = save_toggle("gallery_linear", g_gallery_linear_gray, value);
            if (saved) img_clear_all_gallery_caches();
            break;
        case ReaderSetting::GalleryFullscreen:
            saved = save_toggle("gallery_full", g_gallery_fullscreen, value);
            break;
        case ReaderSetting::GalleryNames:
            saved = save_toggle("gallery_name", g_gallery_show_filename, value);
            break;
        case ReaderSetting::GalleryDither:
            saved = save_toggle("gallery_fs", g_gallery_fs_dither, value);
            if (saved) img_clear_all_gallery_caches();
            break;
        case ReaderSetting::GalleryRefreshThumbnails:
            saved = save_toggle("gal_thumb_edit", g_gallery_update_thumbnail_on_edit, value);
            break;
        case ReaderSetting::DailyStats:
            saved = save_toggle("daily_stats", g_daily_stats_enabled, value);
            break;
        case ReaderSetting::HideShortRecords:
            saved = save_toggle("hide_short", g_hide_short_records, value);
            break;
        case ReaderSetting::AutoSync:
            saved = save_toggle("sync_reading", g_sync_enabled, value);
            break;
        case ReaderSetting::AutoSleep:
            saved = g_prefs_ready && g_prefs.putBool("auto_sleep", value) == 1;
            if (saved) power_set_auto_sleep_enabled(value);
            break;
        case ReaderSetting::SleepMinutes:
            if ((saved = persist("sleep_minutes", value))) power_set_sleep_timeout_minutes(value);
            break;
        case ReaderSetting::KeepBootCover:
            saved = sysmode_set_keep_boot_cover(value);
            break;
        case ReaderSetting::SkipBootCover:
            saved = sysmode_set_skip_boot_cover(value);
            break;
        case ReaderSetting::AlarmEnabled:
            saved = reader_alarm_set_local_enabled(value);
            if (saved) sysmode_alarm_reconfigure();
            break;
        case ReaderSetting::Offline:
            if (value && reader_cloud_busy()) return Result::Busy;
            saved = reader_cloud_set_offline(value);
            break;
    }
    if (saved && (setting == ReaderSetting::FooterCenter ||
                  setting == ReaderSetting::FooterCenterFormat ||
                  setting == ReaderSetting::FooterBattery)) {
        reader_txt_invalidate_pre_render();
        reader_document_invalidate_current_frame();
    }
    return saved ? Result::Saved : Result::StorageError;
}
