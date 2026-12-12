import argparse
import os
import struct
import unicodedata

from PIL import Image, ImageFont, ImageDraw

TOOL_DIR = os.path.dirname(os.path.abspath(__file__))
CHINESE_FONT = "zh1.otf"
CHINESE_FALLBACK = "zh2.otf"
BASELINE_FONT = os.path.join(TOOL_DIR, CHINESE_FONT)
DEFAULT_OUT_DIR = os.path.join(TOOL_DIR, "SD_MIN", "font")
DEFAULT_ASCII_DIR = os.path.join(TOOL_DIR, "..", "tmp", "ascii-fonts")
DEFAULT_COMBINED_NAME = "default_font_80"
DEFAULT_FONT_SIZES = (40, 60, 72, 80, 100)
FLASH_SOURCE_SIZES = (40, 60, 80, 100, 120)
GENERAL_STANDARD_CHINESE = os.path.join(TOOL_DIR, "general_standard_chinese_bmp.txt")
READER_EXTRA_SYMBOLS = os.path.join(TOOL_DIR, "reader_extra_symbols.txt")
LATIN_FONT = "eng1.ttf"
LATIN_FALLBACK = "eng2.ttf"
FONT_INDEX_VERSION = 0x0300
PAGED_INDEX_VERSION = 0x0400
GLYPH_GROUP_SIZE = 32

# Also keep common traditional forms when they are supplied by zh2.
COMMON_TRADITIONAL = frozenset(map(ord,
    "臺灣裏裡爲衆眾說讀寫學國體書車馬門風長萬與為廳廠廣關開時對頭會"
    "畫話點網檔線頁圖片標題號數種總實際從讓應當這個們來過還進連邊選擇"
    "聽見觀覺識記憶認識屬於則過發現電腦遊戲開啟關閉編輯設定變換轉動運"
    "漢語華東樂後裡陽陰劉張陳趙楊蕭羅鄧鄭鍾鐘鄒顧歐龐盧韓簡葉蘇馮黃"
    "龍龜齒齡瑪麗維絲綠紅藍銀鐵鋼錢鎮鎖舊夢齊齋軒軟較輕輛載隨隱顯"
    "斷續纔繼經濟資產無盡幾麼麼樣願萬歲親愛歡樂喫喝飯飽餓飲鹽醬麵"
    "臉額頰頸鬍髮鬆鬚襯補襪鞋袋褲襖婦媽嬸孫關係溫濕熱涼凍準確隻隻"
    "藥療醫癒病癥護壓傷損壞難備體驗證試費財貴賣買貨債責應該許藉"
    "詩詞該議讓話講譯謝諒誤詐諾諸課導團隊營軍戰鬥爭奪勝敗歲紀傳"
    "颱滅灑淚淨淺漸滬滯漢灘灌濃濟潔澤澆灣瀾滾濱嶺嶼嶽峽巖巒島"
))

# Jobs: list of dicts with ranges/font/fallback/name/height. Add more as needed.
FONT_JOBS = [
	{
		"name": "default_font_80",
		"ranges": "30-39",
		"font": LATIN_FALLBACK,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_80",
		"ranges": "00-FF",
		"font": LATIN_FONT,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_80",
		"ranges": "0100-024F",
		"font": LATIN_FONT,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"ranges": "0370-04FF",
		"font": LATIN_FALLBACK,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"ranges": "2000-206F",
		"font": LATIN_FONT,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"ranges": "20A0-20CF",
		"font": LATIN_FONT,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		# All visible BMP punctuation, symbols and numbers supported by the
		# Latin fonts. Earlier jobs keep priority for overlaps such as digits.
		"unicode_category_prefixes": "PSN",
		"font": LATIN_FONT,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		# Complete the same symbol categories from the Chinese font pair.
		"unicode_category_prefixes": "PSN",
		"font": CHINESE_FONT,
		"fallback": CHINESE_FALLBACK,
		"height": 80,
	},


	{
		"name": "default_font_50",
		"ranges": "3000-303F",
		"font": CHINESE_FONT,
		"fallback": CHINESE_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"codepoints_file": GENERAL_STANDARD_CHINESE,
		"font": CHINESE_FONT,
		"fallback": CHINESE_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		# Fill the complete original CJK Unified Ideographs block. zh1 keeps
		# its established glyphs; Source Han Serif supplies uncommon entries.
		"ranges": "4E00-9FFF",
		"font": CHINESE_FONT,
		"fallback": CHINESE_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"ranges": "0300-036F,2150-215F",
		"font": LATIN_FALLBACK,
		"fallback": LATIN_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"ranges": "3040-309F,30A0-30FF",
		"font": CHINESE_FONT,
		"fallback": CHINESE_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"codepoints_file": READER_EXTRA_SYMBOLS,
		"font": CHINESE_FONT,
		"fallback": CHINESE_FALLBACK,
		"height": 80,
	},
	{
		"name": "default_font_50",
		"ranges": "FF00-FFEF",
		"font": CHINESE_FONT,
		"fallback": CHINESE_FALLBACK,
		"height": 80,
	},

]


