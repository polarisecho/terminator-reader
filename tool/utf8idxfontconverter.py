import argparse
import os
import struct

from PIL import Image, ImageFont, ImageDraw

DEFAULT_OUT_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_COMBINED_NAME = "default_font_100"

# Jobs: list of dicts with ranges/font/fallback/name/height. Add more as needed.
FONT_JOBS = [
	{
		"name": "default_font_100",
		"ranges": "00-FF",
		"font": "cour.ttf",
		"fallback": "cour.ttf",
		"height": 100,
	},
	{
		"name": "default_font_100",
		"ranges": "0100-024F",
		"font": "cour.ttf",
		"fallback": "cour.ttf",
		"height": 100,
	},
	{
		"name": "default_font_100",
		"ranges": "0370-04FF",
		"font": "cour.ttf",
		"fallback": "cour.ttf",
		"height": 100,
	},
	{
		"name": "default_font_100",
		"ranges": "2000-206F",
		"font": "cour.ttf",
		"fallback": "cour.ttf",
		"height": 100,
	},
	{
		"name": "default_font_100",
		"ranges": "20A0-20CF",
		"font": "cour.ttf",
		"fallback": "cour.ttf",
		"height": 100,
	},


	{
		"name": "default_font_100",
		"ranges": "3000-303F",
		"font": "fzyx.otf",
		"fallback": "systb.otf",
		"height": 100,
	},
	{
		"name": "default_font_100",
		"ranges": "4E00-9FFF",
		"font": "fzyx.otf",
		"fallback": "systb.otf",
		"height": 100,
	},
	{
		"name": "default_font_100",
		"ranges": "FF00-FFEF",
		"font": "fzyx.otf",
		"fallback": "systb.otf",
		"height": 100,
	},

]


def _parse_int(value: str) -> int:
	has_hex = any(c in value for c in "abcdefABCDEF")
	return int(value, 16 if has_hex else 10)


def parse_ranges(ranges_text: str):
	ranges = []
	for part in ranges_text.split(","):
		part = part.strip()
		if not part:
			continue
		if "-" in part:
			left, right = part.split("-", 1)
			start = _parse_int(left.strip())
			end = _parse_int(right.strip())
		else:
			start = end = _parse_int(part)
		if end < start:
			raise ValueError(f"Invalid range: {part}")
		ranges.append((start, end))
	return ranges


def clamp_u8(value: int, name: str) -> int:
	if value < 0:
		print(f"Warn: {name} < 0, clamp to 0")
		return 0
	if value > 255:
		print(f"Warn: {name} > 255, clamp to 255")
		return 255
	return value


def pack_4bpp(img: Image.Image) -> bytes:
	w, h = img.size
	if hasattr(img, "get_flattened_data"):
		pixels = list(img.get_flattened_data())
	else:
		pixels = list(img.getdata())
	out = bytearray()
	for y in range(h):
		row = pixels[y * w:(y + 1) * w]
		for x in range(0, w, 2):
			hi = ((255 - row[x]) * 15 + 127) // 255
			lo = 0
			if x + 1 < w:
				lo = ((255 - row[x + 1]) * 15 + 127) // 255
			out.append((hi << 4) | lo)
	return bytes(out)


def render_glyph(font: ImageFont.FreeTypeFont, fallback_font: ImageFont.FreeTypeFont, cp: int, glyph_height: int):
	ch = chr(cp)
	try:
		bbox = font.getbbox(ch)
		if bbox is None and fallback_font is not None:
			bbox = fallback_font.getbbox(ch)
			if bbox is not None:
				font = fallback_font
		if bbox is None:
			return 0, 0, 0, 0, b""
		x0, y0, x1, y1 = bbox
		w = max(0, x1 - x0)
		h = max(0, y1 - y0)
		if w == 0 or h == 0:
			return 0, 0, 0, 0, b""
		pad_left = max(0, -x0)
		pad_top = max(0, -y0)
		img_w = w + pad_left
		img_h = h + pad_top
		if img_h < glyph_height:
			img_h = glyph_height
		img = Image.new("L", (img_w, img_h), 0)
		draw = ImageDraw.Draw(img)
		draw.text((pad_left - x0, pad_top - y0), ch, font=font, fill=255)
		if img_h > glyph_height:
			img = img.crop((0, 0, img_w, glyph_height))

		try:
			adv = int(round(font.getlength(ch)))
		except Exception:
			adv = font.getsize(ch)[0]

		glyph_width = clamp_u8(img_w, "glyph_width")
		glyph_offset_width = clamp_u8(max(0, x0), "glyph_offset_width")
		glyph_offset_height = clamp_u8(max(0, y0), "glyph_offset_height")
		advance_width = clamp_u8(adv, "advance_width")

		data = pack_4bpp(img)
		return glyph_width, glyph_offset_width, glyph_offset_height, advance_width, data
	except Exception:
		return 0, 0, 0, 0, b""


