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
// Runtime-guarded by __builtin_cpu_supports("avx2") in EncodeManager.cxx.
//
// These accelerate EncodeManager's per-pixel 32bpp analysis loops, which run
// over every changed pixel of every framebuffer update:
//   - checkSolidTile(): is an entire tile one colour?
//   - analyseRect():    palette / RLE-run scan for encoder selection.
// Both reduce to "compare 32-bit pixels against a reference colour", which
// vectorises cleanly: _mm256_cmpeq_epi32 over 8 pixels, then movemask to find
// the first mismatch (4 mask bits per pixel, since each lane is all-or-nothing).

#include <immintrin.h>   // AVX2 + SSSE3 + SSE4.1
#include <stdint.h>

#include <rfb/EncodeManagerSIMD.h>

namespace rfb {

bool avx2_checkSolid32(const uint32_t* buf, int w, int h,
                       int stride, uint32_t colour)
{
  const __m256i v = _mm256_set1_epi32((int)colour);

  for (int y = 0; y < h; y++) {
    const uint32_t* p = buf + (size_t)y * stride;
    int x = 0;

    for (; x <= w - 8; x += 8, p += 8) {
      __m256i d = _mm256_loadu_si256((const __m256i*)p);
      __m256i eq = _mm256_cmpeq_epi32(d, v);
      if ((unsigned)_mm256_movemask_epi8(eq) != 0xFFFFFFFFu) {
        _mm256_zeroupper();
        return false;
      }
    }
    for (; x < w; x++, p++) {
      if (*p != colour) {
        _mm256_zeroupper();
        return false;
      }
    }
  }

  _mm256_zeroupper();
  return true;
}

int avx2_runLength32(const uint32_t* buf, int maxlen, uint32_t colour)
{
  const __m256i v = _mm256_set1_epi32((int)colour);
  int i = 0;

  for (; i <= maxlen - 8; i += 8, buf += 8) {
    __m256i d = _mm256_loadu_si256((const __m256i*)buf);
    unsigned m = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi32(d, v));
    if (m != 0xFFFFFFFFu) {
      // Each 32-bit lane contributes 4 identical mask bits, so the first
      // zero bit of ~m sits at (first differing lane) * 4.
      _mm256_zeroupper();
      return i + (__builtin_ctz(~m) >> 2);
    }
  }

  for (; i < maxlen; i++, buf++) {
    if (*buf != colour)
      break;
  }

  _mm256_zeroupper();
  return i;
}

} // namespace rfb
