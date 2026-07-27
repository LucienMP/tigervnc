/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// AVX-512 tier of the encode-path kernels (the AVX2 tier lives in
// EncodeManagerSIMD.h / TightEncoderSIMD.h). Compiled in a separate TU
// with -mavx512f -mavx512bw; callers must gate on
// __builtin_cpu_supports("avx512bw") at runtime. Plain-pointer
// signatures only — no vector types in this header.
//
// Availability note (from README.ai-implement.md's fleet matrix):
// server CPUs (Skylake-SP+) and AMD Zen4+ only — every Intel consumer
// part since 12th gen has AVX-512 fused off.

#ifndef __RFB_ENCODEMANAGERAVX512_H__
#define __RFB_ENCODEMANAGERAVX512_H__

#include <stdint.h>

namespace rfb {

  // 16 pixels per compare; masked loads make the tails branch-free.
  bool avx512_checkSolid32(const uint32_t* buffer, int width, int height,
                           int stride, uint32_t colourValue);

  // Length of the run of colourValue at the start of buffer (<= maxlen).
  int avx512_runLength32(const uint32_t* buffer, int maxlen,
                         uint32_t colourValue);

  // Tight mono bitmap row pack: the k-mask of a single vpcmp holds 16
  // bitmap bits — the filter output falls straight out of the compare.
  void avx512_tightMonoPackRow32(const uint32_t* buffer, int width,
                                 uint32_t bg, uint8_t* dst);

}

#endif
