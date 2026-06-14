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

// Compiled with -mavx2.  Runtime-guarded by __builtin_cpu_supports("avx2")
// in TightDecoder::FilterPalette.
//
// Tight's 2-colour palette filter turns one packed index bit per pixel back
// into true-colour. For 32bpp output we test all 8 bits of a byte at once and
// blend between the two palette colours, replacing the scalar per-bit loop.
// (The 256-colour case stays scalar: an AVX2 gather measured slower there.)

#include <immintrin.h>   // AVX2
#include <stdint.h>

#include <rfb/TightDecoderSIMD.h>

namespace rfb {

void avx2_tightPalette1_32(const uint32_t* palette, const uint8_t* src,
                           uint32_t* dst, int w)
{
  // Lane j tests bit (7-j), so the leftmost pixel uses the most significant
  // bit, matching the wire format.
  const __m256i bitsel = _mm256_setr_epi32(0x80, 0x40, 0x20, 0x10,
                                           0x08, 0x04, 0x02, 0x01);
  const __m256i pal0 = _mm256_set1_epi32((int)palette[0]);
  const __m256i pal1 = _mm256_set1_epi32((int)palette[1]);

  int x = 0;
  for (; x + 8 <= w; x += 8, src++) {
    __m256i b = _mm256_set1_epi32((int)(uint32_t)*src);
    // mask lane = 0xFFFFFFFF where the corresponding bit is set, else 0.
    __m256i m = _mm256_cmpeq_epi32(_mm256_and_si256(b, bitsel), bitsel);
    __m256i v = _mm256_blendv_epi8(pal0, pal1, m);  // palette[1] where bit set
    _mm256_storeu_si256((__m256i*)(dst + x), v);
  }

  // Tail: remaining <8 pixels from one partial byte, MSB first.
  if (x < w) {
    uint8_t bits = *src;
    for (int b = 7; x < w; x++, b--)
      dst[x] = palette[(bits >> b) & 1];
  }

  _mm256_zeroupper();
}

} // namespace rfb
