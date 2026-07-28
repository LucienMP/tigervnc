/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Startup capability report: what acceleration this build and this
// machine can actually use, and — more importantly — why anything is
// unavailable. Every "not available" line carries a reason, because the
// failure modes are otherwise indistinguishable from each other:
// a missing library, a CPU without the instruction set, a GPU without
// the codec, a driver built without patent-encumbered codecs, and a
// device node the server user cannot open all produce the same silent
// fallback.

#ifndef __RFB_CAPABILITYREPORT_H__
#define __RFB_CAPABILITYREPORT_H__

namespace rfb {

  enum CapabilityRole {
    capabilityServer,   // encode side
    capabilityClient,   // decode side
  };

  // Log the report. Safe to call more than once; only the first call
  // per process emits anything.
  void logCapabilities(CapabilityRole role);

}

#endif
