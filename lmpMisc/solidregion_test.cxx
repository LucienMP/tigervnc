/* solidregion_test.cxx — equivalence + perf for opt/SolidRegion.
 *
 * findMaxSolidRect() must return bit-identical results to the historical
 * EncodeManager::extendSolidAreaByBlock() + extendSolidAreaByPixel()
 * composition (including the SolidBlockMinArea bail). A frozen copy of
 * that pair lives in this file as the reference; thousands of randomized
 * framebuffers with painted solid areas are checked seed-by-seed exactly
 * the way EncodeManager::findSolidRect() walks its seed grid.
 *
 * Perf section: (a) a full-screen solid fill, (b) a small solid patch
 * inside a large noise rect — the case the old per-tile getBuffer()
 * dispatch overhead hits hardest.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>

#include <chrono>

#include <core/Rect.h>
#include <rfb/PixelBuffer.h>
#include <rfb/PixelFormat.h>
#include <rfb/opt/SolidRegion.h>

using core::Rect;

static const int SolidSearchBlock = 16;   // frozen copies of the
static const int SolidBlockMinArea = 2048; // EncodeManager constants

static const rfb::PixelFormat fbPF(32, 24, false, true, 255, 255, 255, 0, 8, 16);

/* ---------- frozen reference: the historical implementation ---------- */

static bool refCheckSolidTile(const Rect& r, uint32_t colour,
                              const rfb::PixelBuffer* pb)
{
  const uint32_t* buffer;
  int stride;

  buffer = (const uint32_t*)pb->getBuffer(r, &stride);

  for (int y = 0; y < r.height(); y++) {
    for (int x = 0; x < r.width(); x++) {
      if (buffer[x] != colour)
        return false;
    }
    buffer += stride;
  }
  return true;
}

static void refExtendByBlock(const Rect& r, uint32_t colour,
                             const rfb::PixelBuffer* pb, Rect* er)
{
  int dx, dy, dw, dh;
  int w_prev;
  Rect sr;
  int w_best = 0, h_best = 0;

  w_prev = r.width();

  for (dy = r.tl.y; dy < r.br.y; dy += SolidSearchBlock) {
    dh = SolidSearchBlock;
    if (dy + dh > r.br.y)
      dh = r.br.y - dy;

    dw = SolidSearchBlock;
    if (dw > w_prev)
      dw = w_prev;

    sr.setXYWH(r.tl.x, dy, dw, dh);
    if (!refCheckSolidTile(sr, colour, pb))
      break;

    for (dx = r.tl.x + dw; dx < r.tl.x + w_prev;) {
      dw = SolidSearchBlock;
      if (dx + dw > r.tl.x + w_prev)
        dw = r.tl.x + w_prev - dx;

      sr.setXYWH(dx, dy, dw, dh);
      if (!refCheckSolidTile(sr, colour, pb))
        break;

      dx += dw;
    }

    w_prev = dx - r.tl.x;
    if (w_prev * (dy + dh - r.tl.y) > w_best * h_best) {
      w_best = w_prev;
      h_best = dy + dh - r.tl.y;
    }
  }

  er->tl.x = r.tl.x;
  er->tl.y = r.tl.y;
  er->br.x = er->tl.x + w_best;
  er->br.y = er->tl.y + h_best;
}

static void refExtendByPixel(const Rect& r, const Rect& sr,
                             uint32_t colour, const rfb::PixelBuffer* pb,
                             Rect* er)
{
  int cx, cy;
  Rect tr;

  for (cy = sr.tl.y - 1; cy >= r.tl.y; cy--) {
    tr.setXYWH(sr.tl.x, cy, sr.width(), 1);
    if (!refCheckSolidTile(tr, colour, pb))
      break;
  }
  er->tl.y = cy + 1;

  for (cy = sr.br.y; cy < r.br.y; cy++) {
    tr.setXYWH(sr.tl.x, cy, sr.width(), 1);
    if (!refCheckSolidTile(tr, colour, pb))
      break;
  }
  er->br.y = cy;

  for (cx = sr.tl.x - 1; cx >= r.tl.x; cx--) {
    tr.setXYWH(cx, er->tl.y, 1, er->height());
    if (!refCheckSolidTile(tr, colour, pb))
      break;
  }
  er->tl.x = cx + 1;

  for (cx = sr.br.x; cx < r.br.x; cx++) {
    tr.setXYWH(cx, er->tl.y, 1, er->height());
    if (!refCheckSolidTile(tr, colour, pb))
      break;
  }
  er->br.x = cx;
}

// The historical composition from findSolidRect(): returns false on the
// SolidBlockMinArea bail (continue), true + *er otherwise.
static bool refFindMaxSolidRect(const Rect& rect, int dx, int dy,
                                uint32_t colour, const rfb::PixelBuffer* pb,
                                Rect* er)
{
  Rect sr, erb;

  sr.setXYWH(dx, dy, rect.br.x - dx, rect.br.y - dy);
  refExtendByBlock(sr, colour, pb, &erb);

  if (erb == rect) {
    *er = erb;
    return true;
  }

  if (erb.area() < SolidBlockMinArea)
    return false;

  refExtendByPixel(rect, erb, colour, pb, er);
  return true;
}

/* ---------- content helpers ---------- */

static void fillRect(rfb::ManagedPixelBuffer& fb, const Rect& r,
                     uint32_t colour)
{
  int stride;
  uint8_t* buf = fb.getBufferRW(r, &stride);
  for (int y = 0; y < r.height(); y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < r.width(); x++)
      row[x] = colour;
  }
}

