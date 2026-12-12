#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>
#include "gray_resampler.h"
#include "reference.h"

static void exact_division() {
  static_assert(sizeof(GrayResampler::Axis) == 8, "compact weight map");
  uint32_t random = 0x91e10da5U;
  uint64_t checked = 0;
  auto verify = [&](const GrayExactDivider& div, uint32_t n, uint32_t d) {
    assert(div.divide(n) == n / d);
    ++checked;
  };
  auto denominator = [&](uint32_t d) {
    GrayExactDivider div; div.prepare(d);
    for (uint32_t q : {0U, 1U, 2U, 255U, 256U, 65535U, UINT32_MAX / d}) {
      const uint64_t boundary = uint64_t(q) * d;
      if (boundary > UINT32_MAX) continue;
      verify(div, (uint32_t)boundary, d);
      if (boundary) verify(div, (uint32_t)boundary - 1, d);
      if (boundary < UINT32_MAX) verify(div, (uint32_t)boundary + 1, d);
    }
    verify(div, UINT32_MAX, d);
    for (int i = 0; i < 64; ++i) {
      random = random * 1664525U + 1013904223U;
      verify(div, random, d);
    }
  };
  // Every denominator that either axis can use on the narrow path.
  for (uint32_t d = 1; d <= 65535; ++d) {
    denominator(d);
    denominator(d * 256U);
  }
  for (uint32_t d : {0x7fffffffU, 0x80000000U, 0xfffffffeU, UINT32_MAX}) denominator(d);
  printf("exact divider: %llu quotient-boundary/full-range comparisons passed\n",
         (unsigned long long)checked);
}

