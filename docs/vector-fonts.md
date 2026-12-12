# 运行时矢量字体

`src/vectorfont.h` 提供独立的 OTF/TTF 按需绘制接口，适用于时间、闹钟提示和其他
少量大字号文字。TXT 和 EPUB 正文的可打印 ASCII 从 Flash 读取，其他点阵
字形从 `.fdx/.fnt` 读取。点阵缺字时用完整 Unicode 码点查矢量字体，
正常、反色和像素回调都支持回退。回退字占一个全角字位，因此分页阶段可以直接确定
宽度，实际绘制时才读取 OTF/TTF。正文、标题和注释按当前点阵字号对齐基线，
矢量字体也缺字时显示缺字符号。实际生僻字覆盖取决于 SD 卡上的字体。

默认 SD 点阵保留主字体汉字、通用规范字、项目补充字符和常用繁体。
`systb.otf` 补齐的低频全角汉字及补充平面字符由矢量按需绘制。BMP 内的
全角标点、假名等仍可由点阵提供。SD 点阵的 FDX v4 用 Unicode 分页位图定位字形，
按每 32 字的起始偏移读取位图。宽度和前进宽度默认等于字号，水平偏移默认是 0，
仅例外字形记录这三个字段。固件也能读取历史 v2/v3 点阵索引。

书内正文用 80px 点阵。小字、图注和注释用 72px 点阵，默认标题用 100px 矢量。
EPUB 显式的大字号按正文基准缩放，最高 240px；分页测量与绘制共用矢量度量。
`pages.idx` 会根据字形尺寸和矢量文件的大小、修改时间检查旧分页是否可用。
含矢量大字的书会为 FreeType 预留 PSRAM。内存吃紧时先清可重建
的字形缓存，仍不足时释放当前页副本。下一页预渲染继续使用 FastEPD 工作缓冲。
阅读双缓冲启用时，可见状态只保存逻辑底部 112px，覆盖反色闹钟的整个区域。
书籍设置保留当前页副本，并恢复整屏跟踪。整屏背景已知时中央加载提示逐像素反色，
只掌握底栏时则使用白边黑字。

开机页保留原来的三个圆圈与中心十字，下方是两行居中的“晨昏线 / Terminator”，
分别使用中文1和英文字体。圆圈沿用 10° 起始、120° 间隔和原有半径比例；
标志与文字作为一组居中排布，文字限制在屏宽的 75% 内，留出独立间距。
每五分钟 RTC 唤醒页显示居中的大号 `HH:MM`，上方“唤醒时间”使用中文2。
这两页都在运行时按实际屏幕尺寸测量并缩小到可用宽度，使用 4bpp 的 16 级灰度
全刷保留文字边缘的抗锯齿，
没有部署预渲染图片。普通手动息屏页继续显示关机提示。

串口的 `Boot title` / `Sleep clock` 输出 `vector` 是否成功和 `render_ms`
渲染耗时。字体文件不可用时回退到原点阵/内置小字，并在串口记录原因。

## SD 文件

将以下**原始矢量字体文件**放入 SD 卡根目录下的 `font` 文件夹，与现有的
`default_font_*.fdx/.fnt` 并列：

| 选择 | SD 路径 | 来源 |
|---|---|---|
| `VECTORFONT_CHINESE_1` | `/font/fzyx.otf` | 当前转换脚本的中文主字体 |
| `VECTORFONT_CHINESE_2` | `/font/systb.otf` | 当前转换脚本的中文后备字体 |
| `VECTORFONT_ENGLISH` | `/font/zilla-slab.light.ttf` | 当前转换脚本的英文字体 |

默认 VFS 目录为 `/sdcard/font`，只在实际测量或绘制时打开字体。可用
`vectorfont_set_directory()` 指定其他 VFS 目录。

执行 `python tool/prepare_vector_fonts.py` 会将这三个已有源文件复制到
`tool/SD_MIN/font/`，供复制到 SD 卡。该步骤只复制 OTF/TTF，不转换为位图。
英文数字使用 Zilla Slab 自带字形；原点阵转换脚本为数字单独指定的 `cour.ttf`
不参与这三个字体的运行时选择。

## 调用

```cpp
#include "vectorfont.h"
#include "FastEPD.h"

// 使用已有且初始化完毕的 FASTEPD 对象；先准备好目标背景。
// 字号是像素 em 大小，支持 1..4096；实际墨迹高度取决于字体。
VectorFontMetrics bounds;
if (vectorfont_measure_text(VECTORFONT_ENGLISH, 500, "07:30", &bounds)) {
    const int ink_width = bounds.right - bounds.left;
    const int x = (epaper.width() - ink_width) / 2 - bounds.left;
    const int baseline = 100 - bounds.top; // 墨迹顶部放在 y=100
    const bool drawn = vectorfont_draw_text(epaper, VECTORFONT_ENGLISH, 500,
                                            "07:30", x, baseline);
    // 检查 drawn；刷新屏幕由调用者控制。
}

// 中文1、中文2可单独指定；AUTO 用于中英混排及缺字后备。
vectorfont_draw_text(epaper, VECTORFONT_CHINESE_1, 300, "闹钟", 100, 900);
vectorfont_draw_text(epaper, VECTORFONT_CHINESE_2, 300, "闹钟", 100, 1250);
vectorfont_draw_text(epaper, VECTORFONT_AUTO, 100, "星期一  稍后提醒  08:00",
                     100, 1500);
```