def make_font_jobs(height: int):
	"""Create one combined-font job set for the requested pixel height."""
	name = f"default_font_{height}"
	jobs = []
	for template in FONT_JOBS:
		job = dict(template)
		job["name"] = name
		job["height"] = height
		job["font"] = os.path.join(TOOL_DIR, template["font"])
		if template.get("fallback"):
			job["fallback"] = os.path.join(TOOL_DIR, template["fallback"])
		jobs.append(job)
	return jobs


def _parse_int(value: str) -> int:
	# Unicode ranges are conventionally written as hexadecimal code points.
	# Treat numeric-only values such as 2000 and 3000 as U+2000/U+3000 too.
	return int(value, 16)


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


def codepoints_to_ranges(codepoints):
	values = sorted(set(codepoints))
	if not values:
		return []
	ranges = []
	start = previous = values[0]
	for cp in values[1:]:
		if cp == previous + 1:
			previous = cp
			continue
		ranges.append((start, previous))
		start = previous = cp
	ranges.append((start, previous))
	return ranges


def load_codepoint_ranges(path: str):
	with open(path, "r", encoding="utf-8") as source:
		codepoints = []
		for line in source:
			line = line.split("#", 1)[0]
			for token in line.split():
				if "-" in token:
					start, end = (int(part, 16) for part in token.split("-", 1))
					codepoints.extend(range(start, end + 1))
				else:
					codepoints.append(int(token, 16))
	return codepoints_to_ranges(codepoints)


def job_ranges(job):
	if job.get("codepoints_file"):
		return load_codepoint_ranges(job["codepoints_file"])
	if job.get("unicode_category_prefixes"):
		prefixes = tuple(job["unicode_category_prefixes"])
		codepoints = [
			cp for cp in range(0x10000)
			if unicodedata.category(chr(cp)).startswith(prefixes)
		]
		return codepoints_to_ranges(codepoints)
	return parse_ranges(job["ranges"])


def clamp_u8(value: int, name: str) -> int:
	if value < 0:
		print(f"Warn: {name} < 0, clamp to 0")
		return 0
	if value > 255:
		print(f"Warn: {name} > 255, clamp to 255")
		return 255
	return value


