// Correctness + perf harness for the EncodeManager AVX2 helpers.
// Verifies avx2_checkSolid32 / avx2_runLength32 are byte-identical to scalar
// references across edge cases, then benchmarks them.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <chrono>
#include <rfb/EncodeManagerSIMD.h>

using namespace rfb;

static bool scalar_checkSolid32(const uint32_t* buf, int w, int h,
                                int stride, uint32_t colour) {
  for (int y = 0; y < h; y++) {
    const uint32_t* p = buf + (size_t)y * stride;
    for (int x = 0; x < w; x++)
      if (p[x] != colour) return false;
  }
  return true;
}

static int scalar_runLength32(const uint32_t* buf, int maxlen, uint32_t colour) {
  int i = 0;
  while (i < maxlen && buf[i] == colour) i++;
  return i;
}

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } } while(0)

int main() {
  srand(1234);

  // ---- checkSolid32 correctness ----
  for (int trial = 0; trial < 20000; trial++) {
    int w = 1 + rand() % 70;
    int h = 1 + rand() % 8;
    int stride = w + rand() % 5;          // padding
    uint32_t colour = rand();
    std::vector<uint32_t> buf((size_t)stride * h);
    // fill rows with colour, padding with garbage
    for (int y = 0; y < h; y++)
      for (int x = 0; x < stride; x++)
        buf[(size_t)y*stride + x] = (x < w) ? colour : 0xDEADBEEF;
    // optionally corrupt one in-bounds pixel
    if (rand() % 2) {
      int cy = rand() % h, cx = rand() % w;
      buf[(size_t)cy*stride + cx] = colour ^ (1u << (rand()%32));
    }
    bool s = scalar_checkSolid32(buf.data(), w, h, stride, colour);
    bool v = avx2_checkSolid32(buf.data(), w, h, stride, colour);
    if (s != v) { printf("FAIL checkSolid w=%d h=%d stride=%d: scalar=%d simd=%d\n", w,h,stride,s,v); failures++; if (failures>10) return 1; }
  }
  // padding must be ignored: corrupt only padding -> still solid
  {
    int w=16,h=4,stride=20; uint32_t c=0x11223344;
    std::vector<uint32_t> buf((size_t)stride*h, c);
    for (int y=0;y<h;y++) for (int x=w;x<stride;x++) buf[(size_t)y*stride+x]=0;
    CHECK(avx2_checkSolid32(buf.data(),w,h,stride,c)==true, "padding ignored");
  }

  // ---- runLength32 correctness ----
  for (int trial = 0; trial < 20000; trial++) {
    int maxlen = 1 + rand() % 200;
    uint32_t colour = rand();
    std::vector<uint32_t> buf(maxlen);
    int truerun = rand() % (maxlen + 1);
    for (int i = 0; i < maxlen; i++)
      buf[i] = (i < truerun) ? colour : (colour ^ (1u + (rand()&0xFFFF)));
    // ensure the breaking pixel actually differs
    if (truerun < maxlen) buf[truerun] = colour ^ 0x80000000u;
    int s = scalar_runLength32(buf.data(), maxlen, colour);
    int v = avx2_runLength32(buf.data(), maxlen, colour);
    if (s != v) { printf("FAIL runLength maxlen=%d truerun=%d: scalar=%d simd=%d\n", maxlen,truerun,s,v); failures++; if (failures>10) return 1; }
  }

  if (failures) { printf("%d FAILURES\n", failures); return 1; }
  printf("correctness: ALL PASS (40000 randomized trials + edge cases)\n");

  // ---- perf ----
  const int W=1920, H=1080;
  std::vector<uint32_t> big((size_t)W*H, 0x01020304);
  const int iters = 200;

  // checkSolid worst case: fully solid (must scan everything to return true)
  auto t0 = std::chrono::steady_clock::now();
  volatile bool acc=false;
  for (int i=0;i<iters;i++) acc ^= scalar_checkSolid32(big.data(), W, H, W, 0x01020304);
  auto t1 = std::chrono::steady_clock::now();
  for (int i=0;i<iters;i++) acc ^= avx2_checkSolid32(big.data(), W, H, W, 0x01020304);
  auto t2 = std::chrono::steady_clock::now();
  double sc = std::chrono::duration<double,std::milli>(t1-t0).count()/iters;
  double vc = std::chrono::duration<double,std::milli>(t2-t1).count()/iters;
  printf("checkSolid32 %dx%d solid : scalar %.3f ms  simd %.3f ms  (%.2fx)\n",
         W,H, sc, vc, sc/vc);

  // runLength over a long single run
  auto t3 = std::chrono::steady_clock::now();
  volatile long racc=0;
  for (int i=0;i<iters*H;i++) racc += scalar_runLength32(big.data(), W, 0x01020304);
  auto t4 = std::chrono::steady_clock::now();
  for (int i=0;i<iters*H;i++) racc += avx2_runLength32(big.data(), W, 0x01020304);
  auto t5 = std::chrono::steady_clock::now();
  double sr = std::chrono::duration<double,std::milli>(t4-t3).count()/(iters*H);
  double vr = std::chrono::duration<double,std::milli>(t5-t4).count()/(iters*H);
  printf("runLength32  %d-px run    : scalar %.5f ms  simd %.5f ms  (%.2fx)\n",
         W, sr, vr, sr/vr);
  (void)acc; (void)racc;
  return 0;
}
