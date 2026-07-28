/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

// Cheap process/GPU resource readings for the periodic statistics
// report. Everything here is a plain counter read (getrusage, procfs,
// sysfs) — safe to call once per reporting interval, not per update.

#ifndef __RFB_RESOURCESTATS_H__
#define __RFB_RESOURCESTATS_H__

#include <stddef.h>

namespace core { class IntParameter; }

namespace rfb {

  // Seconds between periodic throughput reports; 0 disables them.
  // Defined once here because both the encode and decode sides use it,
  // and binaries that link both halves (encperf, the unit tests) would
  // otherwise register the same parameter name twice.
  int statsIntervalSecs();


  // CPU seconds consumed by this process (user + system, all threads).
  // Differences between two calls give CPU time over an interval, which
  // compared against wall time gives cores-worth-of-work.
  double processCpuSeconds();

  // Resident set size in bytes, or 0 if it cannot be determined.
  size_t processRssBytes();

  // Busy percentage of the first GPU that reports one (amdgpu and i915
  // expose this in sysfs), or -1 when no GPU reports it. This is
  // whole-device utilisation, not this process's share — with one
  // active session it tracks our own GPU work closely, with other GPU
  // clients running it does not.
  int gpuBusyPercent();

}

#endif
