"""Compile the firmware's UI functions on the host, using its bitmap fonts.

No SD writes, network, image decoding or panel I/O. Extracted C++ bodies are
compiled unchanged, apart from tracing draw calls.
Usage: python tool/ui_simulator/run.py [--font-dir tool/SD_MIN/font]
"""
import argparse
import json
import re
import subprocess
from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
OUT = HERE / "output"
PANELS = {"ED115OC1": (2070, 2760), "ED103TC2": (1404, 1872)}


def source(name):
    return (ROOT / "src" / (name + ".cpp")).read_text(encoding="utf-8-sig")


def function(text, name):
    match = re.search(r"^[^\n;{}]*\b" + name + r"\s*\([^;{}]*\)\s*\{", text, re.M)
    if not match:
        raise ValueError("Missing function: " + name)
    depth = 1
    # Skip strings/comments so braces in a label cannot end a function.
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/|[{}]', text[match.end():]):
        if token[0] == "{":
            depth += 1
        elif token[0] == "}":
            depth -= 1
        if not depth:
            return text[match.start():match.end()+token.end()]
    raise ValueError("Unclosed function: " + name)


def between(text, start, end):
    return text[text.index(start):text.index(end)]


def module(name, globals_, names, extra=""):
    text = source(name)
    bodies = [function(text, n) for n in names.split()]
    prototypes = "\n".join(b[:b.index("{")] + ";" for b in bodies)
    return "namespace " + name + " {\n" + globals_ + "\n" + prototypes + "\n" + extra + "\n" + "\n".join(bodies) + "\n}\n"


