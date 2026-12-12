# Flash UI 资源分区

`ui_assets` 是 ESP32-S3 16 MiB Flash 尾部的独立只读资源分区，起始
`0xCB0000`，长度 `0x340000`（3.25 MiB）。应用通过分区名定位并 mmap，只映射镜像实际
使用的范围。镜像有版本标识、资源目录和 CRC32，字形数据直接从映射读取。
分区表保留两个 5.125 MiB 的 OTA 槽，缩减槽位腾出的 2.25 MiB 归入 `ui_assets`。
SPIFFS 保留 2.375 MiB，起始地址移到 `0xA50000`。工程目前将 SPIFFS 留作预留空间。
如果旧 SPIFFS 存有文件，迁移前先备份，随后再恢复到新分区。NVS、`otadata` 和
coredump 保持原地址与容量。

## 字体

40／60／72／80／100／120px 各包含 U+0021 至 U+007E 的 4bpp 字形，空格宽度
记录在相应索引头。正文和标题直接使用同字号 Flash ASCII，默认 SD 点阵省略
这些字形。100px 可供阅读标题使用，120px 可供封面等需要大号 ASCII 的场景选择。
底栏固定选择 72px ASCII，混排的中文继续用当前字库并对齐基线。40／60px
用于无卡提示。

40／60／80／100／120px 由独立的 ASCII 源生成，72px 默认从 80px 做面积重采样。
打包时裁掉不会绘制的末尾空白行，并保留原有排版度量。默认字体资源约 585 KiB。

## 生成和写入

VS Code 左侧打开 **PlatformIO → Project Tasks → esp32s3-n16r8**。
首次部署或从旧分区表迁移时，先运行 **General → Upload**，通过 USB 烧录固件和分区表，再运行
**Custom → Build UI Assets** 和 **Custom → Upload UI Assets**。上传资源时会
先核对设备的分区表。标准上传流程可以保留 NVS 配置，无需整片擦除。只更新资源时，
运行两个 Custom 任务即可。

请先按 [字体准备说明](../README.md#生成和安装字体) 将自备字体放入 `tool/`，安装 Inkscape 并确保命令行可执行。命令行可运行同一组任务。将 `COMx` 换为板子的实际端口。

```powershell
python -m pip install Pillow
python tool/utf8idxfontconverter.py --use-jobs
python tool/prepare_vector_fonts.py
python tool/build_launcher_icons.py
pio run -e esp32s3-n16r8 -t upload --upload-port COMx
pio run -e esp32s3-n16r8 -t build_ui_assets
pio run -e esp32s3-n16r8 -t upload_ui_assets --upload-port COMx
```

将 `tool/SD_MIN/font/` 文件夹复制到 TF 卡根目录，确认卡上能直接看到 `/font/default_font_80.fdx` 和 `/font/default_font_80.fnt`。

`--use-jobs` 同时生成 SD 点阵和 `tmp/ascii-fonts` 内的独立 Flash ASCII 源。
只重建 Flash 字体时可用 `--ascii-only`。打包器默认读取 `tmp/ascii-fonts`，
也可以用 `python tool/build_ui_assets.py --font-dir` 指定另一份独立 ASCII 源目录。
更新 SD 点阵时，应一起更新固件及 Flash 资源镜像。

## 主菜单入口图标

主菜单「阅读器」「图库」和「文件夹」分别使用 `ui/书架.svg`、`ui/图库.svg` 和 `ui/文件.svg` 生成的 4bpp 灰度 BMP。图标按 SVG 的 512 × 512 页面导出。
ED115OC1（2070 × 2760）使用 400 × 400 图标，ED103TC2（1404 × 1872）使用 271 × 271 图标。
**Build UI Assets** 会把两套图标放进同一个资源镜像，两台机器可使用同一份 `tmp/ui_assets.bin`。
构建或上传固件时，ED115OC1 选 `esp32s3-n16r8`，ED103TC2 选 `esp32s3-n16r8-ed103tc2`。

修改 SVG 后，可用 Inkscape 和装有 Pillow 的 Python 重新生成 BMP，再运行 **Build UI Assets**。

```powershell
python tool/build_launcher_icons.py
```

如果 `inkscape` 不在 PATH 中，可用 `--inkscape` 指定 Inkscape 命令行程序的路径。

## 附加资源

以后可在生成镜像时附带 Logo 等资源。资源名使用最多 15 字节的 ASCII，固件
可通过 `ui_asset_find()` 取到对应的 Flash 数据，由使用方解析。

```powershell
python tool/build_ui_assets.py --asset logo.png=path/to/logo.png
```

包含自定义 Logo 的镜像生成后，直接运行 **Upload UI Assets**。
