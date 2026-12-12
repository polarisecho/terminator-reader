"""Pack the standalone ASCII bitmaps and optional UI assets for Flash."""
import argparse
import csv
import struct
from pathlib import Path
from zlib import crc32

ROOT = Path(__file__).resolve().parents[1]
HEADER = struct.Struct("<8sIII")
ENTRY = struct.Struct("<16sII")
FDX_HEADER = struct.Struct("<5H")
GLYPH = struct.Struct("<HIBBBB")
SIZES = (40, 60, 72, 80, 100, 120)
LAUNCHER_ICONS = (
    "bookshelf.bmp", "gallery.bmp", "folder.bmp",
    "bookshelf_s.bmp", "gallery_s.bmp", "folder_s.bmp",
)


def partition(table=ROOT / "partitions_terminator_16mb.csv"):
    with Path(table).open(newline="", encoding="utf-8") as source:
        for name, _, _, offset, size, *_ in csv.reader(source):
            if name.strip() == "ui_assets":
                return int(offset, 0), int(size, 0)
    raise ValueError("ui_assets is missing from the partition table")


def ascii_font(font_dir, size):
    source = font_dir / f"ascii{size}"
    index = source.with_suffix(".fdx").read_bytes()
    version, count, em, bpp, space = FDX_HEADER.unpack_from(index)
    if (version, em, bpp) != (0x0300, size, 4) or not 0 < space <= size:
        raise ValueError(f"{source}: expected a version 3 {size}px 4bpp font")
    if len(index) != FDX_HEADER.size + count * GLYPH.size + 4:
        raise ValueError(f"{source}: invalid index length")
    records = list(GLYPH.iter_unpack(index[FDX_HEADER.size:-4]))
    end, = struct.unpack_from("<I", index, len(index) - 4)
    selected = bytearray(FDX_HEADER.pack(version, 94, size, bpp, space))
    pixels = bytearray()
    expected = 0x21
    with source.with_suffix(".fnt").open("rb") as data:
        for i, (cp, offset, width, x, y, advance) in enumerate(records):
            if not 0x21 <= cp <= 0x7e:
                continue
            next_offset = records[i + 1][1] if i + 1 < count else end
            length = next_offset - offset
            pitch = (width + 1) // 2
            if cp != expected or not advance or not pitch or not 0 < length <= pitch * size or length % pitch:
                raise ValueError(f"{source}: malformed ASCII record U+{cp:04X}")
            data.seek(offset)
            bitmap = data.read(length)
            if len(bitmap) != length:
                raise ValueError(f"{source}: truncated bitmap U+{cp:04X}")
            selected += GLYPH.pack(cp, len(pixels), width, x, y, advance)
            pixels += bitmap
            expected += 1
    if expected != 0x7f:
        raise ValueError(f"{source}: incomplete printable ASCII coverage")
    selected += struct.pack("<I", len(pixels))
    return selected, pixels


