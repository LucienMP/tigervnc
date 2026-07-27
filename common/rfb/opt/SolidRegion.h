/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Single-pass solid-rectangle growth, replacing EncodeManager's
// extendSolidAreaByBlock() + extendSolidAreaByPixel() pair. The
// decision sequence is bit-identical to the old pair (verified by
// lmpMisc/solidregion_test.cxx against a frozen reference), but the
// implementation fetches the framebuffer pointer once and walks it
// directly, where the old code paid a PixelBuffer::getBuffer() virtual
// call and dispatch per probed tile/row/column — hundreds of calls per
// solid area — and re-verified the caller's already-checked seed tile.

#ifndef __RFB_OPT_SOLIDREGION_H__
#define __RFB_OPT_SOLIDREGION_H__

#include <stdint.h>

#include <core/Rect.h>

namespace rfb {

  class PixelBuffer;

  // Grow the largest solid rectangle around the seed tile at (seedX,
  // seedY) inside `rect`, given the seed tile is already known to hold
  // `colourValue` (same contract as the old code: the caller verified a
  // searchBlock-sized tile there). Returns false when the block-grown
  // area is smaller than minBlockArea (the caller skips this seed —
  // folds in the old SolidBlockMinArea bail); on true, *er is exactly
  // the rect the historical block+pixel extend pair produced.
  bool findMaxSolidRect(const core::Rect& rect, int seedX, int seedY,
                        const uint8_t* colourValue, const PixelBuffer* pb,
                        int searchBlock, int minBlockArea,
                        core::Rect* er);

}

#endif
