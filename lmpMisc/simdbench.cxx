/* simdbench.cxx — scalar vs AVX2 vs AVX-512 kernel bench, self-contained.
 *
 * Links only the three SIMD TUs (EncodeManagerSIMD, TightEncoderSIMD,
 * EncodeManagerAVX512) — no TigerVNC libraries — so it can be shipped
 * to any x86 box and built with a few g++ commands (see
 * goRemoteAvx512.sh). Verifies each tier byte/bit-identical against a
 * scalar reference before timing; tiers unsupported by the host CPU are
 * skipped at runtime.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <vector>

#include <rfb/EncodeManagerSIMD.h>
#include <rfb/EncodeManagerAVX512.h>
#include <rfb/TightEncoderSIMD.h>

using namespace std::chrono;

static bool refCheckSolid(const uint32_t* b, int w, int h, int stride,
                          uint32_t c)
{
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++)
      if (b[(size_t)y * stride + x] != c)
        return false;
  }
  return true;
}

static int refRunLength(const uint32_t* b, int maxlen, uint32_t c)
{
  int n = 0;
  while (n < maxlen && b[n] == c)
    n++;
  return n;
}

static size_t refMonoPack(const uint32_t* row, int width, uint32_t bg,
                          uint8_t* dst)
{
  uint8_t* out = dst;
  int x = 0;
  for (; x + 8 <= width; x += 8) {
    uint8_t v = 0;
    for (int b = 0; b < 8; b++)
      if (row[x + b] != bg)
        v |= (uint8_t)(0x80 >> b);
    *out++ = v;
  }
  if (x < width) {
    uint8_t v = 0;
    unsigned m = 0x80;
    for (; x < width; x++) {
      if (row[x] != bg)
        v |= m;
      m >>= 1;
    }
    *out++ = v;
  }
  return out - dst;
}

template <typename F>
static double bench(F f, int reps)
{
  auto t0 = steady_clock::now();
  for (int i = 0; i < reps; i++)
    f();
  auto t1 = steady_clock::now();
  return duration<double, std::milli>(t1 - t0).count();
}

int main(int, char**)
{
  bool avx2 = __builtin_cpu_supports("avx2");
  bool avx512 = __builtin_cpu_supports("avx512bw");
  printf("cpu tiers: avx2=%d avx512bw=%d\n", avx2, avx512);

  srand(42);
  int failures = 0;

  /* correctness */
  const int TRIALS = 40000;
  std::vector<uint32_t> buf(4096 + 64);
  uint8_t r1[600], r2[600];

  for (int t = 0; t < TRIALS; t++) {
    int w = 1 + rand() % 2048;
    int h = 1 + rand() % 4;
    int stride = w + rand() % 17;
    uint32_t c = 0x123456;
    if ((size_t)(h * stride + w) > buf.size())
      buf.resize(h * stride + w);
    for (int i = 0; i < h * stride; i++)
      buf[i] = (rand() % 50) ? c : (uint32_t)rand();

    bool ref = refCheckSolid(buf.data(), w, h, stride, c);
    if (avx2 && rfb::avx2_checkSolid32(buf.data(), w, h, stride, c) != ref)
      { fprintf(stderr, "FAIL avx2 checkSolid t=%d\n", t); failures++; }
    if (avx512 && rfb::avx512_checkSolid32(buf.data(), w, h, stride, c) != ref)
      { fprintf(stderr, "FAIL avx512 checkSolid t=%d\n", t); failures++; }

    int rr = refRunLength(buf.data(), w, c);
    if (avx2 && rfb::avx2_runLength32(buf.data(), w, c) != rr)
      { fprintf(stderr, "FAIL avx2 runLength t=%d\n", t); failures++; }
    if (avx512 && rfb::avx512_runLength32(buf.data(), w, c) != rr)
      { fprintf(stderr, "FAIL avx512 runLength t=%d\n", t); failures++; }

    memset(r1, 0xAA, sizeof(r1));
    memset(r2, 0xAA, sizeof(r2));
    size_t n = refMonoPack(buf.data(), w, c, r1);
    if (avx2) {
      rfb::avx2_tightMonoPackRow32(buf.data(), w, c, r2);
      if (memcmp(r1, r2, n) || r2[(w + 7) / 8] != 0xAA)
        { fprintf(stderr, "FAIL avx2 monoPack t=%d w=%d\n", t, w); failures++; }
    }
    if (avx512) {
      memset(r2, 0xAA, sizeof(r2));
      rfb::avx512_tightMonoPackRow32(buf.data(), w, c, r2);
      if (memcmp(r1, r2, n) || r2[(w + 7) / 8] != 0xAA)
        { fprintf(stderr, "FAIL avx512 monoPack t=%d w=%d\n", t, w); failures++; }
    }
    if (failures > 10)
      break;
  }

  if (failures) {
    printf("%d correctness FAILURES\n", failures);
    return 1;
  }
  printf("correctness: %d randomized trials OK\n", TRIALS);

  /* perf: 1920px rows / 1920x1080 solid */
  const int W = 1920, H = 1080, REPS = 2000, ROWREPS = 200000;
  std::vector<uint32_t> fb((size_t)W * H, 0x123456u);
  std::vector<uint32_t> row(W);
  for (int x = 0; x < W; x++)
    row[x] = (x % 5) ? 0x123456u : 0x654321u;
  uint8_t dst[256];
  volatile int sink = 0;

  // Each kernel is timed over the same number of reps for every tier
  // and reported as ns per call, so the columns are directly
  // comparable.
  auto report = [&](const char* name, int reps,
                    double scalarMs, double avx2Ms, double avx512Ms) {
    printf("%-22s scalar %8.1f ns", name, scalarMs * 1e6 / reps);
    if (avx2Ms > 0)
      printf("  avx2 %8.1f (%.2fx)", avx2Ms * 1e6 / reps, scalarMs / avx2Ms);
    if (avx512Ms > 0)
      printf("  avx512 %8.1f (%.2fx)", avx512Ms * 1e6 / reps,
             scalarMs / avx512Ms);
    printf("\n");
  };

  {
    int reps = REPS / 10;   // full-frame scan: fewer reps
    double sc = bench([&]{ sink += refCheckSolid(fb.data(), W, H, W, 0x123456u); }, reps);
    double a2 = avx2 ? bench([&]{ sink += rfb::avx2_checkSolid32(fb.data(), W, H, W, 0x123456u); }, reps) : 0;
    double a5 = avx512 ? bench([&]{ sink += rfb::avx512_checkSolid32(fb.data(), W, H, W, 0x123456u); }, reps) : 0;
    report("checkSolid 1920x1080", reps, sc, a2, a5);
  }

  {
    int reps = ROWREPS / 10;
    std::vector<uint32_t> runbuf((size_t)W, 0x123456u);
    double sc = bench([&]{ sink += refRunLength(runbuf.data(), W, 0x123456u); }, reps);
    double a2 = avx2 ? bench([&]{ sink += rfb::avx2_runLength32(runbuf.data(), W, 0x123456u); }, reps) : 0;
    double a5 = avx512 ? bench([&]{ sink += rfb::avx512_runLength32(runbuf.data(), W, 0x123456u); }, reps) : 0;
    report("runLength 1920px", reps, sc, a2, a5);
  }

  {
    int reps = ROWREPS / 10;
    double sc = bench([&]{ refMonoPack(row.data(), W, 0x123456u, dst); sink += dst[0]; }, reps);
    double a2 = avx2 ? bench([&]{ rfb::avx2_tightMonoPackRow32(row.data(), W, 0x123456u, dst); sink += dst[0]; }, reps) : 0;
    double a5 = avx512 ? bench([&]{ rfb::avx512_tightMonoPackRow32(row.data(), W, 0x123456u, dst); sink += dst[0]; }, reps) : 0;
    report("monoPack 1920px", reps, sc, a2, a5);
  }

  printf("ALL PASS\n");
  return 0;
}
