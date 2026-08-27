#!/usr/bin/env python3
"""Build a 4-bit E-Ink gray calibration map from scanned test charts.

The input configuration describes one or more scans of the same 16-level test
chart.  Each crop must contain only the 16 solid horizontal patches, ordered
from level 0 (black) at the top to level 15 (white) at the bottom after the
configured rotation is applied.

Only Pillow is required.  The generated 8.8 fixed-point table is intended to
be used before Floyd-Steinberg error diffusion; it must not be rounded to four
bits before diffusion.
"""

from __future__ import annotations

import argparse
import json
import math
import statistics
from pathlib import Path
from typing import Iterable, Sequence

from PIL import Image, ImageDraw, ImageFont


LEVEL_COUNT = 16
FP_ONE = 256


def rotate_image(image: Image.Image, degrees: int) -> Image.Image:
    degrees %= 360
    transforms = {
        0: None,
        90: Image.Transpose.ROTATE_90,
        180: Image.Transpose.ROTATE_180,
        270: Image.Transpose.ROTATE_270,
    }
    if degrees not in transforms:
        raise ValueError(f"rotation must be 0, 90, 180, or 270, got {degrees}")
    transform = transforms[degrees]
    return image if transform is None else image.transpose(transform)


def histogram_quantile(histogram: Sequence[int], fraction: float) -> float:
    total = sum(histogram)
    if total == 0:
        raise ValueError("empty sample region")
    target = fraction * (total - 1)
    cumulative = 0
    for value, count in enumerate(histogram):
        cumulative += count
        if cumulative > target:
            return float(value)
    return 255.0


def measure_scan(path: Path, rotation: int, crop: Sequence[int], trim: float) -> dict:
    with Image.open(path) as source:
        image = rotate_image(source.convert("L"), rotation)

    if len(crop) != 4:
        raise ValueError(f"crop for {path} must contain x0,y0,x1,y1")
    x0, y0, x1, y1 = map(int, crop)
    if not (0 <= x0 < x1 <= image.width and 0 <= y0 < y1 <= image.height):
        raise ValueError(f"crop {crop} is outside rotated image {image.size} for {path}")
    if not (0.0 <= trim < 0.45):
        raise ValueError("band_trim must be in [0, 0.45)")

    medians: list[float] = []
    p10: list[float] = []
    p90: list[float] = []
    band_boxes: list[list[int]] = []
    band_height = (y1 - y0) / LEVEL_COUNT
    for level in range(LEVEL_COUNT):
        top_f = y0 + (level + trim) * band_height
        bottom_f = y0 + (level + 1.0 - trim) * band_height
        top = max(y0, int(math.ceil(top_f)))
        bottom = min(y1, int(math.floor(bottom_f)))
        box = (x0, top, x1, bottom)
        histogram = image.crop(box).histogram()
        medians.append(histogram_quantile(histogram, 0.5))
        p10.append(histogram_quantile(histogram, 0.1))
        p90.append(histogram_quantile(histogram, 0.9))
        band_boxes.append(list(box))

    return {
        "path": str(path),
        "rotation": rotation,
        "image_size_after_rotation": list(image.size),
        "crop": [x0, y0, x1, y1],
        "band_boxes": band_boxes,
        "median": medians,
        "p10": p10,
        "p90": p90,
        "_image": image,
    }


def isotonic_non_decreasing(values: Sequence[float]) -> list[float]:
    """Equal-weight pool-adjacent-violators regression."""
    blocks: list[list[float]] = []  # [start, end, weight, mean]
    for index, value in enumerate(values):
        blocks.append([float(index), float(index), 1.0, float(value)])
        while len(blocks) >= 2 and blocks[-2][3] > blocks[-1][3]:
            right = blocks.pop()
            left = blocks.pop()
            weight = left[2] + right[2]
            mean = (left[3] * left[2] + right[3] * right[2]) / weight
            blocks.append([left[0], right[1], weight, mean])

    result = [0.0] * len(values)
    for start, end, _weight, mean in blocks:
        for index in range(int(start), int(end) + 1):
            result[index] = mean
    return result