static void fillNoise(rfb::ManagedPixelBuffer& fb, const Rect& r)
{
  int stride;
  uint8_t* buf = fb.getBufferRW(r, &stride);
  for (int y = 0; y < r.height(); y++) {
    uint32_t* row = (uint32_t*)(buf + (size_t)y * stride * 4);
    for (int x = 0; x < r.width(); x++)
      row[x] = (uint32_t)rand() & 0x00ffffff;
  }
}

int main(int, char**)
{
  srand(42);

  const int W = 640, H = 480;
  rfb::ManagedPixelBuffer fb(fbPF, W, H);

  /* 1. correctness: randomized content, every solid seed in the grid */
  int trials = 0, seedsChecked = 0, failures = 0;
  const int TRIALS = 3000;

  for (int t = 0; t < TRIALS; t++) {
    fillNoise(fb, fb.getRect());
    // Paint 1-4 solid areas (random colour incl. overlapping areas)
    int nAreas = 1 + rand() % 4;
    for (int a = 0; a < nAreas; a++) {
      int x = rand() % (W - 64);
      int y = rand() % (H - 64);
      int w = 16 + rand() % (W - x - 16);
      int h = 16 + rand() % (H - y - 16);
      fillRect(fb, {x, y, x + w, y + h}, (uint32_t)rand() & 0x00ffffff);
    }

    // Random search rect, walked exactly like findSolidRect()
    int rx = rand() % (W / 2);
    int ry = rand() % (H / 2);
    Rect rect(rx, ry, rx + 32 + rand() % (W - rx - 32),
              ry + 32 + rand() % (H - ry - 32));

    for (int dy = rect.tl.y; dy < rect.br.y; dy += SolidSearchBlock) {
      int dh = SolidSearchBlock;
      if (dy + dh > rect.br.y)
        dh = rect.br.y - dy;
      for (int dx = rect.tl.x; dx < rect.br.x; dx += SolidSearchBlock) {
        int dw = SolidSearchBlock;
        if (dx + dw > rect.br.x)
          dw = rect.br.x - dx;

        uint32_t colour;
        int stride;
        colour = *(const uint32_t*)fb.getBuffer({dx, dy, dx+1, dy+1}, &stride);

        Rect seed(dx, dy, dx + dw, dy + dh);
        if (!refCheckSolidTile(seed, colour, &fb))
          continue;

        seedsChecked++;

        Rect refRect, optRect;
        bool refOk = refFindMaxSolidRect(rect, dx, dy, colour, &fb, &refRect);
        bool optOk = rfb::findMaxSolidRect(rect, dx, dy,
                                           (const uint8_t*)&colour, &fb,
                                           SolidSearchBlock,
                                           SolidBlockMinArea, &optRect);

        if (refOk != optOk ||
            (refOk && refRect != optRect)) {
          if (failures < 5)
            fprintf(stderr,
                    "FAIL trial=%d seed=(%d,%d) rect=(%d,%d-%d,%d): "
                    "ref ok=%d (%d,%d-%d,%d) opt ok=%d (%d,%d-%d,%d)\n",
                    t, dx, dy, rect.tl.x, rect.tl.y, rect.br.x, rect.br.y,
                    refOk, refRect.tl.x, refRect.tl.y, refRect.br.x, refRect.br.y,
                    optOk, optRect.tl.x, optRect.tl.y, optRect.br.x, optRect.br.y);
          failures++;
        }

        // Only the first solid seed per rect matters in the real caller
        // (it emits and recurses), but checking all seeds is stricter.
      }
    }
    trials++;
  }

  if (failures) {
    printf("%d equivalence failures over %d trials / %d seeds\n",
           failures, trials, seedsChecked);
    return 1;
  }
  printf("correctness: %d trials, %d solid seeds, all identical\n",
         trials, seedsChecked);

  /* 2. perf (a): full-screen solid 1920x1080 */
  rfb::ManagedPixelBuffer big(fbPF, 1920, 1080);
  fillRect(big, big.getRect(), 0x00336699);
  uint32_t colour = 0x00336699;
  Rect er;

  const int REPS = 200;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++)
    refFindMaxSolidRect(big.getRect(), 0, 0, colour, &big, &er);
  auto t1 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++)
    rfb::findMaxSolidRect(big.getRect(), 0, 0, (const uint8_t*)&colour,
                          &big, SolidSearchBlock, SolidBlockMinArea, &er);
  auto t2 = std::chrono::steady_clock::now();

  double refMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / REPS;
  double optMs = std::chrono::duration<double, std::milli>(t2 - t1).count() / REPS;
  printf("full-screen solid 1920x1080: ref %.3f ms, opt %.3f ms (%.2fx)\n",
         refMs, optMs, refMs / optMs);

  /* 2. perf (b): small solid patch in a large noise rect */
  fillNoise(big, big.getRect());
  fillRect(big, {800, 400, 1100, 640}, 0x00aa5500);
  colour = 0x00aa5500;

  auto t3 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++)
    refFindMaxSolidRect(big.getRect(), 800, 400, colour, &big, &er);
  auto t4 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++)
    rfb::findMaxSolidRect(big.getRect(), 800, 400, (const uint8_t*)&colour,
                          &big, SolidSearchBlock, SolidBlockMinArea, &er);
  auto t5 = std::chrono::steady_clock::now();

  refMs = std::chrono::duration<double, std::milli>(t4 - t3).count() / REPS;
  optMs = std::chrono::duration<double, std::milli>(t5 - t4).count() / REPS;
  printf("300x240 patch in 1920x1080 noise: ref %.3f ms, opt %.3f ms (%.2fx)\n",
         refMs, optMs, refMs / optMs);

  printf("ALL PASS\n");
  return 0;
}