`x` 为文字起点，`baseline_y` 为基线。测量结果的 `top/left/right/bottom`
相对于起点和基线；右、下边界不包含在墨迹内。`advance` 为排下一个字的位移，
不一定等于可见墨迹宽度。空串、空格没有墨迹，检查 `has_ink`。

`VECTORFONT_AUTO` 对 U+0000..U+024F 优先选择英文，再尝试中文1和中文2；
其他字符优先中文1，再中文2、英文。显式选择某个字体时不会自动换字体。
每个字先按 Unicode 查字，再根据当前像素字号缩放轮廓和绘制，不做位图放大。

默认黑字白底，可通过末尾的 `foreground/background` 参数选择 0..15 灰度。
这是按指定背景计算的文字抗锯齿；背景不是单一颜色时，需自定义 surface 合成。
1bpp 采用与原点阵字体一致的阈值，并映射到 FastEPD 的 `BBEP_WHITE=1`；
4bpp 的白色为 15，输出灰度，旋转由 FASTEPD 处理。
文字替换前，调用者负责清除旧区域；该模块不发起刷新或改变显示模式。

也可以通过 `VectorFontSurface` 的同步 span 回调绘入自己的画布，坐标已裁到
surface 内。回调不应再次调用该字体模块。所有接口由同一主循环串行调用。

## 内存和生命周期

- 大字号使用最多 24 个、合计 32 KiB 的轮廓缓存，让测量和绘制复用轮廓。
  FreeType 将轮廓光栅化成扫描线片段并写入已有显示缓冲。
- 正文缺字使用最多 8 个 4bpp 字形缓存，单字字号上限为 128px，像素数据合计
  最多 64 KiB。另保留 128 项查字结果，减少重复打开字体和试查缺字。
- 最多打开一个字体文件、保留一个字体对象；字体切换可能较慢，适合低频绘制。
- 使用 4 KiB 读取缓存；FreeType 仍会按字体需要保留部分字体表和子程序。
- 在主机实测中，`systb.otf` 的同一个“钟”字在 40px 和 600px 时的
  FreeType 活跃堆分配均约 1 MB。该值不包含分配头、stdio、固定读取缓存、
  栈和现有显示缓冲；设备上的具体占用和耗时需要实测。
- ESP32 的矢量字体动态分配全部使用 PSRAM，FreeType 和两套字形缓存共用
  2 MiB 上限，计入分配头和重新分配时的暂存。超过限额或分配失败时正文
  使用缺字符号。关闭阅读器、为图像解码清理字形缓存时释放这些资源。
- `sd_deinit()` / `sd_reinit()` 在卸载前调用 `vectorfont_close()`；因此深睡
  卸载和重新挂载不会保留该模块的旧 SD 文件句柄。

## 范围和错误

支持 UTF-8 的完整 Unicode 标量、普通横排中文/英文/标点和大字号抗锯齿。
不处理换行、复杂文字塑形、字距调整、变体选择序列、彩色/可变字体或伪粗斜体。
实际覆盖范围由字体决定。

接口返回 `false` 时，用 `vectorfont_last_error()` 和
`vectorfont_error_string()` 获取原因。缺失字体不会影响原点阵字体的使用；
AUTO 可以继续尝试其他字体。绘制中途失败时可能已经画出前面的字，调用者
应清理该区域或显示已有的小字错误提示。

## 验证

执行 `python test/vectorfont/run_tests.py`，编译生产解码和显示适配代码及同一份
裁剪 FreeType，使用项目实际的三个源字体测试：

- 40/300/600/1200px 字号，对照 FreeType 完整位图路径的灰度像素和排版度量；
- 1bpp/4bpp、四个旋转方向、反色、负边距及屏幕边缘裁切；
- 实际 FastEPD 的 packed 4bpp 写像素函数，逐字节对照原字库/图片使用的
  高半字节在前布局，并检验旋转后纯黑区域不丢掉一半像素；字体显示适配也
  经过这段生产写像素代码，而不是仅用展开的主机像素数组模拟；
- 中英混排、中文1到中文2的实际缺字后备、扩展区汉字；
- 非法 UTF-8、错误参数、缺字、缺失/损坏字体和关闭/重新打开后的内存释放。
- 使用生产 SD 卸载/重挂载函数，检查正在使用的字体资源先于 SD 卸载释放。
- 开机标题和五分钟时钟的实际绘制，检查 OC1/TC2 尺寸的居中、留边及大字高度；
  生成 `tmp/vectorfont/boot-preview.png` 和 `alarm-preview.png`。

负边距的一个裁切曲线测试允许最多两个像素各相差一级灰度，其他对照要求完全
一致。生成的 `tmp/vectorfont/preview.png` 只用于检查运行时绘制效果，不是部署
所需的字体资产，也不代表物理墨水屏测试。