def font_codepoints(font_path: str):
	"""Read Unicode code points from a TrueType/OpenType cmap table."""
	with open(font_path, "rb") as source:
		data = source.read()
	num_tables = struct.unpack_from(">H", data, 4)[0]
	cmap_offset = None
	for index in range(num_tables):
		offset = 12 + index * 16
		tag, _, table_offset, _ = struct.unpack_from(">4sIII", data, offset)
		if tag == b"cmap":
			cmap_offset = table_offset
			break
	if cmap_offset is None:
		return set()

	num_subtables = struct.unpack_from(">H", data, cmap_offset + 2)[0]
	codepoints = set()
	seen = set()
	for index in range(num_subtables):
		record = cmap_offset + 4 + index * 8
		platform, encoding, relative = struct.unpack_from(">HHI", data, record)
		if platform not in (0, 3):
			continue
		subtable = cmap_offset + relative
		if subtable in seen:
			continue
		seen.add(subtable)
		format_number = struct.unpack_from(">H", data, subtable)[0]
		if format_number == 4:
			seg_count = struct.unpack_from(">H", data, subtable + 6)[0] // 2
			end_base = subtable + 14
			start_base = end_base + seg_count * 2 + 2
			for segment in range(seg_count):
				end = struct.unpack_from(">H", data, end_base + segment * 2)[0]
				start = struct.unpack_from(">H", data, start_base + segment * 2)[0]
				if start == 0xFFFF:
					continue
				delta, = struct.unpack_from(">h", data, start_base + seg_count * 2 + segment * 2)
				offset, = struct.unpack_from(">H", data, start_base + seg_count * 4 + segment * 2)
				if not offset:
					codepoints.update(cp for cp in range(start, end + 1) if (cp + delta) & 0xFFFF)
					continue
				first = start_base + seg_count * 4 + segment * 2 + offset
				for cp in range(start, end + 1):
					glyph, = struct.unpack_from(">H", data, first + (cp - start) * 2)
					if glyph and (glyph + delta) & 0xFFFF:
						codepoints.add(cp)
		elif format_number == 12:
			groups = struct.unpack_from(">I", data, subtable + 12)[0]
			for group in range(groups):
				start, end, glyph = struct.unpack_from(">III", data, subtable + 16 + group * 12)
				codepoints.update(range(start + (glyph == 0), end + 1))
	return codepoints


def load_font(font_path: str, height: int):
	font = ImageFont.truetype(font_path, height)
	font.supported_codepoints = font_codepoints(font_path)
	# Normalize every source font to the main Chinese font's baseline. The
	# bitmap remains in .fnt; its logical top offset remains in the FDX record.
	reference = ImageFont.truetype(BASELINE_FONT, height)
	font.baseline_shift = reference.getmetrics()[0] - font.getmetrics()[0]
	return font


def font_has_codepoint(font: ImageFont.FreeTypeFont, cp: int):
	return cp in getattr(font, "supported_codepoints", ())


def measure_advance(font: ImageFont.FreeTypeFont, fallback_font: ImageFont.FreeTypeFont, cp: int) -> int:
	"""Measure a logical advance even when a blank glyph has no bitmap."""
	if not font_has_codepoint(font, cp):
		if fallback_font is None or not font_has_codepoint(fallback_font, cp):
			return 0
		font = fallback_font
	ch = chr(cp)
	try:
		return clamp_u8(int(round(font.getlength(ch))), "advance_width")
	except Exception:
		return clamp_u8(font.getsize(ch)[0], "advance_width")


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
		if not font_has_codepoint(font, cp):
			if fallback_font is None or not font_has_codepoint(fallback_font, cp):
				return 0, 0, 0, 0, b""
			font = fallback_font
		bbox = font.getbbox(ch)
		if bbox is None:
			return 0, 0, 0, 0, b""
		x0, y0, x1, y1 = bbox
		w = max(0, x1 - x0)
		h = max(0, y1 - y0)
		if w == 0 or h == 0:
			return 0, 0, 0, 0, b""
		pad_left = max(0, -x0)
		pad_top = max(0, -y0)
		normalized_y = y0 + getattr(font, "baseline_shift", 0)
		top_crop = max(0, -normalized_y)
		img_w = w + pad_left
		img_h = h + pad_top
		if img_h < glyph_height:
			img_h = glyph_height
		img = Image.new("L", (img_w, img_h), 0)
		draw = ImageDraw.Draw(img)
		draw.text((pad_left - x0, pad_top - y0), ch, font=font, fill=255)
		if top_crop:
			img = img.crop((0, top_crop, img_w, img_h))
			padded = Image.new("L", (img_w, max(glyph_height, img.height)), 0)
			padded.paste(img, (0, 0))
			img = padded
		if img_h > glyph_height:
			img = img.crop((0, 0, img_w, glyph_height))

		try:
			adv = int(round(font.getlength(ch)))
		except Exception:
			adv = font.getsize(ch)[0]

		glyph_width = clamp_u8(img_w, "glyph_width")
		glyph_offset_width = clamp_u8(max(0, x0), "glyph_offset_width")
		glyph_offset_height = clamp_u8(max(0, normalized_y), "glyph_offset_height")
		advance_width = clamp_u8(adv, "advance_width")

		data = pack_4bpp(img)
		return glyph_width, glyph_offset_width, glyph_offset_height, advance_width, data
	except Exception:
		return 0, 0, 0, 0, b""


