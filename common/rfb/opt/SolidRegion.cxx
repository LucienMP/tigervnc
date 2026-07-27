/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <rfb/opt/SolidRegion.h>

#include <rfb/PixelBuffer.h>
#include <rfb/EncodeManagerSIMD.h>
#include <rfb/EncodeManagerAVX512.h>

namespace rfb {

// One span check on the directly-held buffer. `p` points at the span's
// first pixel, stride is in pixels. The AVX2 entry point internally
// loops rows and short-circuits at the first mismatch, exactly like the
// scalar loop.
template<class T>
static inline bool solidSpan(const T* p, int w, int h, int stride,
                             T colour, bool useSimd, bool useSimd512)
{
  if (sizeof(T) == 4 && useSimd512)
    return avx512_checkSolid32((const uint32_t*)p, w, h, stride,
                               (uint32_t)colour);
  if (sizeof(T) == 4 && useSimd)
    return avx2_checkSolid32((const uint32_t*)p, w, h, stride,
                             (uint32_t)colour);

  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      if (p[x] != colour)
        return false;
    }
    p += stride;
  }
  return true;
}

template<class T>
static bool findMaxSolidRectT(const core::Rect& rect, int seedX, int seedY,
                              T colour, const T* buffer, int stride,
                              int searchBlock, int minBlockArea,
                              core::Rect* er)
{
  static const bool have_avx2 = __builtin_cpu_supports("avx2");
  static const bool have_avx512 = __builtin_cpu_supports("avx512bw");

  // buffer points at rect.tl
  auto solid = [&](int ax, int ay, int w, int h) {
    const T* p = buffer + (size_t)(ay - rect.tl.y) * stride +
                 (ax - rect.tl.x);
    return solidSpan(p, w, h, stride, colour, have_avx2, have_avx512);
  };

  /* Phase 1 — block-granular growth down and right from the seed.
   * Width-first per searchBlock-row band, backing off on mismatch and
   * keeping the width/height combination with the largest area.
   * Decision-identical to the old extendSolidAreaByBlock(), except the
   * seed tile itself (first block of the first band) is not re-checked:
   * the caller just verified it. */
  int w_prev = rect.br.x - seedX;
  int w_best = 0, h_best = 0;
  bool seedBand = true;

  for (int dy = seedY; dy < rect.br.y; dy += searchBlock) {
    int dh = searchBlock;
    if (dy + dh > rect.br.y)
      dh = rect.br.y - dy;

    int dw = searchBlock;
    if (dw > w_prev)
      dw = w_prev;

    // First block of each band decides whether the band (and thus the
    // whole growth) continues.
    if (!seedBand && !solid(seedX, dy, dw, dh))
      break;
    seedBand = false;

    int dx;
    for (dx = seedX + dw; dx < seedX + w_prev;) {
      dw = searchBlock;
      if (dx + dw > seedX + w_prev)
        dw = seedX + w_prev - dx;

      if (!solid(dx, dy, dw, dh))
        break;

      dx += dw;
    }

    w_prev = dx - seedX;
    if (w_prev * (dy + dh - seedY) > w_best * h_best) {
      w_best = w_prev;
      h_best = dy + dh - seedY;
    }
  }

  core::Rect erb(seedX, seedY, seedX + w_best, seedY + h_best);

  // Covered the entire search rect already?
  if (erb == rect) {
    *er = erb;
    return true;
  }

  // Don't bother refining tiny areas (old SolidBlockMinArea bail).
  if (erb.area() < minBlockArea)
    return false;

  /* Phase 2 — pixel-granular growth in all four directions, identical
   * to the old extendSolidAreaByPixel(): rows first at the block area's
   * width, then columns at the extended height. */
  int cy;
  for (cy = erb.tl.y - 1; cy >= rect.tl.y; cy--) {
    if (!solid(erb.tl.x, cy, erb.width(), 1))
      break;
  }
  er->tl.y = cy + 1;

  for (cy = erb.br.y; cy < rect.br.y; cy++) {
    if (!solid(erb.tl.x, cy, erb.width(), 1))
      break;
  }
  er->br.y = cy;

  int cx;
  for (cx = erb.tl.x - 1; cx >= rect.tl.x; cx--) {
    if (!solid(cx, er->tl.y, 1, er->height()))
      break;
  }
  er->tl.x = cx + 1;

  for (cx = erb.br.x; cx < rect.br.x; cx++) {
    if (!solid(cx, er->tl.y, 1, er->height()))
      break;
  }
  er->br.x = cx;

  return true;
}

bool findMaxSolidRect(const core::Rect& rect, int seedX, int seedY,
                      const uint8_t* colourValue, const PixelBuffer* pb,
                      int searchBlock, int minBlockArea,
                      core::Rect* er)
{
  const uint8_t* buffer;
  int stride;

  buffer = pb->getBuffer(rect, &stride);

  switch (pb->getPF().bpp) {
  case 32:
    return findMaxSolidRectT(rect, seedX, seedY,
                             *(const uint32_t*)colourValue,
                             (const uint32_t*)buffer, stride,
                             searchBlock, minBlockArea, er);
  case 16:
    return findMaxSolidRectT(rect, seedX, seedY,
                             *(const uint16_t*)colourValue,
                             (const uint16_t*)buffer, stride,
                             searchBlock, minBlockArea, er);
  default:
    return findMaxSolidRectT(rect, seedX, seedY,
                             *colourValue,
                             buffer, stride,
                             searchBlock, minBlockArea, er);
  }
}

}
