#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif
// Include the actual library implementation so the skip-marker regression can
// exercise the same static function named in the ESP32 panic backtrace.
#include "JPEGDEC.cpp"

static void skip_marker() {
  JPEGIMAGE jpg{};
  int16_t blocks[DCTSIZE * MAX_MCU_COUNT];
  jpg.sMCUs = blocks; jpg.bb.pBuf = jpg.ucFileBuf;
  for (int block : {MCU_SKIP, MCU0 | MCU_SKIP, MCU3 | MCU_SKIP}) {
    for (int sign : {0, 1}) for (int shift : {0, 1, 3}) {
      std::fill(blocks, blocks + DCTSIZE * MAX_MCU_COUNT, 1234);
      jpg.bb.ulBits = sign ? (my_ulong(1) << (REGISTER_WIDTH - 2)) : 0;
      jpg.bb.ulBitOff = 0; jpg.cApproxBitsLow = shift;
      // One-bit Huffman code, one magnitude bit. Both possible six-bit
      // prefixes map to the same code when the magnitude bit differs.
      memset(jpg.ucHuffDC, 0x11, sizeof(jpg.ucHuffDC));
      int predictor = 7;
      assert(JPEGDecodeMCU_P(&jpg, block, &predictor) == 0);
      assert(predictor == 7 + (sign ? (1 << shift) : -(1 << shift)));
      assert(jpg.bb.ulBitOff == 2);
      for (int16_t value : blocks) assert(value == 1234);
    }
  }
  puts("JPEG progressive skip marker: predictors/bits advance without writing any MCU");
}

static void unsupported_scan() {
  for (int which = 0; which < 5; ++which) {
    JPEGIMAGE jpg{}; jpg.ucMode = 0xc2;
    jpg.ucNumComponents = jpg.ucComponentsInScan = 3;
    if (which == 0) jpg.iScanStart = 1;
    if (which == 1) jpg.iScanEnd = 63;
    if (which == 2) jpg.cApproxBitsHigh = 1;
    if (which == 3) jpg.cApproxBitsLow = 14;
    if (which == 4) jpg.ucComponentsInScan = 1;
    assert(DecodeJPEG(&jpg) == 0 && jpg.iError == JPEG_UNSUPPORTED_FEATURE);
  }
  puts("JPEG unsupported progressive scans: rejected before touching pixel/MCU buffers");
}

struct Frame { int w, h; std::vector<uint8_t> pixels, seen; };
static int draw(JPEGDRAW* block) {
  Frame& f = *static_cast<Frame*>(block->pUser);
  assert(block->x >= 0 && block->y >= 0 && block->iWidthUsed > 0);
  assert(block->x + block->iWidthUsed <= f.w && block->y + block->iHeight <= f.h);
  auto p = reinterpret_cast<const uint8_t*>(block->pPixels);
  for (int y = 0; y < block->iHeight; ++y) for (int x = 0; x < block->iWidthUsed; ++x) {
    const int out = (block->y + y) * f.w + block->x + x;
    assert(!f.seen[out]); f.seen[out] = 1;
    f.pixels[out] = p[y * block->iWidth + x];
  }
  return 1;
}
static std::vector<uint8_t> read_file(const char* path) {
  FILE* file = fopen(path, "rb"); assert(file);
  fseek(file, 0, SEEK_END); const long length = ftell(file); assert(length > 0);
  rewind(file); std::vector<uint8_t> bytes(length);
  assert(fread(bytes.data(), 1, bytes.size(), file) == bytes.size()); fclose(file);
  return bytes;
}
static uint32_t hash(const std::vector<uint8_t>& bytes) {
  uint32_t value = 2166136261U;
  for (uint8_t b : bytes) value = (value ^ b) * 16777619U;
  return value;
}
static void image(const char* path) {
  auto bytes = read_file(path);
  for (int scale : {1, 2, 4, 8}) {
    JPEGDEC jpg{}; assert(jpg.openRAM(bytes.data(), bytes.size(), draw));
    const bool progressive = jpg.getJPEGType() == JPEG_MODE_PROGRESSIVE;
    if (progressive && scale != 8) { jpg.close(); continue; }
    Frame f; f.w = (jpg.getWidth() + scale - 1) / scale; f.h = (jpg.getHeight() + scale - 1) / scale;
    f.pixels.resize(f.w * f.h); f.seen.resize(f.w * f.h);
    jpg.setPixelType(EIGHT_BIT_GRAYSCALE); jpg.setUserPointer(&f);
    assert(jpg.decode(0, 0, scale == 1 ? 0 : scale));
    assert(jpg.getLastError() == JPEG_SUCCESS);
    for (uint8_t seen : f.seen) assert(seen);
    assert(*std::min_element(f.pixels.begin(), f.pixels.end()) !=
           *std::max_element(f.pixels.begin(), f.pixels.end()));
    printf("%s scale=1/%d %dx%d hash=%08x\n", path, scale, f.w, f.h, hash(f.pixels));
    jpg.close();
  }
}
int main(int argc, char** argv) {
#ifdef _WIN32
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
  if (argc == 2 && !strcmp(argv[1], "--skip-marker")) { skip_marker(); return 0; }
  if (argc == 2 && !strcmp(argv[1], "--unsupported-scan")) { unsupported_scan(); return 0; }
  for (int i = 1; i < argc; ++i) image(argv[i]);
  return 0;
}