def measure_glyph_height(font: ImageFont.FreeTypeFont, fallback_font: ImageFont.FreeTypeFont, cp: int) -> int:
	ch = chr(cp)
	try:
		bbox = font.getbbox(ch)
		if bbox is None and fallback_font is not None:
			bbox = fallback_font.getbbox(ch)
		if bbox is None:
			return 0
		x0, y0, x1, y1 = bbox
		w = max(0, x1 - x0)
		h = max(0, y1 - y0)
		if w == 0 or h == 0:
			return 0
		pad_top = max(0, -y0)
		return h + pad_top
	except Exception:
		return 0


def has_glyph(font: ImageFont.FreeTypeFont, fallback_font: ImageFont.FreeTypeFont, cp: int) -> bool:
	ch = chr(cp)
	try:
		bbox = font.getbbox(ch)
		if bbox is None:
			if fallback_font is None:
				return False
			bbox = fallback_font.getbbox(ch)
			if bbox is None:
				return False
		x0, y0, x1, y1 = bbox
		return (x1 - x0) > 0 and (y1 - y0) > 0
	except Exception:
		return False


def build(font_path: str, fallback_path: str, name: str, ranges_text: str, height: int, out_dir: str, auto_split: bool, dump_ranges: bool):
	input_ranges = parse_ranges(ranges_text)
	if not os.path.isfile(font_path):
		raise FileNotFoundError(f"Font file not found: {font_path}")
	try:
		font = ImageFont.truetype(font_path, height)
	except OSError as exc:
		raise OSError(f"Cannot open font file: {font_path}") from exc
	fallback_font = None
	if fallback_path:
		if not os.path.isfile(fallback_path):
			raise FileNotFoundError(f"Fallback font file not found: {fallback_path}")
		try:
			fallback_font = ImageFont.truetype(fallback_path, height)
		except OSError as exc:
			raise OSError(f"Cannot open fallback font file: {fallback_path}") from exc

	max_glyph_height = 0
	for start, end in input_ranges:
		for cp in range(start, end + 1):
			gh = measure_glyph_height(font, fallback_font, cp)
			if gh > max_glyph_height:
				max_glyph_height = gh
	if 0 < max_glyph_height < height:
		height = max_glyph_height

	if auto_split:
		auto_ranges = []
		for start, end in input_ranges:
			run_start = None
			for cp in range(start, end + 1):
				if has_glyph(font, fallback_font, cp):
					if run_start is None:
						run_start = cp
				else:
					if run_start is not None:
						auto_ranges.append((run_start, cp - 1))
						run_start = None
			if run_start is not None:
				auto_ranges.append((run_start, end))
		ranges = auto_ranges
	else:
		ranges = input_ranges

	header = struct.pack("<HHHH", 0x0100, len(ranges), height, 4)
	range_entries = []
	glyph_infos = []
	data_blob = bytearray()

	glyph_info_size = 12
	range_entry_size = 12
	header_size = 8

	info_offset = header_size + len(ranges) * range_entry_size

	missing = 0
	printed = 0

	for (start, end) in ranges:
		count = end - start + 1
		range_entries.append((start, count, info_offset))

		for cp in range(start, end + 1):
			gw, ox, oy, adv, data = render_glyph(font, fallback_font, cp, height)
			if len(data) == 0:
				missing += 1
			else:
				printed += 1
			data_offset = len(data_blob)
			data_size = len(data)
			glyph_infos.append(struct.pack("<HBBBBIH", cp & 0xFFFF, gw, ox, oy, adv, data_offset, data_size))
			data_blob.extend(data)

		info_offset += count * glyph_info_size

	fdx_path = os.path.join(out_dir, f"{name}.fdx")
	fnt_path = os.path.join(out_dir, f"{name}.fnt")

	with open(fdx_path, "wb") as fdx:
		fdx.write(header)
		for start, count, offset in range_entries:
			fdx.write(struct.pack("<III", start, count, offset))
		for gi in glyph_infos:
			fdx.write(gi)

	with open(fnt_path, "wb") as fnt:
		fnt.write(data_blob)

	print(f"FDX: {fdx_path}")
	print(f"FNT: {fnt_path}")
	print(f"Glyphs: total={len(glyph_infos)} rendered={printed} empty={missing}")
	print(f"FNT bytes: {len(data_blob)}")
	if auto_split:
		print(f"Ranges: {len(ranges)} (auto) from {len(input_ranges)} input ranges")
	if dump_ranges:
		print("Ranges list:")
		for start, end in ranges:
			print(f"  {start:04X}-{end:04X} ({end - start + 1})")


