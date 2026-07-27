// Proves the restructured analyseRect (run-skip, optionally AVX2) produces
// byte-identical results to the original per-pixel algorithm: same return
// value, same rleRuns, and same palette (colour->count) contents.
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <rfb/Palette.h>
#include <rfb/EncodeManagerSIMD.h>

using namespace rfb;

struct Info { Palette palette; int rleRuns; };

// Exact copy of the ORIGINAL algorithm.
static bool analyseOrig(int width, int height, const uint32_t* buffer,
                        int stride, Info* info, int maxColours) {
  int pad; uint32_t colour; int count;
  info->rleRuns = 0; info->palette.clear();
  pad = stride - width;
  colour = buffer[0]; count = 0;
  while (height--) {
    int w_ = width;
    while (w_--) {
      if (*buffer != colour) {
        if (!info->palette.insert(colour, count)) return false;
        if (info->palette.size() > maxColours) return false;
        info->rleRuns++;
        colour = *buffer; count = 0;
      }
      buffer++; count++;
    }
    buffer += pad;
  }
  if (!info->palette.insert(colour, count)) return false;
  if (info->palette.size() > maxColours) return false;
  return true;
}

// The RESTRUCTURED algorithm (mirrors EncodeManager.cxx). useSimd toggles
// the AVX2 run-length primitive vs scalar run-skip.
static bool analyseNew(int width, int height, const uint32_t* buffer,
                       int stride, Info* info, int maxColours, bool useSimd) {
  uint32_t colour; int count;
  info->rleRuns = 0; info->palette.clear();
  colour = buffer[0]; count = 0;
  while (height--) {
    const uint32_t* rowEnd = buffer + width;
    while (buffer < rowEnd) {
      int avail = (int)(rowEnd - buffer);
      int run;
      if (useSimd) run = avx2_runLength32(buffer, avail, colour);
      else { run = 0; while (run < avail && buffer[run] == colour) run++; }
      buffer += run; count += run;
      if (buffer < rowEnd) {
        if (!info->palette.insert(colour, count)) return false;
        if (info->palette.size() > maxColours) return false;
        info->rleRuns++;
        colour = *buffer; count = 0;
      }
    }
    buffer += stride - width;
  }
  if (!info->palette.insert(colour, count)) return false;
  if (info->palette.size() > maxColours) return false;
  return true;
}

static bool samePalette(Palette& a, Palette& b) {
  if (a.size() != b.size()) return false;
  for (int i = 0; i < a.size(); i++) {
    uint32_t c = a.getColour(i);
    int ca = a.getCount(i);
    // find c in b
    bool found = false;
    for (int j = 0; j < b.size(); j++)
      if (b.getColour(j) == c) { if (b.getCount(j) != ca) return false; found = true; break; }
    if (!found) return false;
  }
  return true;
}

int main() {
  srand(99);
  int fails = 0;
  const int maxColours = 256;

  for (int trial = 0; trial < 60000; trial++) {
    int w = 1 + rand() % 40;
    int h = 1 + rand() % 10;
    int stride = w + rand() % 4;
    int palN = 1 + rand() % 10;            // distinct colours to draw from
    uint32_t pal[10];
    for (int i = 0; i < palN; i++) pal[i] = rand();
    std::vector<uint32_t> buf((size_t)stride * h);
    int mode = rand() % 3;
    for (int y = 0; y < h; y++) {
      for (int x = 0; x < stride; x++) {
        uint32_t v;
        if (mode == 0) v = pal[rand()%palN];               // random few-colour
        else if (mode == 1) v = pal[(x/3) % palN];         // runs
        else v = pal[0];                                   // solid
        buf[(size_t)y*stride + x] = v;
      }
    }

    Info io, in_scalar, in_simd;
    bool ro = analyseOrig(w, h, buf.data(), stride, &io, maxColours);
    bool rs = analyseNew (w, h, buf.data(), stride, &in_scalar, maxColours, false);
    bool rv = analyseNew (w, h, buf.data(), stride, &in_simd,   maxColours, true);

    if (ro != rs || ro != rv ||
        io.rleRuns != in_scalar.rleRuns || io.rleRuns != in_simd.rleRuns ||
        !samePalette(io.palette, in_scalar.palette) ||
        !samePalette(io.palette, in_simd.palette)) {
      printf("FAIL trial=%d w=%d h=%d stride=%d mode=%d: ret o/s/v=%d/%d/%d runs=%d/%d/%d sz=%d/%d/%d\n",
             trial,w,h,stride,mode, ro,rs,rv, io.rleRuns,in_scalar.rleRuns,in_simd.rleRuns,
             io.palette.size(), in_scalar.palette.size(), in_simd.palette.size());
      if (++fails > 12) return 1;
    }
  }
  if (fails) { printf("%d FAILURES\n", fails); return 1; }
  printf("analyseRect equivalence: ALL PASS (60000 trials, scalar + AVX2 vs original)\n");
  return 0;
}
