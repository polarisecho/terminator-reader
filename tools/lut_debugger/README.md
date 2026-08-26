# ED115OC1 LUT 上位机（主固件）

此工具用于主固件内置的 **ED115OC1、16 灰阶、8 阶段 LUT** 调试页。

## 使用

1. 烧录当前 `main` 固件。
2. 在设备上进入 `设置 → 调试 → 灰阶测试`。
3. 安装依赖并运行：

   ```powershell
   python -m pip install -r requirements.txt
   python lut_debugger.py
   ```

4. 选择串口并连接。上位机只有收到灰阶测试页发出的 `LUTDBG READY` 后才允许应用。
5. 鼠标停在格子上滚动，在 `0/1/2` 间修改；点击“应用 LUT 并刷新屏幕”。
6. 离开灰阶测试页后，设备发送 `LUTDBG CLOSED`，上位机会自动禁用应用按钮。

矩阵含义：`0` 中性、`1` 推黑、`2` 推白。应用值仅保存在设备内存中；重启恢复固件内置 LUT。

上位机在打开串口前会禁用 DTR/RTS，避免常见 USB/UART 自动复位电路把已经进入灰阶测试页的 ESP32 重启。
