# 灰阶扫描标定器

`gray_scan_calibrator.py` 从一张或多张 16 阶测试页扫描图中测量实际亮度曲线，并生成适合在 Floyd–Steinberg 误差扩散之前使用的 8.8 定点映射。

扫描建议：

- 使用 `GRAY`/灰度模式，不用 `TRUE GRAY` 多次彩色采样模式；标定结果主要取决于关闭自动增强、自动对比度、去底色和锐化。
- TIFF、PNG 均可。300 DPI 已经远超测量整块色条的需求，600 DPI 不会让灰阶读数更准确，只会增大文件。
- 同一测试页正放、旋转 180 度各扫一次，可以平均扫描仪与屏幕的上下位置亮度差。
- 每个配置项的 `crop` 必须只框住 16 条纯色主体，不能包含左侧文字和右侧交错图案。旋转在裁剪之前应用。

配置示例：

```json
{
  "band_trim": 0.25,
  "c_symbol": "kED115OC1CalibratedLevelFP",
  "scans": [
    {"path": "scan-a.tif", "rotation": 0, "crop": [450, 40, 1800, 2780]},
    {"path": "scan-b.tif", "rotation": 180, "crop": [450, 560, 1800, 3305]}
  ]
}
```

运行：

```powershell
python tools/gray_scan_calibrator.py --config calibration.json --out output/ed115oc1
```

输出包括：

- `.scanN.png`：实际参与统计的裁剪范围和各色条采样范围，用于检查定位。
- `.curve.png`：原始/单调化测量曲线及其反向映射。
- `.json`：完整测量值和 256 项映射。
- `.h`：256 项 `uint16_t` 8.8 定点表。

标定器会用单调回归处理相邻阶亮度倒序，再对平台取物理阶数的中心。生成表输出的是连续定点阶数，必须先进入误差扩散；若先四舍五入成 4-bit，校正所需的空间混合信息会丢失。
