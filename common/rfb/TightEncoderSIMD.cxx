/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Compiled with -mavx2 (see common/rfb/CMakeLists.txt); nothing here
// may be called without a runtime AVX2 check.

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <rfb/TightEncoderSIMD.h>

#include <immintrin.h>

namespace rfb {

void avx2_tightMonoPackRow32(const uint32_t* buffer, int width,
                             uint32_t bg, uint8_t* dst)
{
  const __m256i vbg = _mm256_set1_epi32((int)bg);
  // Reverses the lane order so the movemask bit for pixel i lands at
  // bit position 7-i — exactly the MSB-first layout the Tight mono
  // filter uses, with no per-byte bit reversal needed.
  const __m256i rev = _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0);

  int x = 0;
  int aligned = width & ~7;

  for (; x < aligned; x += 8) {
    __m256i px = _mm256_loadu_si256((const __m256i*)(buffer + x));
    __m256i eq = _mm256_cmpeq_epi32(px, vbg);
    eq = _mm256_permutevar8x32_epi32(eq, rev);
    int m = _mm256_movemask_ps(_mm256_castsi256_ps(eq));
    dst[x >> 3] = (uint8_t)~m;
  }

  if (x < width) {
    uint8_t value = 0;
    unsigned mask = 0x80;
    for (; x < width; x++) {
      if (buffer[x] != bg)
        value |= mask;
      mask >>= 1;
    }
    dst[aligned >> 3] = value;
  }

  _mm256_zeroupper();
}

}
