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
    code += module("app_gallery", between(s,"struct GalleryEntry", "void configure_layout()"),
        "configure_layout screen_w screen_h mode thumbnail_mode columns rows per_page thumb_w thumb_h title_h col_gap row_step card_x card_y total_pages fit_ellipsis draw_footer draw_header draw_folder draw_text_page selection_bounds draw_selection")
    s = source("app_launcher")
    code += module("app_launcher", between(s,"static FASTEPD*", "static int launcher_item_height"),
        "launcher_item_height launcher_icon_size launcher_item_x launcher_first_y launcher_item_y draw_selection_frame draw_launcher")
    s = source("app_reader_txt_set")
    code += module("app_reader_txt_set", between(s,"static const char* kItems", "static void refresh_full();"),
        "scr_w scr_h scr_buf item_y bar_w bar_h bar_x bar_y draw_bar bookmark_x bookmark_top bookmark_y bookmark_bar_w bookmark_bar_x bookmark_line_x action_x action_left bookmark_value_right bookmark_field_w bookmark_value_left bookmark_is_current action_right toc_rows toc_text_x toc_row_y toc_bar_x fit_toc_text draw_toc_bar toc_page_right toc_return_hint toc_return_left toc_header_current_x toc_header_number_w toc_header_slash_x toc_header_total_x toc_header_range_x draw_toc_current_index draw_toc_header draw_toc_footer render_toc draw_bookmark_bar render_bookmark_panel render_bookmark_action render_footer render_list")
    s = source("app_reader_menu")
    code += module("app_reader_menu", between(s,"static FASTEPD*", "// 左侧光标"),
        "bar_x bar_w list_text_x bar_y draw_bar format_size fit_text_ellipsis scr_w scr_h scr_buf render_list menu_reader_init menu_reader_total_pages")
    s = source("app_settings")
    globals_ = between(s,"enum View", "FASTEPD* g_disp") + 'FASTEPD* g_disp=nullptr; bool g_wifi_enabled=true;\n'
    globals_ += between(s,"int g_x", "void release_daily_records()")
    globals_ += between(s,"ReaderFooterRightMode g_footer_right", "bool g_wifi_debug_pending")
    code += module("app_settings", globals_,
        "format_duration format_reading_day title item_count item_text row_stride rows_per_page row_y network_content_left network_content_right bar_w bar_x choice_panel choice_parent panel_x panel_top selection_bar_x selection_y draw_bar draw_binding_qr draw_wrapped_text draw_wrapped_row render",
        'void draw_qr_text(const char*,int x,int y,int m){g_disp->drawRect(x-4*m,y-4*m,33*m,33*m,0);}')
    s = source("app_file_set")
    code += module("app_file_set", between(s,"enum Item", "void render_confirm_panel();"),
        "screen_w screen_h bar_x bar_w item_y info_left info_top info_bottom thumbnail_frame_left thumbnail_frame_top thumbnail_frame_width thumbnail_frame_height confirm_top is_epub draw_bar fit_text_ellipsis measure_text_safe draw_footer draw_wrapped_text draw_labeled_value render_menu_items render_menu render_thumbnail render_info_panel render_confirm_panel file_set_init",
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
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    cpp = OUT / "ui_host.cpp"
    cpp.write_text(generate(), encoding="utf-8")
    exe = OUT / "ui_host.exe"
    qr_dir = ROOT / ".pio/libdeps/esp32s3-n16r8/QRCode/src"
    qr_obj = OUT / "qrcode.o"
    subprocess.run(["gcc", "-std=c99", "-O1", "-I" + str(qr_dir), "-c", str(qr_dir / "qrcode.c"), "-o", str(qr_obj)], check=True)
    subprocess.run(["g++", "-std=c++17", "-O1", "-Isrc", "-Itool/ui_simulator", "-I" + str(qr_dir), str(cpp), str(qr_obj), "-o", str(exe)], cwd=ROOT, check=True)
    result = subprocess.run([str(exe), str(Path(args.font_dir).resolve()), str(OUT)], cwd=ROOT)
    previews = []
    for pgm in sorted(OUT.glob("*.pgm")):
        im = Image.open(pgm).convert("RGB")
        im.save(pgm.with_suffix(".png"))
        im.thumbnail((280, 374))
        tile = Image.new("RGB", (300, 410), "#dddddd")
        tile.paste(im, ((300-im.width)//2, 28))
        ImageDraw.Draw(tile).text((8, 6), pgm.stem, fill="black")
        previews.append(tile)
    for group in range(0, len(previews), 12):
        tiles = previews[group:group+12]
        sheet = Image.new("RGB", (1200, 410*((len(tiles)+3)//4)), "white")
        for i,tile in enumerate(tiles): sheet.paste(tile, ((i%4)*300,(i//4)*410))
        sheet.save(OUT / f"contact-{group//12+1}.png")
    settings = ["设置首页", "网络传输", "系统设置", "联网", "阅读器设置", "阅读统计", "阅读详情",
                "页脚右侧选项", "页脚中间选项", "字体选择", "图库设置", "图库显示类型",
                "图库灰阶类型", "图库图片大小", "文件夹设置", "其他设置", "调试"]
    titles = {"launcher": "主菜单", "bookshelf": "书架 · 长文字封面", "bounded-name": "长名称边界测试",
              "file-browser-shift": "文件浏览器 · 长路径与 SHIFT", "file-info": "文件信息",
              "file-confirm-6": "清除截图确认", "file-confirm-7": "完全删除确认", "loading": "加载提示 · 长名称",
              "loading-contrast": "加载提示 · 深浅底图反色"}
    titles.update({f"gallery-{i}": f"图库 · {name}" for i, name in enumerate(["文字", "小图", "大图"])})
    titles.update({f"reader-menu-{i}": name for i, name in enumerate(["阅读菜单", "书签", "书签操作", "目录"])})
    titles.update({f"image-settings-{i}": f"图片设置 · {name}" for i, name in enumerate(["主列表", "角度", "灰阶", "大小", "抖动", "删除"])})
    titles.update({f"settings-{i}": name for i, name in enumerate(settings)})
    manifest = [{"id": key, "title": title} for key, title in titles.items()]
    viewer = (HERE / "viewer.html").read_text(encoding="utf-8")
    (OUT / "index.html").write_text(viewer.replace("__SCENES__", json.dumps(manifest, ensure_ascii=False)), encoding="utf-8")
    print(f"Rendered {len(previews)} screens to {OUT}")
    clipped = []
    for row in (OUT / "text-trace.tsv").read_text(encoding="utf-8").splitlines():
        cells = row.split("\t")
        if len(cells) == 8 and cells[6] == "1" and int(cells[5]) > int(cells[3]) - int(cells[1]):
            clipped.append(row)
    print(f"Unexpected single-line clipping: {len(clipped)}")
    assert not clipped, "\n".join(clipped)
    result.check_returncode()


if __name__ == "__main__":
    main()