def measure_glyph_height(font: ImageFont.FreeTypeFont, fallback_font: ImageFont.FreeTypeFont, cp: int) -> int:
	ch = chr(cp)
	try:
		if not font_has_codepoint(font, cp):
			if fallback_font is None or not font_has_codepoint(fallback_font, cp):
				return 0
			font = fallback_font
		bbox = font.getbbox(ch)
		if bbox is None:
			return 0
		x0, y0, x1, y1 = bbox
		w = max(0, x1 - x0)
		h = max(0, y1 - y0)
		if w == 0 or h == 0:
			return 0
		normalized_y = y0 + getattr(font, "baseline_shift", 0)
		return h + max(0, normalized_y)
	except Exception:
		return 0


def has_glyph(font: ImageFont.FreeTypeFont, fallback_font: ImageFont.FreeTypeFont, cp: int) -> bool:
	return font_has_codepoint(font, cp) or (
		fallback_font is not None and font_has_codepoint(fallback_font, cp))


def build(font_path: str, fallback_path: str, name: str, ranges_text: str, height: int, out_dir: str, auto_split: bool, dump_ranges: bool):
	input_ranges = parse_ranges(ranges_text)
	if not os.path.isfile(font_path):
		raise FileNotFoundError(f"Font file not found: {font_path}")
	try:
		font = load_font(font_path, height)
	except OSError as exc:
		raise OSError(f"Cannot open font file: {font_path}") from exc
	fallback_font = None
	if fallback_path:
		if not os.path.isfile(fallback_path):
			raise FileNotFoundError(f"Fallback font file not found: {fallback_path}")
		try:
			fallback_font = load_font(fallback_path, height)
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
		font = load_font(font_path, height)
		if fallback_path:
			fallback_font = load_font(fallback_path, height)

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

	glyph_sources = {}
	for start, end in ranges:
		for cp in range(start, end + 1):
			if has_glyph(font, fallback_font, cp):
				glyph_sources.setdefault(cp, (font, fallback_font))

	glyph_infos = []
	data_blob = bytearray()
	printed = 0
	for cp in sorted(glyph_sources):
		glyph_font, glyph_fallback = glyph_sources[cp]
		gw, ox, oy, adv, data = render_glyph(glyph_font, glyph_fallback, cp, height)
		if not data:
			continue
		glyph_infos.append(struct.pack("<HIBBBB", cp, len(data_blob), gw, ox, oy, adv))
		data_blob.extend(data)
		printed += 1
	space_advance = measure_advance(font, fallback_font, 0x20)
	if not space_advance:
		space_advance = max(1, height // 2)
	header = struct.pack("<HHHHH", FONT_INDEX_VERSION, len(glyph_infos), height, 4,
		space_advance)

	fdx_path = os.path.join(out_dir, f"{name}.fdx")
	fnt_path = os.path.join(out_dir, f"{name}.fnt")

	with open(fdx_path, "wb") as fdx:
		fdx.write(header)
		for gi in glyph_infos:
			fdx.write(gi)
		fdx.write(struct.pack("<I", len(data_blob)))

	with open(fnt_path, "wb") as fnt:
		fnt.write(data_blob)

	print(f"FDX: {fdx_path}")
	print(f"FNT: {fnt_path}")
	print(f"Glyphs: {printed}")
	print(f"FNT bytes: {len(data_blob)}")
	if auto_split:
		print(f"Ranges: {len(ranges)} (auto) from {len(input_ranges)} input ranges")
	if dump_ranges:
		print("Ranges list:")
		for start, end in ranges:
			print(f"  {start:04X}-{end:04X} ({end - start + 1})")


def pack_paged_index(glyphs, height, space_advance):
	if not glyphs or len(glyphs) > 65535 or not 1 <= height <= 255:
		raise ValueError("Invalid glyph count or height for a paged FDX")
	directory = [0xffff] * 256
	pages = bytearray()
	groups = bytearray()
	y_offsets = bytearray()
	exceptions = bytearray()
	page_count = 0

	for ordinal, (cp, _, _, _, y, _) in enumerate(glyphs):
		page, low = divmod(cp, 256)
		if directory[page] == 0xffff:
			directory[page] = page_count
			page_count += 1
			pages.extend(struct.pack("<H", ordinal))
			pages.extend(bytes(32))
		pages[-32 + low // 8] |= 1 << (low % 8)
		y_offsets.append(y)

	for start in range(0, len(glyphs), GLYPH_GROUP_SIZE):
		mask = 0
		first_exception = len(exceptions) // 3
		for bit, (_, _, width, x, _, advance) in enumerate(glyphs[start:start + GLYPH_GROUP_SIZE]):
			if (width, x, advance) != (height, 0, height):
				mask |= 1 << bit
				exceptions.extend((width, x, advance))
		groups.extend(struct.pack("<IIH", glyphs[start][1], mask, first_exception))

	header = struct.pack("<7H", PAGED_INDEX_VERSION, len(glyphs), height, 4, space_advance,
		page_count, len(exceptions) // 3)
	return b"".join((header, struct.pack("<256H", *directory), pages, groups,
		y_offsets, exceptions))


def is_bmp_han(cp):
	return 0x3400 <= cp <= 0x4dbf or 0x4e00 <= cp <= 0x9fff or 0xf900 <= cp <= 0xfaff


def build_jobs_combined(jobs, out_dir: str, auto_split: bool, dump_ranges: bool,
						paged=False):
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
			font = load_font(font_path, height)
		except OSError as exc:
			raise OSError(f"Cannot open font file: {font_path}") from exc
		fallback_font = None
		if fallback_path:
			if not os.path.isfile(fallback_path):
				raise FileNotFoundError(f"Fallback font file not found: {fallback_path}")
			try:
				fallback_font = load_font(fallback_path, height)
			except OSError as exc:
				raise OSError(f"Cannot open fallback font file: {fallback_path}") from exc
		ranges = job_ranges(job)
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

	# Preserve job priority for overlaps, then sort by code point for binary search.
	keep_han = COMMON_TRADITIONAL.union(
		cp for path in (GENERAL_STANDARD_CHINESE, READER_EXTRA_SYMBOLS)
		for start, end in load_codepoint_ranges(path) for cp in range(start, end + 1)
	) if paged else ()
	space_source = None
	glyph_sources = {}
	for start, end, font, fallback_font in combined_ranges:
		for cp in range(start, end + 1):
			if not has_glyph(font, fallback_font, cp) or cp > 0xffff:
				continue
			if cp == 0x20 and space_source is None:
				space_source = (font, fallback_font)
			if paged and cp < 0x0080:
				continue
			glyph_sources.setdefault(cp, (font, fallback_font))

	glyph_infos = []
	data_blob = bytearray()
	printed = 0
	for cp in sorted(glyph_sources):
		font, fallback_font = glyph_sources[cp]
		if (paged and is_bmp_han(cp) and cp not in keep_han and
				fallback_font and os.path.basename(fallback_font.path) == CHINESE_FALLBACK and
				not font_has_codepoint(font, cp) and measure_advance(font, fallback_font, cp) == height):
			continue
		gw, ox, oy, adv, data = render_glyph(font, fallback_font, cp, height)
		if not data:
			continue
		if paged and len(data) != ((gw + 1) // 2) * height:
			raise ValueError(f"U+{cp:04X}: paged FDX requires a full-height bitmap")
		glyph_infos.append((cp, len(data_blob), gw, ox, oy, adv))
		data_blob.extend(data)
		printed += 1
	space_advance = measure_advance(*space_source, 0x20) if space_source else 0
	if not space_advance:
		space_advance = max(1, height // 2)
	header = struct.pack("<HHHHH", FONT_INDEX_VERSION, len(glyph_infos), height, 4,
		space_advance)

	fdx_path = os.path.join(out_dir, f"{name}.fdx")
	fnt_path = os.path.join(out_dir, f"{name}.fnt")

	with open(fdx_path, "wb") as fdx:
		if paged:
			fdx.write(pack_paged_index(glyph_infos, height, space_advance))
		else:
			fdx.write(header)
			for gi in glyph_infos:
				fdx.write(struct.pack("<HIBBBB", *gi))
			fdx.write(struct.pack("<I", len(data_blob)))

	with open(fnt_path, "wb") as fnt:
		fnt.write(data_blob)

	print(f"FDX: {fdx_path}")
	print(f"FNT: {fnt_path}")
	print(f"Glyphs: {printed}")
	print(f"FNT bytes: {len(data_blob)}")
	if dump_ranges:
		print("Ranges list:")
		for start, end, _, _ in combined_ranges:
			print(f"  {start:04X}-{end:04X} ({end - start + 1})")


def build_flash_ascii(height, out_dir):
	jobs = make_font_jobs(height)[:2]  # eng2 digits followed by the Latin font pair.
	for job in jobs:
		job["name"] = f"ascii{height}"
	jobs[1]["ranges"] = "20-7E"
	build_jobs_combined(jobs, out_dir, True, False)


def main():
	parser = argparse.ArgumentParser(description="UTF-8 font index/data converter")
	parser.add_argument("--font", help="Path to .ttf/.otf font")
	parser.add_argument("--name", help="Output name (no extension)")
	parser.add_argument("--ranges", help="Unicode ranges, e.g. 4E00-9FFF,3400-4DBF")
	parser.add_argument("--height", type=int, help="Glyph height in pixels")
	parser.add_argument("--fallback-font", help="Fallback font for missing glyphs")
	parser.add_argument("--out", default=DEFAULT_OUT_DIR, help="Output directory")
	parser.add_argument("--ascii-out", default=DEFAULT_ASCII_DIR, help="Flash ASCII source directory")
	parser.add_argument("--ascii-only", action="store_true", help="Generate only the Flash ASCII sources")
	parser.add_argument("--auto-split", action="store_true", help="Auto split ranges by existing glyphs")
	parser.add_argument("--dump-ranges", action="store_true", help="Print final ranges list")
	parser.add_argument("--use-jobs", action="store_true", help="Generate the default font set, or select one size with --height")
	args = parser.parse_args()

	if args.ascii_only or args.use_jobs or not (args.font and args.name and args.ranges and args.height):
		required = (CHINESE_FONT, LATIN_FONT, LATIN_FALLBACK)
		if not args.ascii_only:
			required += (CHINESE_FALLBACK,)
		missing = [name for name in required if not os.path.isfile(os.path.join(TOOL_DIR, name))]
		if missing:
			parser.error("Supply your own TTF/OTF files in tool/ (see README). Missing: " + ", ".join(missing))
		os.makedirs(args.ascii_out, exist_ok=True)
		for height in FLASH_SOURCE_SIZES:
			build_flash_ascii(height, args.ascii_out)
		if args.ascii_only:
			return
		os.makedirs(args.out, exist_ok=True)
		for height in (args.height,) if args.use_jobs and args.height else DEFAULT_FONT_SIZES:
			print(f"\n=== Building default_font_{height} ===")
			# Batch fonts always omit code points that neither source font can draw.
			build_jobs_combined(make_font_jobs(height), args.out, True, args.dump_ranges, paged=True)
		return

	os.makedirs(args.out, exist_ok=True)
	build(args.font, args.fallback_font, args.name, args.ranges, args.height, args.out, args.auto_split, args.dump_ranges)


if __name__ == "__main__":
	main()
