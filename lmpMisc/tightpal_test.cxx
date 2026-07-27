// Correctness + perf for the AVX2 Tight palette filters vs scalar references.
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <chrono>
#include <rfb/TightDecoderSIMD.h>

using namespace rfb;

// Scalar references mirroring TightDecoder::FilterPalette.
static void scalar8(const uint32_t* pal, const uint8_t* src, uint32_t* dst, int n) {
  for (int i = 0; i < n; i++) dst[i] = pal[src[i]];
}
static void scalar1(const uint32_t* pal, const uint8_t* src, uint32_t* dst, int w) {
  int x = 0;
  const uint8_t* s = src;
  while (x + 8 <= w) { uint8_t bits = *s++; for (int b = 7; b >= 0; b--) dst[x++] = pal[(bits>>b)&1]; }
  if (x < w) { uint8_t bits = *s++; for (int b = 7; x < w; x++, b--) dst[x] = pal[(bits>>b)&1]; }
}

int main() {
  srand(7);
  int fails = 0;
  (void)scalar8;

  // 2-colour correctness
  for (int t = 0; t < 30000; t++) {
    int w = 1 + rand() % 300;
    uint32_t pal[2] = { (uint32_t)rand(), (uint32_t)rand() };
    int nbytes = (w + 7) / 8;
    std::vector<uint8_t> src(nbytes);
    for (int i = 0; i < nbytes; i++) src[i] = rand() & 0xFF;
    std::vector<uint32_t> a(w + 8, 0xCAFE), b(w + 8, 0xBEEF);
    scalar1(pal, src.data(), a.data(), w);
    avx2_tightPalette1_32(pal, src.data(), b.data(), w);
    for (int i = 0; i < w; i++) if (a[i] != b[i]) { printf("FAIL pal1 w=%d i=%d: %x vs %x\n", w, i, a[i], b[i]); if (++fails>8) return 1; break; }
    if (b[w] != 0xBEEF) { printf("FAIL pal1 overran at w=%d\n", w); if (++fails>8) return 1; }
  }

  if (fails) { printf("%d FAILURES\n", fails); return 1; }
  printf("Tight 2-colour palette filter: ALL PASS (30000 trials)\n");

  // perf (2-colour path)
  const int W = 1920, ITER = 4000;
  uint32_t pal[2] = { 0x11223344u, 0x55667788u };
  std::vector<uint8_t> bitsrc((W+7)/8); for (size_t i=0;i<bitsrc.size();i++) bitsrc[i]=rand()&0xFF;
  std::vector<uint32_t> out(W);

  auto t2=std::chrono::steady_clock::now();
  for (int i=0;i<ITER;i++) scalar1(pal, bitsrc.data(), out.data(), W);
  auto t3=std::chrono::steady_clock::now();
  for (int i=0;i<ITER;i++) avx2_tightPalette1_32(pal, bitsrc.data(), out.data(), W);
  auto t4=std::chrono::steady_clock::now();
  auto ms=[](auto a, auto b){ return std::chrono::duration<double,std::milli>(b-a).count(); };
  printf("2-colour %d-px row: scalar %.4f ms  simd %.4f ms  (%.2fx)\n", W, ms(t2,t3)/ITER, ms(t3,t4)/ITER, ms(t2,t3)/ms(t3,t4));
  return 0;
}
