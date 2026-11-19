# Flash UI 资源分区

`ui_assets` 是 ESP32-S3 16 MiB Flash 尾部的独立只读资源分区，起始
`0xEF0000`，长度 `0x100000`。应用通过分区名定位并 mmap，只映射镜像实际
使用的范围。镜像有版本标识、资源目录和 CRC32，字形数据直接从映射读取。
分区表保留两套 OTA、NVS 和 coredump 的原有地址与大小，从原 SPIFFS
分区末尾划出 1 MiB。工程目前没有挂载 SPIFFS。如果设备另有用途并写过旧
SPIFFS，调整分区前需要备份其中的数据。

## 字体

40／60／72／80px 各存储 U+0021 至 U+007E 的 4bpp 字形，并用索引头记录空格
宽度。资源镜像约 405 KiB。SD 加载同字号字库时，只在其 ASCII 字形索引与
位图和 Flash 资源一致的情况下启用直接索引。之后测宽和绘制无需为这些字符
二分查询、读 SD 或分配位图缓存。各页面底栏默认用 72px 渲染 ASCII，旧镜像
回退到 60px。混排的中文保留当前字库并对齐基线。40／60px 用于无卡提示。
生成镜像时优先提取 SD 的 72px 点阵。如果没有，构建脚本从 80px 字形做
面积重采样，保留 4bpp 灰阶与对应排版度量。

## 生成和写入

VS Code 左侧打开 **PlatformIO → Project Tasks → esp32s3-n16r8**。
首次部署先运行 **General → Upload**，通过 USB 烧录固件和分区表，再运行
**Custom → Build UI Assets** 和 **Custom → Upload UI Assets**。上传资源时会
先核对设备的分区表。只更新资源时，运行两个 Custom 任务即可。

命令行可运行同一组任务。将 `COMx` 换为板子的实际端口。

```powershell
pio run -e esp32s3-n16r8 -t upload --upload-port COMx
pio run -e esp32s3-n16r8 -t build_ui_assets
pio run -e esp32s3-n16r8 -t upload_ui_assets --upload-port COMx
```

默认从 `tool/SD_MIN/font` 提取点阵。缺少源点阵时，可先运行
`python tool/utf8idxfontconverter.py --use-jobs` 生成。也可以用
`python tool/build_ui_assets.py --font-dir` 指定现有 SD 卡的 `font` 目录，
然后直接运行 **Upload UI Assets**。

以后可在生成镜像时附带 Logo 等资源。资源名使用最多 15 字节的 ASCII，固件
可通过 `ui_asset_find()` 取到对应的 Flash 数据，由使用方解析。

```powershell
python tool/build_ui_assets.py --asset logo.png=path/to/logo.png
```

包含自定义 Logo 的镜像生成后，直接运行 **Upload UI Assets**。
