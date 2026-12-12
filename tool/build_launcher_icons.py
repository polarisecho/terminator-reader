"""Rasterize the launcher SVGs as uncompressed 4bpp BMPs for both panels."""
import argparse
import struct
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

from PIL import Image


ROOT = Path(__file__).resolve().parents[1]
ICON_NAMES = (("书架.svg", "bookshelf"), ("图库.svg", "gallery"), ("文件.svg", "folder"))
ICON_SIZES = ((400, ""), (271, "_s"))


def render_icon(inkscape, source, output, png, size):
    subprocess.run([
        inkscape, str(source), "--export-area-page", f"--export-width={size}",
        "--export-background=#ffffff", "--export-background-opacity=1",
        f"--export-filename={png}",
    ], check=True)
    with Image.open(png) as image:
        if image.size != (size, size):
            raise ValueError(f"expected a square SVG, rendered {source.name} at {image.size}")
        gray = image.convert("L").tobytes()

    pixels = bytearray()
    # BMP rows are bottom-up, 4-byte aligned, and store the left pixel first.
    stride = (size + 7) // 8 * 4
    padding = bytes(stride - (size + 1) // 2)
    for y in range(size - 1, -1, -1):
        row = gray[y * size:(y + 1) * size]
        if size % 2:
            row += b"\xff"
        pixels.extend(((left + 8) // 17 << 4) | (right + 8) // 17
                      for left, right in zip(row[::2], row[1::2]))
        pixels.extend(padding)

    palette = bytes(channel for value in range(0, 256, 17) for channel in (value, value, value, 0))
    offset = 14 + 40 + len(palette)
    header = struct.pack("<2sIHHI", b"BM", offset + len(pixels), 0, 0, offset)
    info = struct.pack("<IiiHHIIiiII", 40, size, size, 1, 4, 0, len(pixels), 0, 0, 16, 16)
    output.write_bytes(header + info + palette + pixels)
    print(f"{output}: {size} x {size}, 4bpp, {output.stat().st_size:,} bytes")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inkscape", default="inkscape", help="path to Inkscape's command-line executable")
    args = parser.parse_args()

    with TemporaryDirectory(prefix="launcher-icons-") as directory:
        for svg_name, name in ICON_NAMES:
            source = ROOT / "ui" / svg_name
            for size, suffix in ICON_SIZES:
                output = ROOT / "ui" / f"{name}{suffix}.bmp"
                png = Path(directory) / f"{name}{suffix}.png"
                render_icon(args.inkscape, source, output, png, size)


if __name__ == "__main__":
    main()