def collapse_plateaus(values: Sequence[float]) -> list[tuple[float, float]]:
    """Return (measured value, mean physical level) anchors."""
    anchors: list[tuple[float, float]] = []
    start = 0
    while start < len(values):
        end = start
        while end + 1 < len(values) and abs(values[end + 1] - values[start]) < 1e-9:
            end += 1
        anchors.append((values[start], (start + end) / 2.0))
        start = end + 1
    return anchors


def inverse_curve(target: float, anchors: Sequence[tuple[float, float]]) -> float:
    if target <= anchors[0][0]:
        return anchors[0][1]
    if target >= anchors[-1][0]:
        return anchors[-1][1]
    for (value0, level0), (value1, level1) in zip(anchors, anchors[1:]):
        if target <= value1:
            if value1 <= value0:
                return (level0 + level1) / 2.0
            ratio = (target - value0) / (value1 - value0)
            return level0 + ratio * (level1 - level0)
    return anchors[-1][1]


def build_mapping(fitted: Sequence[float]) -> tuple[list[float], list[int]]:
    anchors = collapse_plateaus(fitted)
    black = fitted[0]
    white = fitted[-1]
    levels: list[float] = []
    fixed: list[int] = []
    for gray in range(256):
        target = black + (white - black) * gray / 255.0
        level = max(0.0, min(15.0, inverse_curve(target, anchors)))
        levels.append(level)
        fixed.append(max(0, min(15 * FP_ONE, round(level * FP_ONE))))
    return levels, fixed


def draw_overlay(result: dict, output_path: Path) -> None:
    image = result["_image"].convert("RGB")
    draw = ImageDraw.Draw(image)
    crop = result["crop"]
    draw.rectangle(crop, outline=(255, 0, 0), width=5)
    for level, box in enumerate(result["band_boxes"]):
        draw.rectangle(box, outline=(0, 180, 255), width=2)
        draw.text((box[0] + 8, box[1] + 5), str(level), fill=(255, 0, 0))
    image.thumbnail((1200, 1200), Image.Resampling.LANCZOS)
    image.save(output_path)


def draw_chart(
    scan_values: Sequence[Sequence[float]],
    average: Sequence[float],
    fitted: Sequence[float],
    mapping: Sequence[float],
    output_path: Path,
) -> None:
    width, height = 1200, 760
    margin_left, margin_right, margin_top, margin_bottom = 85, 45, 55, 75
    panel_gap = 75
    panel_height = (height - margin_top - margin_bottom - panel_gap) // 2
    image = Image.new("RGB", (width, height), "white")
    draw = ImageDraw.Draw(image)
    font = ImageFont.load_default()

    def axes(top: int, bottom: int, y_max: float, title: str, y_label: str) -> tuple:
        left, right = margin_left, width - margin_right
        draw.rectangle((left, top, right, bottom), outline=(80, 80, 80), width=1)
        for tick in range(16):
            x = left + tick * (right - left) / 15
            draw.line((x, bottom, x, bottom + 5), fill=(80, 80, 80))
            draw.text((x - 4, bottom + 9), str(tick), fill="black", font=font)
        for step in range(6):
            value = y_max * step / 5
            y = bottom - step * (bottom - top) / 5
            draw.line((left, y, right, y), fill=(225, 225, 225))
            draw.text((8, y - 5), f"{value:.0f}", fill="black", font=font)
        draw.text((left, top - 25), title, fill="black", font=font)
        draw.text((left, bottom + 35), "physical 4-bit level", fill="black", font=font)
        draw.text((8, top - 20), y_label, fill="black", font=font)
        return left, right, top, bottom

    def plot(points: Iterable[tuple[float, float]], box: tuple, y_max: float, color: tuple, width_px: int) -> None:
        left, right, top, bottom = box
        pixels = []
        for x_value, y_value in points:
            x = left + x_value * (right - left) / 15.0
            y = bottom - y_value * (bottom - top) / y_max
            pixels.append((x, y))
        if len(pixels) > 1:
            draw.line(pixels, fill=color, width=width_px)

    top_box = axes(margin_top, margin_top + panel_height, 255.0, "Measured scanner response", "scan code")
    colors = [(90, 150, 230), (230, 150, 70), (130, 130, 130), (130, 70, 180)]
    for index, values in enumerate(scan_values):
        plot(enumerate(values), top_box, 255.0, colors[index % len(colors)], 2)
    plot(enumerate(average), top_box, 255.0, (0, 100, 210), 4)
    plot(enumerate(fitted), top_box, 255.0, (220, 30, 30), 3)
    draw.text((width - 360, margin_top + 10), "blue: average   red: monotonic fit", fill="black", font=font)

    second_top = margin_top + panel_height + panel_gap
    bottom_box = axes(second_top, second_top + panel_height, 15.0, "Inverse calibration map", "physical level")
    map_points = ((gray * 15.0 / 255.0, mapping[gray]) for gray in range(256))
    plot(map_points, bottom_box, 15.0, (20, 130, 40), 4)
    plot(((0, 0), (15, 15)), bottom_box, 15.0, (150, 150, 150), 2)
    draw.text((width - 330, second_top + 10), "green: calibrated   gray: uncalibrated", fill="black", font=font)
    image.save(output_path)


