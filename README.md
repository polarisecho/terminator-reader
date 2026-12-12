# Terminator Reader

**简体中文** · [English](README.en.md)

晨昏线是基于 ESP32-S3 的电子纸阅读器。固件支持 EPUB 和 TXT 阅读、JPEG 和 PNG 图片显示、书架与书签、Wi-Fi 传书、自定义封面和闹钟。手机连上阅读器热点或同一局域网后，就能用浏览器传书和调整设置。

**设备界面目前仅有中文。** 正文支持中文、英文及其他以空格分词的字母语言混排。中文按字换行，英文等尽量保留完整单词。能显示哪些字符取决于你准备的字体。阅读器所需字体需自行提供。

[生成和安装字体](#生成和安装字体) · [本地连接](#本地连接) · [存储目录](#sdflash-和备份) · [许可证与上游项目](#许可证与上游项目)

## 生成和安装字体

首次使用要准备两组资源。TF 卡保存正文点阵和矢量字体，主板 Flash 的 `ui_assets` 分区保存常用 ASCII 字形与菜单图标。更换字体时请一起更新这两组资源。

### 1. 准备字体

在电脑上安装 Python 3、PlatformIO 和 Inkscape。将有权使用的字体文件放进仓库的 `tool/` 目录。下表是默认脚本和固件使用的文件名，可以把兼容的字体副本按这些名称放好。字体的实际格式须受转换器和 FreeType 支持，建议使用独立的静态 OTF 或 TTF 文件。

| 放在电脑上的文件 | 用途 |
| --- | --- |
| `tool/fzyx.otf` | 中文主字体，也用作混排基线 |
| `tool/systb.otf` | 中文缺字回退，建议选汉字覆盖较广的字体 |
| `tool/zilla-slab.light.ttf` | 英文和拉丁扩展字符 |
| `tool/cour.ttf` | 数字、部分字母和符号的点阵转换及回退，仅在电脑上使用 |

### 2. 生成字库并复制到 TF 卡

在仓库根目录运行以下命令。`python` 需要指向安装了 Pillow 的同一个解释器。

```powershell
python -m pip install Pillow
python tool/utf8idxfontconverter.py --use-jobs
python tool/prepare_vector_fonts.py
```

把电脑上 `tool/SD_MIN/font/` 整个文件夹复制到 TF 卡根目录。若卡上已有 `font/`，先备份，再将生成的内容合并进去。以 80 像素字号为例，卡上的路径应为 `/font/default_font_80.fdx` 和 `/font/default_font_80.fnt`。无需在卡上创建 `SD_MIN` 或 `sdcard` 目录。

默认生成 40、60、72、80、100 像素共五对 `.fdx` 索引和 `.fnt` 字形文件，并复制前三个矢量字体，合计 13 个文件。每个字号的两个文件应来自同一次转换。

### 3. 生成并写入 Flash 资源

`--use-jobs` 还会生成 `tmp/ascii-fonts/`。首次从源码构建时，先将菜单 SVG 导出为 BMP，再打包 ASCII 字形和图标。请让 `inkscape` 在 PATH 中可用，或为图标脚本添加 `--inkscape "Inkscape 命令行程序的完整路径"`。

```powershell
python tool/build_launcher_icons.py
python tool/build_ui_assets.py
```

输出文件是 `tmp/ui_assets.bin`。首次烧录时，用 USB 连接设备，先写入固件和分区表，再写入资源。下面以 ED115OC1 为例，ED103TC2 请将两条命令的环境名都换成 `esp32s3-n16r8-ed103tc2`。将 `COMx` 换成实际串口。

```powershell
pio run -e esp32s3-n16r8 -t upload --upload-port COMx
pio run -e esp32s3-n16r8 -t upload_ui_assets --upload-port COMx
```

只更新资源且设备分区表已匹配时，可直接执行第二条上传命令。更多细节见 [Flash 资源说明](docs/ui-assets.md) 和 [矢量字体回退](docs/vector-fonts.md)。

## 图片浏览与灰阶显示

把 `.jpg`、`.jpeg` 或 `.png` 文件放进 TF 卡根目录下的 `img/` 文件夹，在主菜单打开「图库」即可按文件夹浏览缩略图，选中图片后可单独查看。阅读 EPUB 时也能显示书中的插图。

图片以 16 级灰阶显示。在「图片设置」里可以旋转图片、切换原大小与全屏、选择线性或非线性色阶，并按图开启或关闭 Floyd–Steinberg 抖动。

## 硬件与显示驱动

目前固件面向 Terminator 自制主板，提供 ED115OC1 和 ED103TC2 两种屏幕的构建配置。主板设计源自 [EPDiy V7](https://github.com/vroland/epdiy-hardware/tree/main/epdiy-v7)。移植到其他 EPDiy 板卡时，请先核对引脚、屏幕参数和电源时序。

感谢 Larry Bank 的 [FastEPD](https://github.com/bitbank2/FastEPD) 和 EPDiy 社区。项目对 [FastEPD 本地副本](lib/FastEPD-1.5.2/src/) 做了较大改动，涉及板级适配、灰阶波形、局部刷新和电子纸电源管理。构建时请使用仓库中的驱动。

本仓库还包含局域网页、测试和构建工具。VP 账号网页与云端接口在独立的后端工程中维护，详见 [VP 固件对接](docs/vp-reader-firmware.md)。

## 从开机到阅读

1. [main.cpp](src/main.cpp) 的 `setup()` 调用 `t2_sys_init()`，初始化 I²C、RTC、按键、Flash UI 资源、SD 和电子纸，再初始化电源管理。
2. [sysmode.cpp](src/sysmode.cpp) 区分普通启动与 RTC 闹钟唤醒。普通启动显示自定义封面或默认标题，按键释放后进入启动菜单。未挂载 SD 时，同一操作会先重试挂载。
3. [app_reader.cpp](src/app_reader.cpp) 的 `app_reader_init()` 初始化应用，`app_handle_btn()` 按当前 `AppMode` 把按键交给菜单、书架、图库、阅读或设置。底层在慢刷新期间暂存的按键由 `app_process_captured_buttons()` 消费。
4. 打开书籍时，[reader_document.cpp](src/reader_document.cpp) 选择 TXT 或 EPUB 后端并恢复进度。EPUB 建立展开缓存、目录、注释和样式映射，正文复用 TXT 后端的分页和绘制。退出阅读时经文档层保存状态，并按设置通知云同步。
5. 主循环持续轮询按键、阅读状态、设置服务、闹钟和屏幕电源。屏幕电源收尾完成后，[power.cpp](src/power.cpp) 根据活动时间与当前页面决定是否休眠。

## 模块位置

| 要改什么 | 从哪里开始 | 主要职责 |
| --- | --- | --- |
| 启动菜单、快捷入口、四键和 SHIFT | [app_launcher.cpp](src/app_launcher.cpp)、[app_reader.cpp](src/app_reader.cpp)、[app_reader.h](src/app_reader.h) | 菜单显示、页面切换、按键分发和返回路径。系统的 `SysMode` 管开机到应用的交接，应用的 `AppMode` 管当前页面。 |
| 系统设置、菜单文字、选项默认值 | [app_settings.cpp](src/app_settings.cpp)、[app_settings.h](src/app_settings.h) | 用 `View` 区分子页。改菜单时一起核对 `item_count()`、`item_text()`、`app_settings_enter()`、`parent_view()` 和 `parent_selection()`。系统设置通过 Preferences 持久化。 |
| 书架、目录浏览、移书和删除 | [app_bookshelf.cpp](src/app_bookshelf.cpp)、[app_file_set.cpp](src/app_file_set.cpp)、[sd.cpp](src/sd.cpp) | 主／副书架及三分类、文件管理和重建索引入口。SD 模块提供挂载、卸载与目录枚举。 |
| 书封提取和缩略图 | [epub_metadata.cpp](src/epub_metadata.cpp)、[epub_zip.cpp](src/epub_zip.cpp)、[thumbnail_cache.cpp](src/thumbnail_cache.cpp) | 读取 EPUB 元数据及封面、访问 ZIP 条目、缓存失败标记，供书架和阅读后端使用。 |
| 翻页、书签、目录菜单、单本排版设置 | [reader_document.cpp](src/reader_document.cpp)、[app_reader_menu.cpp](src/app_reader_menu.cpp)、[app_reader_txt_set.cpp](src/app_reader_txt_set.cpp) | 统一文档接口、阅读时长、书签和阅读状态。菜单与排版设置通过该阅读流程触发跳转或重排。 |
| TXT 与 EPUB 的正文 | [app_reader_txt.cpp](src/app_reader_txt.cpp)、[app_reader_epub.cpp](src/app_reader_epub.cpp) | TXT 提供断行、分页索引、正文与预渲染。EPUB 处理 ZIP 内的章节、目录、样式、脚注、封面与插图，再把正文交给共享分页逻辑。 |
| 页缓冲、页脚及截图 | [reader_page_buffer.cpp](src/reader_page_buffer.cpp)、[reader_footer_overlay.cpp](src/reader_footer_overlay.cpp)、[page_screenshot.cpp](src/page_screenshot.cpp) | 缓存已渲染页面，局刷 SHIFT／闹钟提示，按书名保存 PNG 截图。改页脚时要保留正在显示的页面与预渲染页各自的缓冲状态。 |
| 图库、看图和图片选项 | [app_gallery.cpp](src/app_gallery.cpp)、[app_image_set.cpp](src/app_image_set.cpp)、[img.cpp](src/img.cpp) | 文件列表、缩略图和图片设置，JPEG／PNG 解码、缩放、旋转、灰阶和抖动。像素与重采样逻辑在 [image_pixels.h](src/image_pixels.h)、[gray_resampler.h](src/gray_resampler.h)。 |
| 通用布局、文字和加载提示 | [ui_layout.h](src/ui_layout.h)、[ui_text.h](src/ui_text.h)、[loading_ui.cpp](src/loading_ui.cpp) | 按逻辑屏幕尺寸计算几何比例、裁切单行文字、显示慢操作的加载提示。 |
| 点阵、矢量字和 Flash UI 资源 | [utf8font.cpp](src/utf8font.cpp)、[vectorfont.cpp](src/vectorfont.cpp)、[vectorfont_display.cpp](src/vectorfont_display.cpp)、[ui_assets.cpp](src/ui_assets.cpp) | 点阵字形测量与绘制、缺字矢量回退、大字灰阶绘制、映射 Flash ASCII 资源。见 [矢量字库](docs/vector-fonts.md) 和 [UI 资源分区](docs/ui-assets.md)。 |
| 开机封面、息屏画面和闹钟背景 | [sysmode.cpp](src/sysmode.cpp)、[system_text_screens.cpp](src/system_text_screens.cpp)、[boot_cover.cpp](src/boot_cover.cpp)、[cover_image.cpp](src/cover_image.cpp) | 启动与息屏分支、默认标题和大时钟、封面配置及绘制、云端图片资源。格式、图层和栅格逻辑在 `boot_cover_*.h`。见 [封面实现](docs/boot-cover-v1.md)。 |
| 本地连接 | [local_network.cpp](src/local_network.cpp)、[local_portal.cpp](src/local_portal.cpp)、[local_portal_page.h](src/local_portal_page.h)、[local_portal_script.h](src/local_portal_script.h) | 同一个网页提供传书、配网、封面与闹钟。支持设备热点和同一 Wi-Fi。续传与截图分别复用 [upload_client_script.h](src/upload_client_script.h) 和 [screenshot_client_script.h](src/screenshot_client_script.h)。 |
| VP 绑定、云同步、对时 | [reader_cloud.cpp](src/reader_cloud.cpp)、[reader_cloud_protocol.h](src/reader_cloud_protocol.h)、[network_time.cpp](src/network_time.cpp)、[reader_firmware.h](src/reader_firmware.h) | 云状态机经 Wi-Fi 租约联网，把 HTTPS 任务交给工作任务，主循环消费结果。协议头含二维码及协议辅助逻辑，固件标签由板型与屏型组成。联网对时与门户手机对时最终更新 RTC。 |
| 进度持久化和同步范围 | [reader_storage.cpp](src/reader_storage.cpp)、[reader_storage.h](src/reader_storage.h) | 书籍 ID、进度、书签、每日时长、云快照、回执及清理范围。当前同步范围与冲突策略见 [同步实现记录](docs/reader-portable-sync.md) 的后续修订。 |
| 按键、RTC、休眠、SD 供电 | [btn.h](src/btn.h)、[btn.cpp](src/btn.cpp)、[sysmode.cpp](src/sysmode.cpp)、[power.cpp](src/power.cpp)、[reader_alarm.cpp](src/reader_alarm.cpp)、[sleep_timeout.h](src/sleep_timeout.h) | PCA9535 读键、SD 检测与供电；PCF8563 倒计时与日历闹钟；浅睡、深睡和唤醒仲裁；闹钟配置兼容读取。RTC 中断经 PCA9535 接到 ESP32 GPIO1。 |
| 面板驱动、波形、电源时序 | [sysmode.h](src/sysmode.h)、[FastEPD.h](lib/FastEPD-1.5.2/src/FastEPD.h)、[FastEPD.inl](lib/FastEPD-1.5.2/src/FastEPD.inl)、[bb_ep_gfx.inl](lib/FastEPD-1.5.2/src/bb_ep_gfx.inl) | 板型与屏型选择、引脚及尺寸、LUT、TPS651851 上下电、DMA、全刷局刷和像素方向。换面板时分别核对板级引脚和面板参数。 |

## 本地连接

- 从阅读器的「传书与同步 → 本地连接」或「设置 → 同步 → 本地连接」打开服务。局域网模式用屏幕上的地址，热点模式连 `Terminator-V2` 后访问 `http://192.168.4.1`。网页从左到右是 Wi-Fi 配置、本地传书、封面与闹钟、设备设置。退出阅读器的本地连接页面会关闭服务。
- 局域网模式使用 SNTP 授时。热点网页打开时使用浏览器时间写入 RTC。界面显示校时结果，闹钟按北京时间调度。
- 「封面与闹钟」可编辑开机封面、最多 8 个闹钟及闹钟背景。本机封面和背景保存到 TF 卡，本机闹钟保存到 NVS。开机封面与闹钟分别选择使用本机版或云端版，闹钟背景跟随闹钟。云端版在原网站发布，在本地网页或阅读器上同步，用已缓存的版本即可离线运行。
- 「设备设置」即时保存阅读、图库和电源等设置。离线模式暂停 VP 请求，设备热点和局域网仍可用。存储维护可清空单图设置、可重建缓存，或删除 S2 三栏中的 TXT、EPUB 及专属缓存。S2 的阅读进度和书签仍在 TF 卡上。

## SD、Flash 和备份

以下路径相对于 SD 卡根目录。固件通过 POSIX 文件接口访问时，路径前缀为 `/sdcard`。

| 位置 | 内容及归属 |
| --- | --- |
| `/Books`、`/Books2` | 主、副书架源文件。各有 `Inbox`、`Shelf`、`Finished`。局域网上传的书籍进入主书架收件箱，副书架记录独立于云同步。 |
| `/img`、`/Screenshots` | 图库源图及阅读截图，均为用户文件。 |
| `/font` | `default_font_*.fdx/.fnt` 点阵字库与 OTF／TTF 矢量字体。正常开机先尝试 80／100px 点阵，再按阅读设置选用对应字号。 |
| `/t2/data`、`/t2/data/s2` | 主、副书架持久数据。主书架下另存卡来源 ID、云快照、同步回执和账号书签缓存。多种状态文件有格式版本和校验，读取可回退至 `.bak`。 |
| `/t2/config` | 开机封面与闹钟背景的本地配置、下载配置和图片资源。 |
| `/temp` | 分页、展开、图片和封面栅格等生成缓存。阅读索引在 `/temp/reader` 或 `/temp/reader-s2`，另有 `/temp/temp/reader*` 渲染缓存路径。清理时按模块入口区分缓存、阅读记录和原始文件。 |
| Flash NVS | `reader` 保存通用设置与 Wi-Fi 配置，`reader_cloud` 保存设备／账号绑定和同步配置，`reader_alarm` 保存独立的本机和云端闹钟及版本选择，`reader_cover` 保存开机封面的版本选择，`image-set` 保存图片选项。SD 备份覆盖卡内数据，NVS 需要单独考虑。 |
| Flash `ui_assets` | [分区表](partitions_terminator_16mb.csv) 中从 `0xCB0000` 开始的 3.25 MiB 资源区，独立于应用。资源镜像与应用分别写入。 |

维护旧卡时，修改持久格式需检查旧版本读取、校验和备份恢复。书籍 ID 按文件大小及内容采样计算，改算法会牵涉既有进度、书签与云记录的对应关系。分页规则与 EPUB 缓存格式变化时，要同时检查缓存失效规则和旧书签定位。

## 构建、资源和验证入口

### 可选的本地配置

需要连接自有云端时，将 [配置模板](config.example.json) 复制到 Git 忽略的 `.local/config.json`。`cloud.auth_origin` 填 HTTPS 认证站点地址（域名和可选端口），`cloud.editor_url` 填编辑器的完整 HTTPS 地址。没有认证站点配置时，固件停用账号绑定和云端同步，局域网传书和本机编辑仍可用。

PlatformIO 构建时会将配置的云端地址编入固件。发布固件时设置环境变量 `TERMINATOR_LOCAL_CONFIG` 为 `-`，构建就会跳过本地配置。需要指定另一份 JSON 时，将该变量设为文件路径。

浏览器集成测试可通过 `browser_tests.web_root` 指向后端网页静态文件目录。`browser_tests.playwright_module` 可留空以使用 Node.js 安装的 `playwright`，也可指定本机已安装的模块目录。

- [platformio.ini](platformio.ini) 的 `esp32s3-n16r8` 是当前构建环境，配置为 16 MiB Flash、Octal PSRAM。固件默认 `BB_PANEL_TERMINATOR_2_1_2` + `BBEP_DISPLAY_ED115OC1`，原生 2760 × 2070，开机旋转 90° 后为 2070 × 2760。引脚、屏幕参数与构建板定义分别在源码和 PlatformIO 配置里核对。
- [pcb_version.h](src/pcb_version.h) 默认选晨昏线 2.2（`TERMINATOR2_2`）。可在 `build_flags` 里用 `-DPCB_VERSION=TERMINATOR2_3` 等参数切换。2.0、2.1 的 TF 卡常供电，2.2、2.3 在深睡前关断并校验 TF 电源。只有 2.3 先检查 `SD_CD`，其他版本直接尝试挂载。2.2 的 SD_CD 上拉已拆除，初始化先写低电平，再把 P1.7 配成输出，避免悬空触发共享唤醒中断。
- [lib/](lib/) 保存本地 FastEPD、JPEGDEC、WebServer、FreeType。目录 `FastEPD-1.5.2` 的 `library.properties` 仍声明 1.4.6，构建日志沿用这个元数据。替换本地库前核对 [JPEGDEC 补丁](lib/JPEGDEC/LOCAL_PATCHES.md)、[WebServer 补丁](lib/WebServer/README.reader.md)、[FreeType 裁剪说明](lib/FreeType/README.reader.md) 及 FastEPD 本地板型和驱动改动。PCF8563、PNGdec、QRCode 由 PlatformIO 管理。
- 用 [utf8idxfontconverter.py](tool/utf8idxfontconverter.py) 生成 SD 点阵和独立 Flash ASCII 源。用 [prepare_vector_fonts.py](tool/prepare_vector_fonts.py) 将矢量字体复制到 `tool/SD_MIN/font`，用 [build_ui_assets.py](tool/build_ui_assets.py) 打包 Flash 资源。生成目录由 Git 忽略，详见 [资源写入流程](docs/ui-assets.md)。
- [灰阶校准](tools/gray_scan_calibrator.md) 和 [双屏电源清单](tool/TPS651851_双屏电源软件控制清单.md) 用于硬件联调。[tool/epub_font_test/](tool/epub_font_test/) 生成阅读测试样书。
- [UI 预览器](tool/ui_simulator/README.md) 用 Python、Pillow、`gcc` 和 C++17 `g++` 生成静态页面。两种面板跑同一套场景，预览默认显示 ED115OC1，可切换到 ED103TC2。字体专项测试另外覆盖两块面板的开机标题和闹钟时钟。

```powershell
pio run -e esp32s3-n16r8
python tool/ui_simulator/run.py
```

| 改动范围 | 对应的主机回归入口 |
| --- | --- |
| 设置和 Wi-Fi | [设置导航](test/settings_navigation/run_tests.py)、[Wi-Fi](test/settings_navigation/run_wifi_tests.py) |
| 局域网传输和截图浏览 | [网络传输](test/network_transfer/run_tests.py)，需要 Node.js 执行浏览器端脚本测试 |
| 阅读状态和云协议 | [阅读云端](test/reader_cloud/run_tests.py)，二维码校验需要 ReportLab。同目录还有 [同步方向](test/reader_cloud/run_direction_tests.py)、[同步策略](test/reader_cloud/run_sync_policy.py) 和 [网络错误](test/reader_cloud/run_network_error_tests.py) |
| TXT／EPUB、文字及翻页 | [阅读缓冲](test/reader_buffers/run_tests.py)、[EPUB 展开](test/epub_flatten/run_tests.py)、[EPUB 样式](test/epub_font_styles/run_tests.py)、[EPUB 注释](test/epub_notes/run_tests.py)、[矢量字](test/vectorfont/run_tests.py)、[字形缓存](test/glyph_cache/run_tests.py) |
| 图像与封面 | [灰阶重采样](test/gray_resampler/run_tests.py)、[JPEG 解码](test/jpeg_decode/run_tests.py)、[开机封面](test/boot_cover/run_tests.py) |
| 刷新、电源及休眠 | [EPD 刷新](test/epd_refresh/run_tests.py)、[TPS 时序](test/tps_power/run_tests.py)、[休眠](test/sleep_timeout/run_tests.py) |

## 基础结构评审

**现有边界可以继续用。** 主循环简单，文档层隔离了应用导航和阅读格式，EPUB 复用正文分页，业务数据和生成缓存也有独立路径。面板专用代码集中在本地驱动，云请求有独立任务。后续修改可沿这些边界逐步整理。

1. **休眠测试已补齐字体回退。** [休眠画面主机桩](test/sleep_timeout/screen.cpp) 使用现有字体接口，执行固件的居中绘制逻辑，检查 SD 点阵、Flash ASCII 和内置小字分支。
2. **默认面板已纳入整套 UI 预览。** OC1 的图库缩略图按可用宽度收窄，设置选项使用整行显示，书签标记、目录范围、删除确认与图片色阶选项调整了显示宽度。完整 TXT／EPUB 正文、物理刷新、实际唤醒与耗电需分别验证。
3. **局域网服务已独立。** `local_network::poll()` 推进配网、传输会话和热点状态。网页提交 `POST /save` 后立即转到状态页，服务在主循环中发起连接并检查 15 秒超时。退出页面时关闭局域网服务，后台同步仍可持有 Wi-Fi。
4. **集中路径归属并固定构建基线。** `app_bookshelf.cpp`、`app_file_set.cpp` 仍拼接部分阅读记录路径，调整数据布局时要与 `reader_storage.cpp` 同查。复现构建要记录平台版本、实际解析的库与资源来源，尤其是 `espressif32` 未锁定版本，以及 FastEPD 目录名和声明版本不一致的情况。

当前工作区用 Espressif32 6.12.0 编译 `esp32s3-n16r8`，PlatformIO 报告静态 RAM 49.0%、应用分区 Flash 28.7%。验证入口见上表。运行时 PSRAM、物理屏幕刷新、Wi-Fi 传输速度和物理唤醒仍需设备测量。

以当前代码与专项文档的最新实现段落为准。[设备配置规划](docs/device-cloud-config-v1-plan.md) 和 [定时唤醒设计](tool/scheduled-wake-design.md) 保留了早期设计背景。

## 许可证与上游项目

Terminator Reader 的原创软件代码采用 [MIT 许可证](LICENSE)。第三方组件及其衍生代码遵循各自的许可，具体范围以对应目录中的许可文件和源文件声明为准。

| 项目 | 用途与本地改动 | 许可 |
| --- | --- | --- |
| [FastEPD](https://github.com/bitbank2/FastEPD) | 电子纸显示驱动，适配 Terminator 主板、屏幕和刷新波形 | [Apache-2.0](lib/FastEPD-1.5.2/LICENSE) · [随库字体](lib/FastEPD-1.5.2/Fonts/LICENSE.txt) |
| [Arduino-ESP32](https://github.com/espressif/arduino-esp32) | 固件框架，项目内的 [WebServer](lib/WebServer/README.reader.md) 改用分块读取 HTTP 请求体 | WebServer 采用 [LGPL-2.1-or-later](lib/WebServer/COPYING.LESSER) |
| [JPEGDEC](https://github.com/bitbank2/JPEGDEC) | JPEG 解码，修复了[渐进式灰度图解码问题](lib/JPEGDEC/LOCAL_PATCHES.md) | [Apache-2.0](lib/JPEGDEC/LICENSE) |
| [PNGdec](https://github.com/bitbank2/PNGdec) | PNG 解码，调整了大尺寸图片的行缓冲上限 | Apache-2.0 |
| [FreeType](https://freetype.org/) | 矢量字体渲染，按嵌入式环境[裁剪模块](lib/FreeType/README.reader.md) | [FreeType License](lib/FreeType/upstream/docs/FTL.TXT) |
| [QRCode](https://github.com/ricmoo/QRCode) | 生成设备绑定二维码 | MIT |
| [PCF8563 Library](https://github.com/lewisxhe/PCF8563_Library) | 实时时钟和定时唤醒 | MIT |

EPUB 的 [ZIP 解压](src/epub_zip.cpp) 使用 ESP32-S3 ROM 提供的 miniz 接口。硬件设计来源及其许可见 [EPDiy Hardware](https://github.com/vroland/epdiy-hardware#licensing)。
