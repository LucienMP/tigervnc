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

// Compiled with -msse4.1 (implies SSSE3, SSE4.1).
// Runtime-guarded by __builtin_cpu_supports("sse4.1") in PixelFormat.cxx.

#include <tmmintrin.h>   // SSSE3: _mm_shuffle_epi8
#include <smmintrin.h>   // SSE4.1: _mm_extract_epi32
#include <stdint.h>
#include <string.h>

#include <rfb/PixelFormatSIMD.h>

namespace rfb {

// ---------------------------------------------------------------------------
// Mask builders — no intrinsics, just array arithmetic
// ---------------------------------------------------------------------------

// 16-byte mask for _mm_shuffle_epi8: converts 4 packed RGB24 pixels to
// 4×32bpp with R/G/B at the specified byte offsets, alpha/X zeroed.
// mask[dst_byte] = src_byte_index  (0x80/-1 = zero-fill)
static __m128i make_rgb24_to_888x_mask(int redByte, int greenByte, int blueByte)
{
  int xByte = 6 - redByte - greenByte - blueByte;
  int8_t m[16];
  __builtin_memset(m, -1, 16); // default: zero-fill
  for (int p = 0; p < 4; p++) {
    m[p*4 + redByte]   = (int8_t)(p*3 + 0);
    m[p*4 + greenByte] = (int8_t)(p*3 + 1);
    m[p*4 + blueByte]  = (int8_t)(p*3 + 2);
    (void)xByte; // stays -1 = zero
  }
  return _mm_loadu_si128((const __m128i*)m);
}

// 16-byte mask: converts 4×32bpp pixels (R/G/B at specified offsets) to
// packed RGB24.  Output bytes 12-15 are -1 (unused; caller stores 12 bytes).
static __m128i make_888x_to_rgb24_mask(int redByte, int greenByte, int blueByte)
{
  int8_t m[16];
  __builtin_memset(m, -1, 16);
  for (int p = 0; p < 4; p++) {
    m[p*3 + 0] = (int8_t)(p*4 + redByte);
    m[p*3 + 1] = (int8_t)(p*4 + greenByte);
    m[p*3 + 2] = (int8_t)(p*4 + blueByte);
  }
  return _mm_loadu_si128((const __m128i*)m);
}

// 16-byte mask for 32bpp→32bpp intra-pixel byte shuffle (4 pixels).
// shuf[j] = source byte index for destination byte j (0-3 within each pixel).
static __m128i make_888_to_888_mask128(const uint8_t shuf[4])
{
  int8_t m[16];
  for (int p = 0; p < 4; p++)
    for (int b = 0; b < 4; b++)
      m[p*4 + b] = (int8_t)((int)shuf[b] + p*4);
  return _mm_loadu_si128((const __m128i*)m);
}

// ---------------------------------------------------------------------------
// ssse3_bufferFromRGB — RGB24 → 32bpp
// ---------------------------------------------------------------------------

void ssse3_bufferFromRGB(uint8_t* dst, const uint8_t* src,
                         int w, int dstStride, int h,
                         int redByte, int greenByte, int blueByte)
{
  const __m128i mask = make_rgb24_to_888x_mask(redByte, greenByte, blueByte);
  const int xByte    = 6 - redByte - greenByte - blueByte;
  const size_t dstRowBytes = (size_t)dstStride * 4;

  for (int y = 0; y < h; y++) {
    uint8_t*       d = dst + y * dstRowBytes;
    const uint8_t* s = src + (size_t)y * w * 3;
    int x = 0;

    // Hot path: all but the last group of 4.  Loading 16 bytes when only 12
    // are valid is safe because the next group of pixels is in the same row.
    for (; x <= w - 8; x += 4, s += 12, d += 16)
      _mm_storeu_si128((__m128i*)d,
                       _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)s), mask));

    // Last full group: copy into a scratch buffer to avoid reading past the
    // end of the src allocation.
    if (x <= w - 4) {
      uint8_t tmp[16] = {};
      __builtin_memcpy(tmp, s, 12);
      _mm_storeu_si128((__m128i*)d,
                       _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)tmp), mask));
      x += 4; s += 12; d += 16;
    }

    // Scalar tail (0-3 pixels).
    uint8_t *r = d+redByte, *g = d+greenByte, *b = d+blueByte, *xp = d+xByte;
    for (; x < w; x++, s += 3, r += 4, g += 4, b += 4, xp += 4)
      { *r = s[0]; *g = s[1]; *b = s[2]; *xp = 0; }
  }
}

// ---------------------------------------------------------------------------
// ssse3_rgbFromBuffer — 32bpp → RGB24
// ---------------------------------------------------------------------------

void ssse3_rgbFromBuffer(uint8_t* dst, const uint8_t* src,
                         int w, int srcStride, int h,
                         int redByte, int greenByte, int blueByte)
{
  const __m128i mask = make_888x_to_rgb24_mask(redByte, greenByte, blueByte);
  const size_t srcRowBytes = (size_t)srcStride * 4;

  for (int y = 0; y < h; y++) {
    const uint8_t* s = src + y * srcRowBytes;
    uint8_t*       d = dst + (size_t)y * w * 3;
    int x = 0;

    // SSSE3: 4 pixels (16 bytes in → 12 bytes out) per iteration.
    // The shuffle packs R,G,B into the low 12 bytes of the register;
    // bytes 12-15 are zero (unused).  We store with three 32-bit copies.
    for (; x <= w - 4; x += 4, s += 16, d += 12) {
      __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)s), mask);
      // _mm_extract_epi32 (SSE4.1): extracts a 32-bit lane without branches.
      uint32_t w0 = (uint32_t)_mm_extract_epi32(v, 0);
      uint32_t w1 = (uint32_t)_mm_extract_epi32(v, 1);
      uint32_t w2 = (uint32_t)_mm_extract_epi32(v, 2);
      __builtin_memcpy(d,   &w0, 4);
      __builtin_memcpy(d+4, &w1, 4);
      __builtin_memcpy(d+8, &w2, 4);
    }

    // Scalar tail.
    const uint8_t *r = s+redByte, *g = s+greenByte, *b = s+blueByte;
    for (; x < w; x++, r += 4, g += 4, b += 4, d += 3)
      { d[0] = *r; d[1] = *g; d[2] = *b; }
  }
}

// ---------------------------------------------------------------------------
// ssse3_bufferFromBuffer888 — 32bpp → 32bpp channel/endian shuffle
// ---------------------------------------------------------------------------

void ssse3_bufferFromBuffer888(uint8_t* dst, const uint8_t* src,
                               int w, int h, int dstStride, int srcStride,
                               const uint8_t shuf[4])
{
  const __m128i mask = make_888_to_888_mask128(shuf);
  const size_t dstRowBytes = (size_t)dstStride * 4;
  const size_t srcRowBytes = (size_t)srcStride * 4;

  for (int y = 0; y < h; y++) {
    uint8_t*       d = dst + y * dstRowBytes;
    const uint8_t* s = src + y * srcRowBytes;
    int x = 0;

    // SSSE3: 4 pixels (16 bytes in, 16 bytes out) per iteration.
    for (; x <= w - 4; x += 4, s += 16, d += 16)
      _mm_storeu_si128((__m128i*)d,
                       _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)s), mask));

    // Scalar tail: shuf[j] = src byte index for dst byte j.
    for (; x < w; x++, s += 4, d += 4) {
      d[0] = s[shuf[0]]; d[1] = s[shuf[1]];
      d[2] = s[shuf[2]]; d[3] = s[shuf[3]];
    }
  }
}

} // namespace rfb
