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

#ifndef RFB_PIXELFORMAT_SIMD_H
#define RFB_PIXELFORMAT_SIMD_H

#include <stdint.h>

namespace rfb {

// SSSE3: packed RGB24 → 32bpp, reordering channels.
// redByte/greenByte/blueByte: byte offsets of R/G/B within each 4-byte dst pixel.
// dstStride: pixels per row in dst (may be > w for padding).
// src has no padding (packed RGB24, w*3 bytes per row).
void ssse3_bufferFromRGB(uint8_t* dst, const uint8_t* src,
                         int w, int dstStride, int h,
                         int redByte, int greenByte, int blueByte);

// SSSE3: 32bpp → packed RGB24, reordering channels.
// srcStride: pixels per row in src.
// dst has no padding (packed RGB24, w*3 bytes per row).
void ssse3_rgbFromBuffer(uint8_t* dst, const uint8_t* src,
                         int w, int srcStride, int h,
                         int redByte, int greenByte, int blueByte);

// SSSE3: 32bpp → 32bpp intra-pixel byte shuffle (888→888 channel/endian swap).
// shuf[j]: source byte index for destination byte j (0-3, same for every pixel).
void ssse3_bufferFromBuffer888(uint8_t* dst, const uint8_t* src,
                               int w, int h, int dstStride, int srcStride,
                               const uint8_t shuf[4]);

// AVX2: same as ssse3_bufferFromBuffer888 but processes 8 pixels per iteration.
void avx2_bufferFromBuffer888(uint8_t* dst, const uint8_t* src,
                              int w, int h, int dstStride, int srcStride,
                              const uint8_t shuf[4]);

} // namespace rfb

#endif // RFB_PIXELFORMAT_SIMD_H
