"""Exercise production font code and compare pixels against its copy-based path."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
source = (ROOT / 'src/utf8font.cpp').read_text(encoding='utf-8')
source = re.sub(r'^#include[^\n]*', '', source, flags=re.M)
borrow = '''    GlyphBitmap glyph(cp, gi, data_size);
    const uint8_t* glyph_buf = fallback ? fallback : glyph.data;
    if (!glyph_buf) return 0;'''
assert source.count(borrow) == 3
copy = '''    uint8_t* owned = nullptr;
    if (!fallback) {
        owned = (uint8_t*)ps_malloc(data_size);
        if (!owned) return 0;
        if (!utf8font_read_glyph(cp, owned, data_size, nullptr)) {
            free(owned);
            return 0;
        }
    }
    struct ReleaseCopy { uint8_t* p; ~ReleaseCopy() { free(p); } } release{owned};
    const uint8_t* glyph_buf = fallback ? fallback : owned;'''

with tempfile.TemporaryDirectory(prefix='glyph-cache-') as directory:
    temp = Path(directory)
    hashes = []
    for name, code in [('borrow', source),
                       ('copy', source.replace(borrow, copy))]:
        (temp / 'font_under_test.inc').write_text(code, encoding='utf-8')
        exe = temp / (name + '.exe')
        subprocess.run(['g++', '-std=c++11', '-O2', '-I' + str(ROOT / 'src'),
                        '-I' + str(temp), '-DTEST_BORROW=' + str(int(name == 'borrow')),
                        str(HERE / 'test.cpp'), '-o', str(exe)], check=True)
        result = subprocess.run([str(exe), str(temp)], capture_output=True, text=True, timeout=30)
        if result.returncode:
            raise RuntimeError(result.stderr + result.stdout)
        print(name + ': ' + result.stdout.strip())
        hashes.append(result.stdout.strip().split('pixels=')[-1])
    assert hashes[0] == hashes[1], 'Rendering changed after borrowing cache data'
    print('PASS: identical pixels, cache lifetimes, Flash priority, 72px footer and paged index validation')
