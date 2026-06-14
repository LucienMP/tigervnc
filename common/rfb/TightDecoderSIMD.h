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

#ifndef RFB_TIGHTDECODER_SIMD_H
#define RFB_TIGHTDECODER_SIMD_H

#include <stdint.h>

namespace rfb {

// AVX2 implementation of TightDecoder::FilterPalette's 2-colour case for
// 32bpp output. Compiled with -mavx2; callers must runtime-guard with
// __builtin_cpu_supports("avx2").
//
// Only the 2-colour (bitmap) case is accelerated: it expands one packed bit
// per pixel via a per-byte blend, which is far faster than the scalar
// per-bit loop. The 256-colour case is left to scalar code — an AVX2 gather
// measured slower than a plain scalar palette lookup on x86.

// Expand `w` pixels from ceil(w/8) MSB-first packed index bits
// (dst[i] = palette[bit i]).
void avx2_tightPalette1_32(const uint32_t* palette, const uint8_t* src,
                           uint32_t* dst, int w);

} // namespace rfb

#endif // RFB_TIGHTDECODER_SIMD_H