struct Result { int width; int lines = 0; std::vector<uint8_t> pixels; };
static void collect(void* user, int y, const uint8_t* row) {
  Result& r = *static_cast<Result*>(user);
  assert(y == r.lines++);
  r.pixels.insert(r.pixels.end(), row, row + r.width);
}
// Independent floating-point separable reference, including fractional area
// coverage and pixel-center bilinear coordinates.
static double weight(int s, int d, int src, int dst) {
  if (dst < src) {
    double lo = d * double(src) / dst, hi = (d + 1) * double(src) / dst;
    return std::fmax(0., std::fmin(hi, s + 1.) - std::fmax(lo, double(s))) / (hi - lo);
  }
  double pos = std::fmax(0., std::fmin(double(src - 1), (d + .5) * src / dst - .5));
  int a = int(pos), b = a + (a + 1 < src ? 1 : 0);
  return (s == a ? 1. - (pos - a) : 0.) + (s == b ? pos - a : 0.);
}
static void check(int sw, int sh, int dw, int dh, bool constant = false) {
  std::vector<uint8_t> input(sw * sh);
  for (int i = 0; i < sw * sh; ++i) input[i] = constant ? 117 : (i * 73 + i / sw * 19) % 256;
  std::vector<uint32_t> row0(dw), row1(dw);
  std::vector<uint64_t> sums(dw);
  std::vector<uint32_t> sums32(dw);
  std::vector<GrayResampler::Axis> map(dw);
  std::vector<uint8_t> output(dw);
  Result result; result.width = dw;
  GrayResampler r{};
  r.sw = sw; r.sh = sh; r.dw = dw; r.dh = dh;
  r.rows[0] = row0.data(); r.rows[1] = row1.data();
  r.sums = sums.data(); r.output = output.data();
  r.sums32 = sums32.data(); r.xmap = map.data(); r.prepare();
  r.emit = collect; r.user = &result;
  for (int y = 0; y < sh; ++y) r.push(y, input.data() + y * sw);
  assert(result.lines == dh);
  Result previous; previous.width = dw;
  GrayResamplerReference old{};
  old.sw = sw; old.sh = sh; old.dw = dw; old.dh = dh;
  old.rows[0] = row0.data(); old.rows[1] = row1.data();
  old.sums = sums.data(); old.output = output.data(); old.emit = collect; old.user = &previous;
  for (int y = 0; y < sh; ++y) old.push(y, input.data() + y * sw);
  assert(result.pixels == previous.pixels);
  for (int y = 0; y < dh; ++y) for (int x = 0; x < dw; ++x) {
    double value = 0;
    for (int sy = 0; sy < sh; ++sy) for (int sx = 0; sx < sw; ++sx)
      value += input[sy * sw + sx] * weight(sx, x, sw, dw) * weight(sy, y, sh, dh);
    assert(std::abs(int(result.pixels[y * dw + x]) - int(std::floor(value + .5))) <= 1);
    if (constant) assert(result.pixels[y * dw + x] == 117);
    if (sw == dw && sh == dh) assert(result.pixels[y * dw + x] == input[y * sw + x]);
  }
}
static void large_exact(int sw, int sh, int dw, int dh, bool white = false,
                        bool fallback = false) {
  std::vector<uint8_t> input((size_t)sw * sh), output(dw);
  for (size_t i = 0; i < input.size(); ++i) input[i] = white ? 255 : uint8_t(i * 73 + i / sw * 19);
  std::vector<uint32_t> row0(dw), row1(dw), sums32(dw);
  std::vector<uint64_t> sums(dw);
  std::vector<GrayResampler::Axis> map(dw);
  Result result; result.width = dw;
  GrayResampler r{};
  r.sw = sw; r.sh = sh; r.dw = dw; r.dh = dh;
  r.rows[0] = row0.data(); r.rows[1] = row1.data();
  r.sums = sums.data(); r.sums32 = sums32.data(); r.output = output.data();
  r.xmap = fallback ? nullptr : map.data(); r.emit = collect; r.user = &result; r.prepare();
  for (int y = 0; y < sh; ++y) r.push(y, input.data() + (size_t)y * sw);
  assert(result.lines == dh);
  std::fill(sums.begin(), sums.end(), 0);
  Result previous; previous.width = dw;
  GrayResamplerReference old{};
  old.sw = sw; old.sh = sh; old.dw = dw; old.dh = dh;
  old.rows[0] = row0.data(); old.rows[1] = row1.data();
  old.sums = sums.data(); old.output = output.data(); old.emit = collect; old.user = &previous;
  for (int y = 0; y < sh; ++y) old.push(y, input.data() + (size_t)y * sw);
  assert(result.pixels == previous.pixels);
}
int main() {
  exact_division();
  {
    const uint8_t alternating[] = {0, 255, 0, 255, 0, 255, 0};
    Result identity; identity.width = 7;
    GrayResampler r{};
    r.sw = r.dw = 7; r.sh = r.dh = 1;
    r.emit = collect; r.user = &identity;
    r.push(0, alternating);
    assert(identity.lines == 1);
    assert(identity.pixels == std::vector<uint8_t>(alternating, alternating + 7));
  }
  for (int sw = 1; sw <= 9; ++sw) for (int sh = 1; sh <= 9; ++sh)
    for (int dw = 1; dw <= 12; ++dw) for (int dh = 1; dh <= 12; ++dh) {
      check(sw, sh, dw, dh);
      check(sw, sh, dw, dh, true);
    }
  large_exact(2560, 1331, 2760, 1434);
  large_exact(4000, 3000, 2760, 2070);
  large_exact(600, 800, 2070, 2760);
  large_exact(2760, 2070, 214, 285);
  large_exact(65535, 1, 3, 2, true);
  large_exact(1, 65535, 2, 3, true);
  large_exact(1, 65536, 2, 3, true);
  large_exact(7, 3, 32767, 5, true);
  large_exact(3, 7, 5, 32767, true);
  large_exact(11, 13, 7, 9, false, true);
  puts("gray resampler: 23328 reference/quality cases + 10 large/boundary/fallback exact comparisons passed");
}