def write_header(path: Path, fixed: Sequence[int], symbol: str) -> None:
    lines = [
        "#pragma once",
        "",
        "#include <stdint.h>",
        "",
        "// Generated by tools/gray_scan_calibrator.py.",
        "// Input gray 0..255 -> physical E-Ink level 0..15 in unsigned 8.8.",
        "// Feed this value into error diffusion before quantizing to 4 bits.",
        f"static const uint16_t {symbol}[256] = {{",
    ]
    for offset in range(0, 256, 8):
        values = ", ".join(f"{value:4d}" for value in fixed[offset : offset + 8])
        lines.append(f"    {values},")
    lines.extend(["};", ""])
    path.write_text("\n".join(lines), encoding="utf-8")


def resolve_path(config_dir: Path, value: str) -> Path:
    path = Path(value)
    return path if path.is_absolute() else (config_dir / path).resolve()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", required=True, type=Path, help="JSON scan configuration")
    parser.add_argument("--out", required=True, type=Path, help="output file prefix")
    args = parser.parse_args()

    config_path = args.config.resolve()
    config = json.loads(config_path.read_text(encoding="utf-8"))
    trim = float(config.get("band_trim", 0.25))
    scans = config.get("scans", [])
    if not scans:
        raise ValueError("configuration contains no scans")

    results = []
    for scan in scans:
        path = resolve_path(config_path.parent, scan["path"])
        result = measure_scan(path, int(scan.get("rotation", 0)), scan["crop"], trim)
        results.append(result)

    scan_medians = [result["median"] for result in results]
    average = [statistics.fmean(values) for values in zip(*scan_medians)]
    fitted = isotonic_non_decreasing(average)
    mapping, fixed = build_mapping(fitted)

    out_prefix = args.out.resolve()
    out_prefix.parent.mkdir(parents=True, exist_ok=True)
    for index, result in enumerate(results, start=1):
        draw_overlay(result, Path(f"{out_prefix}.scan{index}.png"))
    draw_chart(scan_medians, average, fitted, mapping, Path(f"{out_prefix}.curve.png"))

    symbol = str(config.get("c_symbol", "kGrayCalibrationLevelFP"))
    write_header(Path(f"{out_prefix}.h"), fixed, symbol)
    serializable_results = []
    for result in results:
        serializable_results.append({key: value for key, value in result.items() if key != "_image"})
    report = {
        "format": 1,
        "description": "Scanner-code-linear inverse gray calibration for pre-quantization error diffusion",
        "band_trim": trim,
        "scans": serializable_results,
        "average_scan_code": average,
        "monotonic_scan_code": fitted,
        "delta_between_levels": [fitted[i + 1] - fitted[i] for i in range(15)],
        "mapping_physical_level": mapping,
        "mapping_u8_8": fixed,
        "c_symbol": symbol,
    }
    Path(f"{out_prefix}.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")

    print("level : " + " ".join(f"{level:>5}" for level in range(16)))
    for index, medians in enumerate(scan_medians, start=1):
        print(f"scan{index}: " + " ".join(f"{value:5.1f}" for value in medians))
    print("mean  : " + " ".join(f"{value:5.1f}" for value in average))
    print("fit   : " + " ".join(f"{value:5.1f}" for value in fitted))
    print(f"wrote: {out_prefix}.json/.h/.curve.png and scan overlays")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
