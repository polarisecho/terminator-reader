"""Host regressions for retained reading pages, screenshots and footer cleanup."""
from pathlib import Path
import re
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent


def function(text, name):
    match = re.search(r'^[^\n;{}]*\b' + re.escape(name) + r'\s*\([^;{}]*\)\s*\{', text, re.M)
    if not match:
        raise ValueError(name)
    depth = 1
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|//[^\n]*|/\*[\s\S]*?\*/|[{}]', text[match.end():]):
        if token[0] == '{':
            depth += 1
        elif token[0] == '}':
            depth -= 1
        if not depth:
            return text[match.start():match.end() + token.end()]
    raise ValueError(name)


def source(name):
    return (ROOT / 'src' / (name + '.cpp')).read_text(encoding='utf-8')


def bitmap_metrics(index, data):
    version, count, height, _ = struct.unpack_from('<4H', index)
    if version != 0x400:
        header = 10 if version == 0x300 else 8
        rows = list(struct.iter_unpack('<HIBBBB', index[header:header + count * 10]))
        end, = struct.unpack_from('<I', index, header + count * 10)
        for i, row in enumerate(rows):
            stop = rows[i + 1][1] if i + 1 < count else end
            yield row, data[row[1]:stop]
        return

    page_count, exception_count = struct.unpack_from('<HH', index, 10)
    group_start = 14 + 512 + page_count * 34
    offsets = group_start + ((count + 31) // 32) * 10
    exceptions = offsets + count
    assert len(index) == exceptions + exception_count * 3
    offset = 0
    next_ordinal = 0
    for page, entry in enumerate(struct.unpack_from('<256H', index, 14)):
        if entry == 0xffff:
            continue
        ordinal, *present = struct.unpack_from('<H32B', index, 14 + 512 + entry * 34)
        assert ordinal == next_ordinal
        for low in range(256):
            if not present[low // 8] & (1 << (low % 8)):
                continue
            group, bit = divmod(ordinal, 32)
            if bit == 0:
                group_offset, mask, start = struct.unpack_from('<IIH', index, group_start + group * 10)
                assert offset == group_offset
            width, dx, advance = height, 0, height
            if mask & (1 << bit):
                width, dx, advance = struct.unpack_from('<3B', index, exceptions + start * 3)
                start += 1
            size = ((width + 1) // 2) * height
            yield (page * 256 + low, offset, width, dx, index[offsets + ordinal], advance), data[offset:offset + size]
            offset += size
            ordinal += 1
        next_ordinal = ordinal
    assert next_ordinal == count and offset == len(data)


# Use the actual SD and Flash bitmaps, including descenders and blank rows.
image = (ROOT / 'tmp/ui_assets.bin').read_bytes()
magic, length, count, _ = struct.unpack_from('<8sIII', image)
assert magic == b'TUIAS01\x00' and length == len(image)
assets = {}
for i in range(count):
    name, start, length = struct.unpack_from('<16sII', image, 20 + i * 24)
    assets[name.rstrip(b'\0').decode('ascii')] = image[start:start + length]
fixtures = []
texts = ('SHIFT', 'saving', '闹钟：07:05', '4.1V', '07:06', *sorted(set('SHIFTsaving闹钟：07:054.1V6')))
needed = set(map(ord, ''.join(texts)))
for size in (40, 60, 80, 100):
    prefix = ROOT / 'tool/SD_MIN/font' / f'default_font_{size}'
    index = prefix.with_suffix('.fdx').read_bytes()
    data = prefix.with_suffix('.fnt').read_bytes()
    glyphs = {row[0]: (row, pixels) for row, pixels in bitmap_metrics(index, data) if row[0] in needed}
    glyphs.update({row[0]: (row, pixels) for row, pixels in bitmap_metrics(
        assets[f'ascii{size}.fdx'], assets[f'ascii{size}.fnt']) if row[0] in needed})
    for text in texts:
        points, pen = [], 0
        for char in text:
            (_, _, width, dx, dy, advance), pixels = glyphs[ord(char)]
            pitch = (width + 1) // 2
            for y in range(len(pixels) // pitch):
                for x in range(width):
                    byte = pixels[y * pitch + x // 2]
                    pixel = (byte & 15) if x & 1 else (byte >> 4)
                    if pixel <= 5:
                        points.append(f'{{{pen+dx+x},{dy+y}}}')
            pen += advance
        fixtures.append('{%d,"%s",%d,{%s}}' % (size, text, pen, ','.join(points)))

with tempfile.TemporaryDirectory(prefix='reader-buffers-') as directory:
    temp = Path(directory)
    (temp / 'page_buffer.inc').write_text(re.sub(r'^#include[^\n]*', '', source('reader_page_buffer'), flags=re.M), encoding='utf-8')
    (temp / 'current_frame_policy.inc').write_text('\n'.join(
        function(source('reader_document'), name) for name in
        ('set_visible_tracking', 'reserve_current_frame', 'reader_document_set_reading_screen',
         'reader_document_release_current_frame')), encoding='utf-8')
    bodies = [function(source('app_reader'), 'app_refresh_reading_page')]
    bodies += [function(source('app_reader_txt'), n) for n in
              ('format_footer_center', 'pre_render_should_abort', 'pre_render_next_page', 'turn_page',
               'reader_txt_next_page', 'reader_txt_show_current',
               'reader_txt_pre_render', 'reader_txt_move_pages')]
    bodies += [function(source('app_reader'), n) for n in
               ('save_reader_screenshot', 'move_reader_with_shift')]
    bodies += [function(source('app_reader_txt_set'), 'reader_txt_set_open')]
    (temp / 'reader_actions.inc').write_text('\n'.join(bodies), encoding='utf-8')
    footer = '\n'.join(function(source('sysmode'), n) for n in
                       ('sysmode_refresh_shift_indicator', 'sysmode_show_reader_action_indicator'))
    (temp / 'footer.inc').write_text(footer, encoding='utf-8')
    (temp / 'footer_overlay.inc').write_text(re.sub(r'^#include[^\n]*', '', source('reader_footer_overlay'), flags=re.M), encoding='utf-8')
    (temp / 'font_pixels.inc').write_text('static const FontPixels fixtures[] = {\n' + ',\n'.join(fixtures) + '};', encoding='utf-8')
    (temp / 'screenshot_pixel.inc').write_text(function(source('page_screenshot'), 'logical_gray4'), encoding='utf-8')
    exe = temp / 'reader.exe'
    subprocess.run(['g++', '-std=c++11', '-O2', '-I' + str(ROOT / 'src'), '-I' + str(temp),
                    str(HERE / 'test.cpp'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=30)