def generate():
    code = '#include "host.h"\n#include "qrcode.h"\n#include "reader_cloud_protocol.h"\n'
    font = re.sub(r'^#include[^\n]*', '', source("utf8font"), flags=re.M)
    code += font
    code += '\n#define utf8font_drawSingleLine_buf trace_single\n#define utf8font_drawSentance_buf trace_sentence\n'
    s = source("app_bookshelf")
    code += module("app_bookshelf", between(s,"enum Focus", "void configure_layout()") + '\nconst char* kTabLabels[]={"待看","书架","完成"};',
        "configure_layout screen_w screen_h col_gap card_x card_y slot_count tab_strip_right tab_width tab_left tab_center tab_strip_bottom fit_ellipsis draw_cover_name draw_add_file_card draw_tabs draw_back_row format_opened_ago draw_footer draw_focus draw_page_4bpp",
        'void draw_cover(const BookEntry& b,int x,int y){draw_cover_name(b,x,y);g_disp->drawRect(x,y,kCoverW,kCoverH,0);}')
    s = source("app_gallery")
    code += module("app_gallery", between(s,"struct GalleryEntry", "void configure_layout()") +
        between(s,"constexpr int kMinColumnGap", "int thumb_w()"),
        "configure_layout screen_w screen_h mode thumbnail_mode columns rows per_page thumb_w thumb_h title_h col_gap row_step card_x card_y total_pages fit_ellipsis draw_footer draw_header draw_folder draw_text_page selection_bounds draw_selection")
    s = source("app_launcher")
    code += module("app_launcher", between(s,"static FASTEPD*", "static int launcher_item_height"),
        "launcher_item_height launcher_icon_size launcher_item_x launcher_first_y launcher_item_y draw_selection_frame bmp_u32 launcher_icon_names launcher_icon_pixels draw_launcher_icon draw_launcher")
    s = source("app_reader_txt_set")
    code += module("app_reader_txt_set", between(s,"static const char* kItems", "static void refresh_full();"),
        "scr_w scr_h scr_buf item_y bar_w bar_h bar_x bar_y draw_bar bookmark_x bookmark_top bookmark_y bookmark_bar_w bookmark_bar_x bookmark_line_x action_x action_left bookmark_value_right bookmark_field_w bookmark_value_left bookmark_is_current action_right toc_rows toc_text_x toc_row_y toc_bar_x fit_toc_text draw_toc_bar toc_page_right toc_return_hint toc_return_left toc_header_current_x toc_header_number_w toc_header_slash_x toc_header_total_x toc_header_range_x draw_toc_current_index draw_toc_header draw_toc_footer render_toc draw_bookmark_bar render_bookmark_panel render_bookmark_action render_footer render_list")
    s = source("app_reader_menu")
    code += module("app_reader_menu", between(s,"static FASTEPD*", "// 左侧光标"),
        "bar_x bar_w list_text_x bar_y draw_bar format_size fit_text_ellipsis scr_w scr_h scr_buf render_list menu_reader_init menu_reader_total_pages")
    s = source("app_settings")
    globals_ = between(s,"enum View", "FASTEPD* g_disp") + 'FASTEPD* g_disp=nullptr;\n'
    globals_ += between(s,"bool g_transfer_prefer_hotspot", "int g_x")
    globals_ += between(s,"int g_x", "void release_daily_records()")
    globals_ += between(s,"ReaderFooterRightMode g_footer_right", "const char* title()")
    code += module("app_settings", globals_,
        "format_duration format_reading_day title item_count item_text row_stride rows_per_page row_y update_portal_log portal_top portal_bottom portal_divider_y portal_divider_inset bar_w bar_x choice_panel choice_parent panel_x panel_top selection_bar_x selection_y draw_bar partial_logical_x draw_network_qr draw_wrapped_text draw_wrapped_row draw_network_log draw_network_qr_panel draw_portal_steps render refresh_wifi_area")
    code += """uint8_t app_settings_value(ReaderSetting setting) {
    assert(setting == ReaderSetting::FooterBattery);
    return app_settings::g_footer_battery_voltage;
}
"""
    sysmode = source("sysmode")
    code += "\n".join(function(sysmode, name) for name in
                      ("sysmode_battery_percent_from_mv", "sysmode_format_footer_battery"))
    code += "\n"
    s = source("app_file_set")
    code += module("app_file_set", between(s,"enum Item", "void render_confirm_panel();"),
        "screen_w screen_h bar_x bar_w item_y info_left info_top info_bottom thumbnail_frame_left thumbnail_frame_top thumbnail_frame_width thumbnail_frame_height confirm_right confirm_top is_epub draw_bar draw_footer draw_wrapped_text draw_labeled_value render_menu_items render_menu render_thumbnail render_info_panel render_confirm_panel file_set_init",
        'constexpr int kThumbnailFrame=2;')
    s = source("app_image_set")
    globals_ = between(s,"enum View", "void configure_layout()")
    globals_ = globals_.replace("Preferences g_prefs;", "")
    code += module("app_image_set", globals_,
        "configure_layout preview_x preview_y panel count bar_w bar_x row_y label draw_bar fit_ellipsis format_file_size draw_image_info draw_controls draw_screen",
        'void draw_preview(){g_disp->drawRect(preview_x(),preview_y(),kPreviewW,kPreviewH,0);}')
    s = source("loading_ui")
    code += module("loading_ui", between(s,"FASTEPD* g_disp", "const char* title_for"),
        "title_for basename_of draw_long_page")
    code += (HERE / "scenarios.cpp").read_text(encoding="utf-8")
    return code


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--font-dir", default=str(ROOT / "tool/SD_MIN/font"))
    parser.add_argument("--ui-assets", type=Path, default=ROOT / "tmp/ui_assets.bin")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    cpp = OUT / "ui_host.cpp"
    cpp.write_text(generate(), encoding="utf-8")
    exe = OUT / "ui_host.exe"
    qr_dir = ROOT / ".pio/libdeps/esp32s3-n16r8/QRCode/src"
    qr_obj = OUT / "qrcode.o"
    subprocess.run(["gcc", "-std=c99", "-O1", "-I" + str(qr_dir), "-c", str(qr_dir / "qrcode.c"), "-o", str(qr_obj)], check=True)
    subprocess.run(["g++", "-std=c++17", "-O1", "-Isrc", "-Itool/ui_simulator", "-I" + str(qr_dir), str(cpp), str(qr_obj), "-o", str(exe)], cwd=ROOT, check=True)
    font_dir = Path(args.font_dir).resolve()
    panel_scenes = [render_panel(exe, font_dir, args.ui_assets.resolve(), panel, size)
                    for panel, size in PANELS.items()]
    assert all(scenes == panel_scenes[0] for scenes in panel_scenes), "Panel scene sets differ"
    settings = ["设置首页", "本地连接", "闹钟与休眠", "阅读器设置", "阅读统计", "阅读详情",
                "页脚右侧选项", "页脚中间选项", "页脚中间格式选项", "电量显示选项", "阅读字号",
                "图库设置", "图库列表样式",
                "图片灰阶方案", "图库默认大小", "文件夹设置", "其他设置", "高级", "账号", "取消绑定",
                "阅读记录", "阅读同步选项", "灰阶测试", "定时息屏", "同步",
                "开机与待机", "闹钟", "同步开机封面", "开机封面图片", "手机端定时配置", "存储管理"]
    titles = {"launcher": "主菜单", "bookshelf": "书架 · 长文字封面", "bounded-name": "长名称边界测试",
              "file-browser-shift": "文件浏览器 · 长路径与 SHIFT", "file-info": "文件信息",
              "file-confirm-6": "清除截图确认", "file-confirm-7": "完全删除确认", "loading": "加载提示 · 长名称",
              "loading-contrast": "加载提示 · 深浅底图上的白边", "loading-sync": "加载提示 · 阅读同步",
              "sync-advanced": "高级同步", "transfer-menu": "传书与同步", "transfer-starting": "本地连接启动",
              "transfer-hotspot-ready": "热点网页就绪", "transfer-hotspot-interrupted": "热点传输中断",
              "network-log-full": "同步日志 · 写满一页", "network-log-next": "同步日志 · 清页后继续",
              "transfer-log-full": "本地连接 · 写满一页", "transfer-log-next": "本地连接 · 清页后继续",
              "wifi-connecting": "Wi-Fi 正在连接", "wifi-timeout": "Wi-Fi 连接超时",
              "sleep-timeout": "息屏时长", "sleep-timeout-paused": "息屏时长 · 已暂停",
              "reader-sleep": "定时设置", "reader-sleep-paused": "定时设置 · 已暂停"}
    titles.update({f"gallery-{i}": f"图库 · {name}" for i, name in enumerate(["文字", "小图", "大图"])})
    titles.update({f"reader-menu-{i}": name for i, name in enumerate(["阅读菜单", "书签", "书签操作", "目录"])})
    titles.update({f"image-settings-{i}": f"图片设置 · {name}" for i, name in enumerate(["主列表", "角度", "灰阶", "大小", "抖动", "删除"])})
    titles.update({f"settings-{i}": name for i, name in enumerate(settings)})
    titles.update({f"storage-confirm-{i}": f"存储清理确认 {i}" for i in range(1, 4)})
    manifest = [{"id": key, "title": titles.get(key, key)} for key in panel_scenes[0]]
    viewer = (HERE / "viewer.html").read_text(encoding="utf-8")
    viewer = viewer.replace("__SCENES__", json.dumps(manifest, ensure_ascii=False))
    viewer = viewer.replace("__PANELS__", json.dumps(PANELS))
    (OUT / "index.html").write_text(viewer, encoding="utf-8")