def build_jobs_combined(jobs, out_dir: str, auto_split: bool, dump_ranges: bool):
	if not jobs:
		raise ValueError("FONT_JOBS is empty")

	name = jobs[0].get("name") or DEFAULT_COMBINED_NAME
	height = jobs[0].get("height")
	if not height:
		raise ValueError("First job must include height")

	job_entries = []
	for job in jobs:
		if job.get("height") != height:
			print(f"Warn: height mismatch for {job.get('name','?')}, using {height}")
		font_path = job["font"]
		fallback_path = job.get("fallback")
		if not os.path.isfile(font_path):
			raise FileNotFoundError(f"Font file not found: {font_path}")
		try:
			font = ImageFont.truetype(font_path, height)
		except OSError as exc:
			raise OSError(f"Cannot open font file: {font_path}") from exc
		fallback_font = None
		if fallback_path:
			if not os.path.isfile(fallback_path):
				raise FileNotFoundError(f"Fallback font file not found: {fallback_path}")
			try:
				fallback_font = ImageFont.truetype(fallback_path, height)
			except OSError as exc:
				raise OSError(f"Cannot open fallback font file: {fallback_path}") from exc
		ranges = parse_ranges(job["ranges"])
		job_entries.append((font, fallback_font, ranges))

	max_glyph_height = 0
	for font, fallback_font, ranges in job_entries:
		for start, end in ranges:
			for cp in range(start, end + 1):
				gh = measure_glyph_height(font, fallback_font, cp)
				if gh > max_glyph_height:
					max_glyph_height = gh
	if 0 < max_glyph_height < height:
		height = max_glyph_height
		job_entries = []
		for job in jobs:
			font_path = job["font"]
			fallback_path = job.get("fallback")
			font = ImageFont.truetype(font_path, height)
			fallback_font = None
			if fallback_path:
				fallback_font = ImageFont.truetype(fallback_path, height)
			ranges = parse_ranges(job["ranges"])
			job_entries.append((font, fallback_font, ranges))

	combined_ranges = []
	for font, fallback_font, ranges in job_entries:
		if auto_split:
			auto_ranges = []
			for start, end in ranges:
				run_start = None
				for cp in range(start, end + 1):
					if has_glyph(font, fallback_font, cp):
						if run_start is None:
							run_start = cp
					else:
						if run_start is not None:
							auto_ranges.append((run_start, cp - 1))
							run_start = None
				if run_start is not None:
					auto_ranges.append((run_start, end))
			ranges = auto_ranges
		for start, end in ranges:
			combined_ranges.append((start, end, font, fallback_font))

	header = struct.pack("<HHHH", 0x0100, len(combined_ranges), height, 4)
	range_entries = []
	glyph_infos = []
	data_blob = bytearray()

	glyph_info_size = 12
	range_entry_size = 12
	header_size = 8

	info_offset = header_size + len(combined_ranges) * range_entry_size

	missing = 0
	printed = 0

	for start, end, font, fallback_font in combined_ranges:
		count = end - start + 1
		range_entries.append((start, count, info_offset))
		for cp in range(start, end + 1):
			gw, ox, oy, adv, data = render_glyph(font, fallback_font, cp, height)
			if len(data) == 0:
				missing += 1
			else:
				printed += 1
			data_offset = len(data_blob)
			data_size = len(data)
			glyph_infos.append(struct.pack("<HBBBBIH", cp & 0xFFFF, gw, ox, oy, adv, data_offset, data_size))
			data_blob.extend(data)
		info_offset += count * glyph_info_size

	fdx_path = os.path.join(out_dir, f"{name}.fdx")
	fnt_path = os.path.join(out_dir, f"{name}.fnt")

	with open(fdx_path, "wb") as fdx:
		fdx.write(header)
		for start, count, offset in range_entries:
			fdx.write(struct.pack("<III", start, count, offset))
		for gi in glyph_infos:
			fdx.write(gi)

	with open(fnt_path, "wb") as fnt:
		fnt.write(data_blob)

	print(f"FDX: {fdx_path}")
	print(f"FNT: {fnt_path}")
	print(f"Glyphs: total={len(glyph_infos)} rendered={printed} empty={missing}")
	print(f"FNT bytes: {len(data_blob)}")
	if dump_ranges:
		print("Ranges list:")
		for start, count, _ in range_entries:
			end = start + count - 1
			print(f"  {start:04X}-{end:04X} ({count})")


def main():
	parser = argparse.ArgumentParser(description="UTF-8 font index/data converter")
	parser.add_argument("--font", help="Path to .ttf/.otf font")
	parser.add_argument("--name", help="Output name (no extension)")
	parser.add_argument("--ranges", help="Unicode ranges, e.g. 4E00-9FFF,3400-4DBF")
	parser.add_argument("--height", type=int, help="Glyph height in pixels")
	parser.add_argument("--fallback-font", help="Fallback font for missing glyphs")
	parser.add_argument("--out", default=DEFAULT_OUT_DIR, help="Output directory")
	parser.add_argument("--auto-split", action="store_true", help="Auto split ranges by existing glyphs")
	parser.add_argument("--dump-ranges", action="store_true", help="Print final ranges list")
	parser.add_argument("--use-jobs", action="store_true", help="Use FONT_JOBS list")
	args = parser.parse_args()

	if args.use_jobs or not (args.font and args.name and args.ranges and args.height):
		os.makedirs(DEFAULT_OUT_DIR, exist_ok=True)
		build_jobs_combined(FONT_JOBS, DEFAULT_OUT_DIR, args.auto_split, args.dump_ranges)
		return

	os.makedirs(args.out, exist_ok=True)
	build(args.font, args.fallback_font, args.name, args.ranges, args.height, args.out, args.auto_split, args.dump_ranges)


if __name__ == "__main__":
	main()
