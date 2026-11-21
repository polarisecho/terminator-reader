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


# Use the actual shipped glyph bitmaps, including descenders and blank rows.
fixtures = []
for size in (40, 60, 80, 100):
    prefix = ROOT / 'tool/SD_MIN/font' / f'default_font_{size}'
    index = prefix.with_suffix('.fdx').read_bytes()
    data = prefix.with_suffix('.fnt').read_bytes()
    ver, count, height, bpp = struct.unpack_from('<4H', index)
    header = 10 if ver == 0x300 else 8
    entries = [struct.unpack_from('<HIBBBB', index, header + i * 10) for i in range(count)]
    end = struct.unpack_from('<I', index, header + count * 10)[0]
    glyphs = {row[0]: (row, (entries[i+1][1] if i+1 < count else end)) for i, row in enumerate(entries)}
    for text in ('SHIFT', 'saving', '闹钟：07:05', '4.1V', '07:06', *sorted(set('SHIFTsaving闹钟：07:054.1V6'))):
        points, pen = [], 0
        for char in text:
            (cp, offset, width, dx, dy, advance), stop = glyphs[ord(char)]
            pitch = (width + 1) // 2
            for y in range((stop - offset) // pitch):
                for x in range(width):
                    byte = data[offset + y * pitch + x // 2]
                    pixel = (byte & 15) if x & 1 else (byte >> 4)
                    if pixel <= 5:
                        points.append(f'{{{pen+dx+x},{dy+y}}}')
            pen += advance
        fixtures.append('{%d,"%s",%d,{%s}}' % (size, text, pen, ','.join(points)))

with tempfile.TemporaryDirectory(prefix='reader-buffers-') as directory:
    temp = Path(directory)
    (temp / 'page_buffer.inc').write_text(re.sub(r'^#include[^\n]*', '', source('reader_page_buffer'), flags=re.M), encoding='utf-8')
    bodies = [function(source('app_reader'), 'app_refresh_reading_page')]
    bodies += [function(source('app_reader_txt'), n) for n in
              ('pre_render_should_abort', 'pre_render_next_page', 'turn_page',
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
