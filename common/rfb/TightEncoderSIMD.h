/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// AVX2 helpers for the Tight *encoder* (the decoder mirror lives in
// TightDecoderSIMD.h). Compiled in a separate TU with -mavx2; callers
// must gate on __builtin_cpu_supports("avx2") at runtime. Plain-pointer
// signatures only — no vector types may appear in this header.

#ifndef __RFB_TIGHTENCODERSIMD_H__
#define __RFB_TIGHTENCODERSIMD_H__

#include <stdint.h>

namespace rfb {

  // Pack one row of 32bpp pixels into the Tight mono (2-colour) filter
  // bitmap: MSB-first, bit set = pixel differs from bg. Writes
  // (width+7)/8 bytes to dst. Byte-identical to the scalar loop in
  // TightEncoder::writeMonoRect.
  void avx2_tightMonoPackRow32(const uint32_t* buffer, int width,
                               uint32_t bg, uint8_t* dst);

}

#endif
