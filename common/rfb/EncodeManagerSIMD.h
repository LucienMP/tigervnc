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

#ifndef RFB_ENCODEMANAGER_SIMD_H
#define RFB_ENCODEMANAGER_SIMD_H

#include <stdint.h>

namespace rfb {

// AVX2 helpers for the 32bpp rectangle-analysis hot paths in EncodeManager.
// Compiled with -mavx2; callers must runtime-guard with
// __builtin_cpu_supports("avx2").

// True iff all w*h pixels (rows of `stride` pixels) equal `colour`.
// Returns at the first mismatch.
bool avx2_checkSolid32(const uint32_t* buf, int w, int h,
                       int stride, uint32_t colour);

// Number of leading pixels equal to `colour` starting at `buf`,
// capped at `maxlen`.
int avx2_runLength32(const uint32_t* buf, int maxlen, uint32_t colour);

} // namespace rfb

#endif // RFB_ENCODEMANAGER_SIMD_H
