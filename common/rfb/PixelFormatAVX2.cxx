/* Copyright 2026 TigerVNC contributors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this software; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 * USA.
 */

// Compiled with -mavx2 (implies SSSE3, SSE4.1).
// Runtime-guarded by __builtin_cpu_supports("avx2") in PixelFormat.cxx.
//
// _mm256_shuffle_epi8 operates WITHIN each 16-byte lane.  For a 32bpp→32bpp
// intra-pixel shuffle the within-lane pattern is identical for both lanes,
// so we replicate the 16-byte mask into both halves of the 256-bit register.

#include <immintrin.h>   // AVX2 + SSSE3 + SSE4.1
#include <stdint.h>
#include <string.h>

#include <rfb/PixelFormatSIMD.h>

namespace rfb {

// ---------------------------------------------------------------------------
// Mask builders
// ---------------------------------------------------------------------------

// 128-bit mask for 4-pixel 32bpp→32bpp shuffle (SSSE3 cleanup loop).
static __m128i make_888_mask128(const uint8_t shuf[4])
{
  int8_t m[16];
  for (int p = 0; p < 4; p++)
    for (int b = 0; b < 4; b++)
      m[p*4 + b] = (int8_t)((int)shuf[b] + p*4);
  return _mm_loadu_si128((const __m128i*)m);
}

// 256-bit mask for 8-pixel 32bpp→32bpp shuffle (AVX2 main loop).
// _mm256_shuffle_epi8 addresses bytes within each 16-byte lane separately,
// so both lanes carry the same within-lane 4-pixel pattern.
static __m256i make_888_mask256(const uint8_t shuf[4])
{
  int8_t m[32];
  for (int lane = 0; lane < 2; lane++)
    for (int p = 0; p < 4; p++)
      for (int b = 0; b < 4; b++)
        m[lane*16 + p*4 + b] = (int8_t)((int)shuf[b] + p*4);
  return _mm256_loadu_si256((const __m256i*)m);
}

// ---------------------------------------------------------------------------
// avx2_bufferFromBuffer888 — 32bpp → 32bpp channel/endian shuffle
// ---------------------------------------------------------------------------

void avx2_bufferFromBuffer888(uint8_t* dst, const uint8_t* src,
                              int w, int h, int dstStride, int srcStride,
                              const uint8_t shuf[4])
{
  const __m256i mask256 = make_888_mask256(shuf);
  const __m128i mask128 = make_888_mask128(shuf);
  const size_t dstRowBytes = (size_t)dstStride * 4;
  const size_t srcRowBytes = (size_t)srcStride * 4;

  for (int y = 0; y < h; y++) {
    uint8_t*       d = dst + y * dstRowBytes;
    const uint8_t* s = src + y * srcRowBytes;
    int x = 0;

    // AVX2: 8 pixels (32 bytes in, 32 bytes out) per iteration.
    for (; x <= w - 8; x += 8, s += 32, d += 32)
      _mm256_storeu_si256((__m256i*)d,
                          _mm256_shuffle_epi8(
                              _mm256_loadu_si256((const __m256i*)s), mask256));

    // SSSE3 cleanup: remaining groups of 4.
    for (; x <= w - 4; x += 4, s += 16, d += 16)
      _mm_storeu_si128((__m128i*)d,
                       _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)s), mask128));

    // Scalar tail: shuf[j] = src byte index for dst byte j.
    for (; x < w; x++, s += 4, d += 4) {
      d[0] = s[shuf[0]]; d[1] = s[shuf[1]];
      d[2] = s[shuf[2]]; d[3] = s[shuf[3]];
    }
  }

  // AVX2 → SSE transition penalty avoidance.
  _mm256_zeroupper();
}

} // namespace rfb
