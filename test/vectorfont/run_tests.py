"""Compile the reduced FreeType and production renderer; compare actual font pixels."""
from concurrent.futures import ThreadPoolExecutor
import ast
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib
import shutil

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
LIB = ROOT / 'lib/FreeType'
OUT = ROOT / 'tmp/vectorfont'
OUT.mkdir(parents=True, exist_ok=True)


def png_from_pgm(source, destination):
    with source.open('rb') as f:
        assert f.readline() == b'P5\n'
        width, height = map(int, f.readline().split())
        assert f.readline() == b'255\n'
        pixels = f.read()
    assert len(pixels) == width * height

    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))

    scanlines = b''.join(b'\0' + pixels[y * width:(y + 1) * width] for y in range(height))
    destination.write_bytes(b'\x89PNG\r\n\x1a\n' +
                           chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 0, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(scanlines)) + chunk(b'IEND', b''))


with tempfile.TemporaryDirectory(prefix='vectorfont-') as folder:
    temp = Path(folder)
    # Reuse only the repository's source extractor, without importing the UI
    # simulator and its unrelated Pillow dependency.
    helper = (ROOT / 'tool/ui_simulator/run.py').read_text(encoding='utf-8')
    node = next(n for n in ast.parse(helper).body if isinstance(n, ast.FunctionDef) and n.name == 'function')
    namespace = {'re': re}
    exec(ast.get_source_segment(helper, node), namespace)
    graphics = (ROOT / 'lib/FastEPD-1.5.2/src/bb_ep_gfx.inl').read_text(encoding='utf-8')
    (temp / 'pixel_under_test.inc').write_text('\n'.join('inline ' + namespace['function'](graphics, name)
        for name in ('bbepSetPixel16Clr', 'bbepSetPixelFast16Clr', 'bbepSetPixelFast16Clr_90',
                     'bbepSetPixelFast16Clr_180', 'bbepSetPixelFast16Clr_270')), encoding='utf-8')
    pixel_exe = temp / 'pixels.exe'
    subprocess.run(['g++', '-std=c++11', '-O2', '-I' + str(temp),
                    '-I' + str(ROOT / 'lib/FastEPD-1.5.2/src'),
                    str(HERE / 'pixels.cpp'), '-o', str(pixel_exe)], check=True)
    subprocess.run([str(pixel_exe)], check=True, timeout=20)
    sd = (ROOT / 'src/sd.cpp').read_text(encoding='utf-8')
    (temp / 'sd_lifecycle.inc').write_text('\n'.join(namespace['function'](sd, name)
        for name in ('sd_deinit', 'sd_reinit')), encoding='utf-8')
    bitmap = (ROOT / 'src/utf8font.cpp').read_text(encoding='utf-8')
    (temp / 'font_under_test.inc').write_text(
        re.sub(r'^#include[^\n]*', '', bitmap, flags=re.M), encoding='utf-8')
    (temp / 'esp_heap_caps.h').write_text(
        '#pragma once\n#include <stddef.h>\n'
        'constexpr unsigned MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;\n'
        'void* heap_caps_malloc(size_t size, unsigned caps);\n', encoding='utf-8')
    manifest = json.loads((LIB / 'library.json').read_text())
    units = [s[2:-1] for s in manifest['build']['srcFilter'] if s.startswith('+<')]
    includes = ['-I' + str(LIB / 'upstream/include')]

    def compile_unit(unit):
        obj = temp / (Path(unit).stem + '.o')
        subprocess.run(['gcc', '-std=c99', '-O2', '-DFT2_BUILD_LIBRARY', *includes,
                        '-c', str(LIB / 'upstream/src' / unit), '-o', str(obj)], check=True)
        return str(obj)

    with ThreadPoolExecutor(max_workers=4) as pool:
        objects = list(pool.map(compile_unit, units))
    exe = temp / 'vectorfont.exe'
    subprocess.run(['g++', '-std=c++11', '-Wall', '-Wextra', '-O2',
                    '-DARDUINO_ARCH_ESP32', *includes,
                    '-I' + str(HERE), '-I' + str(temp), '-I' + str(ROOT / 'src'),
                    str(ROOT / 'src/vectorfont.cpp'), str(ROOT / 'src/vectorfont_display.cpp'),
                    str(ROOT / 'src/system_text_screens.cpp'),
                    str(HERE / 'test.cpp'), *objects, '-o', str(exe)], check=True)
    failures = temp / 'font-failures'
    failures.mkdir()
    (failures / 'fzyx.otf').write_bytes(b'This is not an OTF file.\n')
    shutil.copy2(ROOT / 'tool/systb.otf', failures / 'systb.otf')
    subprocess.run([str(exe), str(ROOT / 'tool'), str(OUT), str(failures)], check=True, timeout=90)

png_from_pgm(OUT / 'preview.pgm', OUT / 'preview.png')
png_from_pgm(OUT / 'boot-preview.pgm', OUT / 'boot-preview.png')
png_from_pgm(OUT / 'alarm-preview.pgm', OUT / 'alarm-preview.png')
print('Preview:', OUT / 'preview.png')
print('Boot and five-minute clock:', OUT / 'boot-preview.png', OUT / 'alarm-preview.png')
