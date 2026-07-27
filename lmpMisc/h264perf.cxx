// Standalone perf/correctness harness for H264LibavDecoderContext.
// Feeds a raw Annex-B H.264 elementary stream through the exact decoder
// code path the viewer uses, timing aggregate decode throughput.
//
// Build: see goH264Perf.sh
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <chrono>

#include <rfb/PixelFormat.h>
#include <rfb/PixelBuffer.h>
#include <rfb/H264DecoderContext.h>
#include <core/Rect.h>

using namespace rfb;

int main(int argc, char** argv)
{
  if (argc < 4) {
    fprintf(stderr, "usage: %s <file.264> <width> <height> [iters]\n", argv[0]);
    return 1;
  }
  const char* path = argv[1];
  int w = atoi(argv[2]);
  int h = atoi(argv[3]);
  int iters = (argc > 4) ? atoi(argv[4]) : 50;

  FILE* f = fopen(path, "rb");
  if (!f) { perror("fopen"); return 1; }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  std::vector<uint8_t> buf(sz);
  if (fread(buf.data(), 1, sz, f) != (size_t)sz) { perror("fread"); return 1; }
  fclose(f);

  PixelFormat pf(32, 24, false, true, 255, 255, 255, 16, 8, 0);
  ManagedPixelBuffer pb(pf, w, h);
  core::Rect r(0, 0, w, h);

  H264DecoderContext* ctx = H264DecoderContext::createContext(r);

  // Warmup (also primes the decoder / allocates internal buffers)
  ctx->decode(buf.data(), buf.size(), &pb);

  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < iters; i++)
    ctx->decode(buf.data(), buf.size(), &pb);
  auto t1 = std::chrono::steady_clock::now();

  double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  printf("%-16s %2d passes x %ld bytes : %8.1f ms total, %7.2f ms/pass\n",
         path, iters, sz, ms, ms / iters);

  delete ctx;
  return 0;
}
