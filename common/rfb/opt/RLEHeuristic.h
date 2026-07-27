/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef __RFB_OPT_RLEHEURISTIC_H__
#define __RFB_OPT_RLEHEURISTIC_H__

namespace rfb {

  // Real cost-based replacement for EncodeManager's historical
  //
  //     useRLE = info.rleRuns <= (rect.area() * 2);
  //
  // which was unconditionally true: rleRuns counts colour *transitions*
  // and is bounded by area-1, so the non-RLE encoder types
  // (encoderBitmap / encoderIndexed) were unreachable dead code.
  //
  // rleRuns is a transition count, so the true number of runs is
  // rleRuns + 1 and the average run length is area / (rleRuns + 1).
  // Prefer RLE only once runs are long enough to pay for their own
  // overhead: average run length > 1.5, i.e. area > trueRuns * 3/2.
  //
  // Note on impact: with the stock encoder set, Tight and ZRLE map the
  // RLE and non-RLE types to the same encoder, so for those clients
  // this only fixes the stats bucketing; the choice is materially
  // different for RRE/Hextile-preferring clients (high-transition
  // 2-colour content now routes to Raw instead of RRE, per the type
  // system's intent).
  inline bool shouldUseRLE(int rleRuns, int area)
  {
    int trueRuns = rleRuns + 1;
    return area > trueRuns * 3 / 2;
  }

}

#endif
