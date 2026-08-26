from __future__ import annotations

from datetime import datetime
import json
from pathlib import Path
import queue
import threading
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

import serial
from serial.tools import list_ports


ROWS = 16
PASSES = 8
BAUD = 115200

# Must match the ED115OC1 matrix currently compiled into main.
DEFAULT_MATRIX = (
    (0, 1, 1, 1, 1, 1, 1, 0),
    (0, 0, 0, 1, 1, 2, 1, 0),
    (0, 0, 0, 0, 1, 2, 1, 0),
    (0, 0, 0, 2, 1, 2, 1, 0),
    (0, 0, 2, 2, 1, 2, 1, 0),
    (0, 0, 2, 1, 2, 2, 1, 0),
    (0, 2, 1, 2, 2, 2, 1, 0),
    (0, 0, 2, 2, 2, 2, 1, 0),
    (0, 0, 1, 1, 1, 1, 2, 0),
    (0, 1, 2, 1, 1, 1, 2, 0),
    (0, 1, 1, 2, 1, 1, 2, 0),
    (0, 0, 0, 2, 1, 1, 2, 0),
    (0, 0, 1, 1, 2, 1, 2, 0),
    (0, 0, 0, 1, 1, 2, 2, 0),
    (0, 1, 0, 0, 2, 2, 2, 0),
    (0, 0, 0, 0, 0, 0, 2, 0),
)


