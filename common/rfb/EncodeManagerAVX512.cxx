/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Compiled with -mavx512f -mavx512bw (see common/rfb/CMakeLists.txt);
// nothing here may be called without a runtime avx512bw check.

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <rfb/EncodeManagerAVX512.h>

#include <immintrin.h>

namespace rfb {

bool avx512_checkSolid32(const uint32_t* buffer, int width, int height,
                         int stride, uint32_t colourValue)
{
  const __m512i vcol = _mm512_set1_epi32((int)colourValue);
  int tail = width & 15;
  int aligned = width - tail;
  __mmask16 tailMask = (__mmask16)((1u << tail) - 1);

  for (int y = 0; y < height; y++) {
    const uint32_t* row = buffer + (size_t)y * stride;
    int x = 0;

    for (; x < aligned; x += 16) {
      __m512i px = _mm512_loadu_si512((const void*)(row + x));
      __mmask16 neq = _mm512_cmpneq_epi32_mask(px, vcol);
      if (neq)
        return false;
    }

    if (tail) {
      __m512i px = _mm512_maskz_loadu_epi32(tailMask, (const void*)(row + x));
      __mmask16 neq = _mm512_mask_cmpneq_epi32_mask(tailMask, px, vcol);
      if (neq)
        return false;
    }
  }

  return true;
}

int avx512_runLength32(const uint32_t* buffer, int maxlen,
                       uint32_t colourValue)
{
  const __m512i vcol = _mm512_set1_epi32((int)colourValue);
  int len = 0;

  while (len + 16 <= maxlen) {
    __m512i px = _mm512_loadu_si512((const void*)(buffer + len));
    __mmask16 neq = _mm512_cmpneq_epi32_mask(px, vcol);
    if (neq)
      return len + __builtin_ctz((unsigned)neq);
    len += 16;
  }

  while (len < maxlen && buffer[len] == colourValue)
    len++;

  return len;
}

void avx512_tightMonoPackRow32(const uint32_t* buffer, int width,
                               uint32_t bg, uint8_t* dst)
{
  const __m512i vbg = _mm512_set1_epi32((int)bg);
  // Reverse the 16 lanes so mask bit j corresponds to pixel 15-j: the
  // two output bytes (MSB-first per the Tight mono filter) then fall
  // straight out of the compare mask.
  const __m512i rev = _mm512_setr_epi32(15, 14, 13, 12, 11, 10, 9, 8,
                                        7, 6, 5, 4, 3, 2, 1, 0);

  int x = 0;
  int aligned = width & ~15;

  for (; x < aligned; x += 16) {
    __m512i px = _mm512_loadu_si512((const void*)(buffer + x));
    px = _mm512_permutexvar_epi32(rev, px);
    __mmask16 m = _mm512_cmpneq_epi32_mask(px, vbg);
    dst[x >> 3] = (uint8_t)(m >> 8);
    dst[(x >> 3) + 1] = (uint8_t)m;
  }

  // Scalar tail, MSB-first — identical to the historical loop.
  if (x < width) {
    uint8_t value = 0;
    unsigned mask = 0x80;
    uint8_t* out = dst + (x >> 3);
    for (; x < width; x++) {
      if (buffer[x] != bg)
        value |= mask;
      mask >>= 1;
      if (mask == 0) {
        *out++ = value;
        value = 0;
        mask = 0x80;
      }
    }
    if (mask != 0x80)
      *out = value;
  }
}

}
