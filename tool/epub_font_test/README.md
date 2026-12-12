# 字体与排版综合测试 EPUB

成品：`output/字体与排版综合测试.epub`。两章、16 小节、12 条注释。

- 第一章沿用 `tool/SD_MIN/字体测试.txt` 的文字样本，并增加空白、换行、标准脚注、notecontent 和双向锚点。
- 第二章覆盖标题/正文两档字号、标签和 CSS 粗斜体、嵌套恢复、important、数字字重、装饰线、高亮、行内图、独立大图、图注、长注、多段注释、连续注释、跨章注释和翻页压力。
- 任意行内字号、注释富文本样式、图注内注号为观察项；不要将浏览器/Calibre 的效果当成固件承诺。
- 标准 EPUB 3 nav 和兼容 NCX 均含两章及小节导航，spine 只有两篇正文。

## 图片来源

源文件是用户提供的 `晨昏线.dwg` 和 `logo_1e.dwg`。在 `tool/epub_font_test/assets/` 中运行 AutoCAD Core Console，通过相应的 `export-*.scr` 脚本将工作区中的 DWG 副本导出为 DXF。
`render_logos.py` 对导出的 ARC、CIRCLE、ELLIPSE、LINE、LWPOLYLINE、SPLINE 几何作白底黑线栅格化；星芒/星环局部来自原图上部，不是重新设计。行内版本加宽显示线以适应小尺寸。

## 重建与验证

1. 有 Pillow 的 Python 运行 `python tool/epub_font_test/render_logos.py`。
2. 运行 `python tool/epub_font_test/build.py`；自动检查 XML、重复 ID、所有书内链接及 fragment、ZIP 完整性。
3. 运行 `python test/epub_notes/run_tests.py tool/epub_font_test/output/字体与排版综合测试.epub`。本次识别 12 条注释，无剩余本地重复定义。

最终分页、注释区域、图片刷新和显示效果仍需上机检查；本次没有刷写固件。

## v2

成品 `output/字体与排版综合测试-v2.epub` 加入完整晨昏线封面；独立封面资源避免正文同名图被封面过滤。行内测试图改用空 alt，避免当前固件的替代文字优先分支。新文件名与书籍 UUID 用于区分旧缓存。大图直接跳过的设备反馈尚未在主机复现，不能据此宣称已修复。