class LutDebugger(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("ED115OC1 LUT 调试器（主固件灰阶测试页）")
        self.resizable(False, False)
        self.serial_port: serial.Serial | None = None
        self.reader_thread: threading.Thread | None = None
        self.messages: queue.Queue[str] = queue.Queue()
        self.values: list[list[tk.StringVar]] = []
        self.port_var = tk.StringVar()
        self.status_var = tk.StringVar(
            value="请先在设备进入：设置 → 调试 → 灰阶测试"
        )

        self._build_ui()
        self._refresh_ports()
        self.after(50, self._drain_messages)
        self.protocol("WM_DELETE_WINDOW", self._close)

    def _build_ui(self) -> None:
        outer = ttk.Frame(self, padding=10)
        outer.grid(sticky="nsew")

        connection = ttk.Frame(outer)
        connection.grid(
            row=0, column=0, columnspan=PASSES + 2,
            sticky="ew", pady=(0, 8),
        )
        ttk.Label(connection, text="串口：").pack(side="left")
        self.port_box = ttk.Combobox(
            connection, textvariable=self.port_var,
            width=24, state="readonly",
        )
        self.port_box.pack(side="left", padx=(0, 5))
        ttk.Button(
            connection, text="重新扫描", command=self._refresh_ports,
        ).pack(side="left", padx=3)
        self.connect_button = ttk.Button(
            connection, text="连接", command=self._toggle_connection,
        )
        self.connect_button.pack(side="left", padx=3)
        ttk.Label(connection, text="0=中性  1=推黑  2=推白").pack(
            side="right", padx=(20, 0)
        )

        ttk.Label(outer, text="灰阶", anchor="center").grid(
            row=1, column=0, padx=4
        )
        for phase in range(PASSES):
            ttk.Label(
                outer, text=f"阶段 {phase + 1}", anchor="center",
            ).grid(row=1, column=phase + 1, padx=2)

        for gray in range(ROWS):
            label = f"{gray:2d}  {'黑' if gray == 0 else '白' if gray == 15 else ''}"
            ttk.Label(outer, text=label, width=7, anchor="e").grid(
                row=gray + 2, column=0, padx=(0, 5)
            )
            row_values: list[tk.StringVar] = []
            for phase in range(PASSES):
                variable = tk.StringVar(
                    value=str(DEFAULT_MATRIX[gray][phase])
                )
                spin = ttk.Spinbox(
                    outer, from_=0, to=2, increment=1, width=4,
                    justify="center", textvariable=variable, wrap=True,
                )
                spin.grid(row=gray + 2, column=phase + 1, padx=2, pady=1)
                spin.bind(
                    "<MouseWheel>",
                    lambda event, widget=spin: self._wheel(event, widget),
                )
                spin.bind(
                    "<Button-4>",
                    lambda event, widget=spin: self._wheel_linux(1, widget),
                )
                spin.bind(
                    "<Button-5>",
                    lambda event, widget=spin: self._wheel_linux(-1, widget),
                )
                row_values.append(variable)
            self.values.append(row_values)

        controls = ttk.Frame(outer)
        controls.grid(
            row=ROWS + 2, column=0, columnspan=PASSES + 1,
            sticky="ew", pady=(10, 0),
        )
        ttk.Label(controls, textvariable=self.status_var).pack(side="left")
        self.apply_button = ttk.Button(
            controls, text="应用 LUT 并刷新屏幕",
            command=self._apply, state="disabled",
        )
        self.apply_button.pack(side="right")
        ttk.Button(
            controls, text="导出当前 LUT", command=self._export,
        ).pack(side="right", padx=(0, 8))

    @staticmethod
    def _set_spin(widget: ttk.Spinbox, step: int) -> None:
        try:
            value = int(widget.get())
        except ValueError:
            value = 0
        widget.delete(0, "end")
        widget.insert(0, str((value + step) % 3))

    def _wheel(self, event: tk.Event, widget: ttk.Spinbox) -> str:
        self._set_spin(widget, 1 if event.delta > 0 else -1)
        return "break"

    def _wheel_linux(self, step: int, widget: ttk.Spinbox) -> str:
        self._set_spin(widget, step)
        return "break"

    def _refresh_ports(self) -> None:
        ports = [port.device for port in list_ports.comports()]
        self.port_box["values"] = ports
        if ports and self.port_var.get() not in ports:
            self.port_var.set(ports[0])
        elif not ports:
            self.port_var.set("")

    def _toggle_connection(self) -> None:
        if self.serial_port and self.serial_port.is_open:
            self._disconnect()
            return
        port = self.port_var.get()
        if not port:
            messagebox.showerror("未找到串口", "请连接设备后点击“重新扫描”。")
            return
        try:
            # Configure modem-control lines before opening. USB/UART bridges
            # commonly wire DTR/RTS to ESP32 EN/BOOT; pyserial's defaults can
            # otherwise reset the main firmware just after the user enters the
            # on-device grayscale test page.
            opened = serial.Serial()
            opened.port = port
            opened.baudrate = BAUD
            opened.timeout = 0.2
            opened.write_timeout = 2
            opened.dtr = False
            opened.rts = False
            opened.open()
            self.serial_port = opened
        except serial.SerialException as exc:
            messagebox.showerror("连接失败", str(exc))
            return
        self.connect_button.configure(text="断开")
        self.apply_button.configure(state="disabled")
        self.status_var.set(
            f"已连接 {port}；等待设备进入灰阶测试页"
        )
        self.reader_thread = threading.Thread(target=self._reader, daemon=True)
        self.reader_thread.start()
        self.serial_port.write(b"PING\n")

    def _disconnect(self) -> None:
        port = self.serial_port
        self.serial_port = None
        if port:
            try:
                port.close()
            except serial.SerialException:
                pass
        self.connect_button.configure(text="连接")
        self.apply_button.configure(state="disabled")
        self.status_var.set("已断开")

    def _reader(self) -> None:
        port = self.serial_port
        while port is not None and port.is_open and port is self.serial_port:
            try:
                line = port.readline().decode(
                    "utf-8", errors="replace"
                ).strip()
            except serial.SerialException as exc:
                self.messages.put(f"SERIAL_ERROR {exc}")
                return
            if line:
                self.messages.put(line)

    def _drain_messages(self) -> None:
        try:
            while True:
                message = self.messages.get_nowait()
                if message.startswith("SERIAL_ERROR"):
                    self.apply_button.configure(state="disabled")
                    self.status_var.set("串口错误：" + message[13:])
                elif "LUTDBG READY" in message:
                    self.apply_button.configure(state="normal")
                    self.status_var.set(message)
                elif "LUTDBG DONE" in message or "LUTDBG ERROR" in message:
                    if self.serial_port and self.serial_port.is_open:
                        self.apply_button.configure(state="normal")
                    self.status_var.set(message)
                elif "LUTDBG CLOSED" in message or "LUTDBG DISABLED" in message:
                    self.apply_button.configure(state="disabled")
                    self.status_var.set(
                        "设备已退出灰阶测试页；请重新进入后再应用"
                    )
                elif "LUTDBG APPLYING" in message:
                    self.status_var.set(message)
        except queue.Empty:
            pass
        self.after(50, self._drain_messages)

    def _matrix_values(self) -> list[list[int]]:
        matrix: list[list[int]] = []
        for gray, row in enumerate(self.values):
            output_row: list[int] = []
            for phase, variable in enumerate(row):
                value = variable.get().strip()
                if value not in {"0", "1", "2"}:
                    raise ValueError(
                        f"灰阶 {gray}、阶段 {phase + 1} 不是 0/1/2"
                    )
                output_row.append(int(value))
            matrix.append(output_row)
        return matrix

    def _matrix_payload(self) -> str:
        return "".join(
            str(value)
            for row in self._matrix_values()
            for value in row
        )

    def _export(self) -> None:
        try:
            matrix = self._matrix_values()
        except ValueError as exc:
            messagebox.showerror("无法导出", str(exc))
            return

        timestamp = datetime.now().strftime("%Y%m%d_%H%M%S")
        filename = filedialog.asksaveasfilename(
            title="导出 ED115OC1 LUT",
            defaultextension=".json",
            initialfile=f"ED115OC1_LUT_{timestamp}.json",
            filetypes=(
                ("JSON 记录", "*.json"),
                ("C/C++ 头文件", "*.h"),
                ("所有文件", "*.*"),
            ),
        )
        if not filename:
            return

        path = Path(filename)
        if path.suffix.lower() in {".h", ".hpp"}:
            rows = "\n".join(
                f"    /* {gray:2d} */ "
                + ", ".join(str(value) for value in row) + ","
                for gray, row in enumerate(matrix)
            )
            text = (
                "#pragma once\n#include <stdint.h>\n\n"
                f"// ED115OC1 only: 16 gray levels x {PASSES} full-panel passes.\n"
                "// 0=neutral, 1=darken, 2=lighten.\n"
                f"static const uint8_t u8ED115OC1Matrix[{ROWS} * {PASSES}] = {{\n"
                f"{rows}\n}};\n"
            )
        else:
            record = {
                "panel": "ED115OC1",
                "gray_levels": ROWS,
                "passes": PASSES,
                "values": {
                    "0": "neutral", "1": "darken", "2": "lighten"
                },
                "exported_at": datetime.now().astimezone().isoformat(
                    timespec="seconds"
                ),
                "matrix": matrix,
            }
            text = json.dumps(record, ensure_ascii=False, indent=2) + "\n"

        try:
            path.write_text(text, encoding="utf-8")
        except OSError as exc:
            messagebox.showerror("导出失败", str(exc))
            return
        self.status_var.set(f"已导出：{path}")

    def _apply(self) -> None:
        if not self.serial_port or not self.serial_port.is_open:
            messagebox.showerror("未连接", "请先连接串口。")
            return
        try:
            payload = self._matrix_payload()
            self.serial_port.write(f"LUT {payload}\n".encode("ascii"))
            self.serial_port.flush()
        except (ValueError, serial.SerialException) as exc:
            messagebox.showerror("发送失败", str(exc))
            return
        self.apply_button.configure(state="disabled")
        self.status_var.set("已发送，设备正在刷新灰阶测试页……")

    def _close(self) -> None:
        self._disconnect()
        self.destroy()


if __name__ == "__main__":
    LutDebugger().mainloop()