def render_panel(exe, font_dir, assets, panel, size):
    out = OUT / panel
    out.mkdir(exist_ok=True)
    print(f"{panel} ({size[0]} × {size[1]})", flush=True)
    subprocess.run([str(exe), str(font_dir), str(out), *map(str, size), str(assets)], cwd=ROOT, check=True)
    clipped = []
    for row in (out / "text-trace.tsv").read_text(encoding="utf-8").splitlines():
        cells = row.split("\t")
        if len(cells) == 8 and cells[6] == "1" and int(cells[5]) > int(cells[3]) - int(cells[1]):
            clipped.append(row)
    print(f"Unexpected single-line clipping: {len(clipped)}")
    assert not clipped, "\n".join(clipped)
    frames = (out / "frames.txt").read_text(encoding="utf-8").splitlines()
    scenes = [frame.split("-", 1)[1] for frame in frames if frame.startswith("60-")]
    assert scenes and len(set(scenes)) == len(scenes), f"{panel}: invalid scene list"
    assert set(frames) == {f"{font}-{scene}" for font in (60, 80) for scene in scenes}
    for group in range(0, len(frames), 12):
        batch = frames[group:group+12]
        sheet = Image.new("RGB", (1200, 410*((len(batch)+3)//4)), "#dddddd")
        draw = ImageDraw.Draw(sheet)
        for i, frame in enumerate(batch):
            x, y = (i % 4)*300, (i // 4)*410
            with Image.open(out / f"{frame}.pgm") as im:
                assert im.size == size, f"{panel}: {frame} has size {im.size}"
                im.save(out / f"{frame}.png")
                im.thumbnail((280, 374))
                sheet.paste(im, (x+(300-im.width)//2, y+28))
            draw.text((x+8, y+6), frame, fill="black")
        sheet.save(out / f"contact-{group//12+1}.png")
    print(f"Rendered {len(frames)} screens to {out}")
    return scenes


if __name__ == "__main__":
    main()
