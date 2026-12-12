"""Host-only regression suite. Outputs stay in a temporary directory."""
from pathlib import Path
import subprocess
import tempfile
import sys
import struct
import zlib

root = Path(__file__).resolve().parents[2]
tests = root / 'test/gray_resampler'
png = root / '.pio/libdeps/esp32s3-n16r8/PNGdec/src'


def section(text, first, last):
    return text[text.index(first):text.index(last, text.index(first))]


with tempfile.TemporaryDirectory(prefix='image-regression-') as temp:
    temp = Path(temp)
    img = (root / 'src/img.cpp').read_text(encoding='utf-8')
    ui = (root / 'src/loading_ui.cpp').read_text(encoding='utf-8')
    ui = '\n'.join(line for line in ui.splitlines() if not line.startswith('#include'))
    header = section(img, '#pragma pack(push, 1)', 'static bool current_target_native_rect')
    pack = section(img, 'static inline uint8_t packed4_get', 'static uint8_t* alloc_cache_io_buffer')
    pack += section(img, 'static void pack_native_row', 'static void unpack_native_row')
    queue = section(img, 'struct PendingImageCache', 'static bool save_image_cache')
    mock_disk = '''
static std::vector<std::vector<uint8_t>> disk_writes;
static bool disk_ok = true;
void img_cache_batch_begin(const uint8_t* stable_framebuffer = nullptr);
static bool save_image_cache(const char*, const TmpHdr& hdr, const uint8_t* pixels,
                             int native_w, const NativeRect& rect) {
  std::vector<uint8_t> packed(hdr.payload_size);
  for (int y = 0; y < rect.h; ++y) {
    auto row = pixels + (rect.y + y) * ((native_w + 1) / 2);
    auto out = packed.data() + y * hdr.row_bytes;
    if (rect.x == 0 && rect.w == native_w) memcpy(out, row, hdr.row_bytes);
    else pack_native_row(out, row, rect.x, rect.w);
  }
  disk_writes.push_back(packed);
  return disk_ok;
}
'''
    queue += mock_disk + section(img, 'static bool queue_image_cache', '// ── 通用缓存显示实现')
    (temp / 'image_state_under_test.inc').write_text('\n'.join([ui, header, pack, queue]), encoding='utf-8')
    memory = section(img, 'int g_last_image_error = 0;', '// Aggressive white-biased')
    memory += section(img, 'struct PngDrawContext', 'static bool compute_geometry')
    memory += section(img, 'static void native_point', 'static void jpeg_flush_stripe')
    memory += section(img, 'static int png_draw', '} // namespace')
    (temp / 'image_memory_under_test.inc').write_text(memory, encoding='utf-8')

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))

    fixtures = []
    for name, color, channels in [('rgb', 2, 3), ('rgba', 6, 4)]:
        raw = b''.join(b'\0' + bytes((x * 73 + y * 19) % 256 for x in range(17 * channels)) for y in range(3))
        data = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 17, 3, 8, color, 0, 0, 0))
        data += chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')
        fixtures.append('static uint8_t ' + name + '_png[] = {' + ','.join(map(str, data)) + '};')
    (temp / 'image_memory_fixtures.inc').write_text('\n'.join(fixtures), encoding='utf-8')
    common = ['g++', '-std=c++11', '-O2', '-I' + str(root / 'src'), '-I' + str(temp)]
    for name, sources, flags in [
        ('resize', [tests / 'test.cpp'], []),
        ('pixels', [tests / 'pixels.cpp', png / 'PNGdec.cpp', *png.glob('*.c')],
         ['-D__LINUX__', '-Duint=unsigned int', '-DPNG_MAX_BUFFERED_PIXELS=24576', '-I' + str(png)]),
        ('state', [tests / 'state.cpp'], []),
        ('memory', [tests / 'memory.cpp', png / 'PNGdec.cpp', *png.glob('*.c')],
         ['-D__LINUX__', '-Duint=unsigned int', '-DPNG_MAX_BUFFERED_PIXELS=24576', '-I' + str(png)]),
        ('source_histogram', [tests / 'memory.cpp', png / 'PNGdec.cpp', *png.glob('*.c')],
         ['-D__LINUX__', '-Duint=unsigned int', '-DPNG_MAX_BUFFERED_PIXELS=24576',
          '-DIMG_LOG_SOURCE_HISTOGRAM', '-I' + str(png)]),
    ]:
        if len(sys.argv) > 1 and name not in sys.argv[1:]:
            continue
        exe = temp / (name + '.exe')
        subprocess.run(common + flags + [str(p) for p in sources] + ['-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