def resize_gray4(bitmap, width, height, new_width, new_height):
    # Box filter in integer coordinates, averaging coverage before quantizing
    # back to 4bpp. The last nibble of an odd-width row stays white.
    def weights(source, target):
        for i in range(target):
            start, end = i * source, (i + 1) * source
            yield [(j, min(end, (j + 1) * target) - max(start, j * target))
                   for j in range(start // target, (end + target - 1) // target)]

    pitch = (width + 1) // 2
    new_pitch = (new_width + 1) // 2
    columns = list(weights(width, new_width))
    area = width * height
    result = bytearray(b"\xff" * (new_pitch * new_height))
    for y, rows in enumerate(weights(height, new_height)):
        for x, cols in enumerate(columns):
            total = 0
            for sy, wy in rows:
                for sx, wx in cols:
                    pair = bitmap[sy * pitch + sx // 2]
                    gray = (pair & 15) if sx % 2 else (pair >> 4)
                    total += gray * wx * wy
            gray = (total + area // 2) // area
            offset = y * new_pitch + x // 2
            if x % 2:
                result[offset] = (result[offset] & 0xf0) | gray
            else:
                result[offset] = (gray << 4) | 15
    return result


def ascii_72(font_dir, source_80):
    prefix = font_dir / "ascii72"
    if prefix.with_suffix(".fdx").exists() or prefix.with_suffix(".fnt").exists():
        return ascii_font(font_dir, 72)

    # Keep the existing 72px footer's area-resampled 80px glyphs.
    index, pixels = source_80
    version, count, em, bpp, space = FDX_HEADER.unpack_from(index)
    records = list(GLYPH.iter_unpack(index[FDX_HEADER.size:-4]))

    def scale(value):
        return (value * 72 + em // 2) // em

    new_index = bytearray(FDX_HEADER.pack(version, count, 72, bpp, scale(space)))
    new_pixels = bytearray()
    for i, (cp, offset, width, x, y, advance) in enumerate(records):
        end = records[i + 1][1] if i + 1 < count else len(pixels)
        height = (end - offset) // ((width + 1) // 2)
        new_width = max(1, scale(width))
        new_index += GLYPH.pack(cp, len(new_pixels), new_width, scale(x), scale(y),
                                max(1, scale(advance)))
        new_pixels += resize_gray4(pixels[offset:end], width, height,
                                   new_width, max(1, scale(height)))
    new_index += struct.pack("<I", len(new_pixels))
    return new_index, new_pixels


def trim_ascii_rows(index, pixels):
    records = list(GLYPH.iter_unpack(index[FDX_HEADER.size:-4]))
    trimmed_index = bytearray(index[:FDX_HEADER.size])
    trimmed_pixels = bytearray()
    for i, (cp, offset, width, x, y, advance) in enumerate(records):
        end = records[i + 1][1] if i + 1 < len(records) else len(pixels)
        pitch = (width + 1) // 2
        while end - offset > pitch:
            row = pixels[end - pitch:end]
            last = row[-1] | (0x0f if width & 1 else 0)
            if last != 0xff or any(v != 0xff for v in row[:-1]):
                break
            end -= pitch
        trimmed_index += GLYPH.pack(cp, len(trimmed_pixels), width, x, y, advance)
        trimmed_pixels += pixels[offset:end]
    trimmed_index += struct.pack("<I", len(trimmed_pixels))
    return trimmed_index, trimmed_pixels


def build_image(assets, limit):
    if not 1 <= len(assets) <= 64:
        raise ValueError("resource image requires 1..64 entries")
    directory = bytearray()
    payload = bytearray()
    start = HEADER.size + len(assets) * ENTRY.size
    for name, data in sorted(assets.items()):
        encoded = name.encode("ascii")
        if not 1 <= len(encoded) <= 15 or b"\0" in encoded or not data:
            raise ValueError(f"invalid resource {name!r}")
        payload += b"\0" * (-(start + len(payload)) % 4)
        if start + len(payload) + len(data) > limit:
            raise ValueError(f"{name}: resource image exceeds {limit} bytes")
        directory += ENTRY.pack(encoded, start + len(payload), len(data))
        payload += data
    body = directory + payload
    return HEADER.pack(b"TUIAS01", HEADER.size + len(body), len(assets), crc32(body)) + body


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font-dir", type=Path, default=ROOT / "tmp/ascii-fonts")
    parser.add_argument("--out", type=Path, default=ROOT / "tmp/ui_assets.bin")
    parser.add_argument("--asset", action="append", default=[], metavar="NAME=FILE",
                        help="include a named resource, such as logo.png=path/to/logo.png")
    args = parser.parse_args()
    try:
        address, limit = partition()
        assets = {name: (ROOT / "ui" / name).read_bytes() for name in LAUNCHER_ICONS}
        source_80 = ascii_font(args.font_dir, 80)
        for size in SIZES:
            if size == 72:
                index, pixels = ascii_72(args.font_dir, source_80)
            elif size == 80:
                index, pixels = source_80
            else:
                index, pixels = ascii_font(args.font_dir, size)
            index, pixels = trim_ascii_rows(index, pixels)
            assets[f"ascii{size}.fdx"] = index
            assets[f"ascii{size}.fnt"] = pixels
            print(f"ASCII {size}px: {len(index) + len(pixels):,} bytes")
        for option in args.asset:
            name, sep, filename = option.partition("=")
            if not sep or name in assets:
                raise ValueError(f"invalid or duplicate resource {option!r}")
            assets[name] = Path(filename).read_bytes()
        image = build_image(assets, limit)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(image)
        print(f"{args.out}: {len(image):,} / {limit:,} bytes at 0x{address:x}, "
              f"{limit - len(image):,} bytes free")
    except (OSError, ValueError, struct.error) as exc:
        parser.exit(1, f"{exc}\nGenerate the ASCII sources with "
                       "tool/utf8idxfontconverter.py --ascii-only.\n")


if __name__ == "__main__":
    main()
