/* Copyright 2026 TigerVNC speedups branch
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <string.h>

#ifndef WIN32
#include <glob.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#include <core/Configuration.h>

#include <rfb/ResourceStats.h>

namespace rfb {

static core::IntParameter statsInterval("StatsInterval",
  "Log throughput statistics (rate, bandwidth, compression ratio, "
  "encode time, CPU and memory) every N seconds. 0 disables the "
  "periodic report; end-of-session summaries are unaffected.",
  0, 0, 3600);

int statsIntervalSecs()
{
  return statsInterval;
}


double processCpuSeconds()
{
#ifndef WIN32
  struct rusage ru;

  if (getrusage(RUSAGE_SELF, &ru) != 0)
    return 0.0;

  return (ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) +
         (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1000000.0;
#else
  return 0.0;
#endif
}

size_t processRssBytes()
{
#ifndef WIN32
  // statm's second field is resident pages; cheaper and more accurate
  // than ru_maxrss (which is a high-water mark, not the current value).
  FILE* f = fopen("/proc/self/statm", "r");
  if (f == nullptr)
    return 0;

  unsigned long total = 0, resident = 0;
  int n = fscanf(f, "%lu %lu", &total, &resident);
  fclose(f);

  if (n != 2)
    return 0;

  return (size_t)resident * sysconf(_SC_PAGESIZE);
#else
  return 0;
#endif
}

int gpuBusyPercent()
{
#ifndef WIN32
  // Cache the working path: the glob and the failed opens are wasted
  // work on every interval otherwise, and the answer never moves.
  static bool searched = false;
  static char path[256];

  if (!searched) {
    glob_t gl = {};
    searched = true;
    path[0] = '\0';

    glob("/sys/class/drm/card*/device/gpu_busy_percent", 0, nullptr, &gl);
    for (size_t i = 0; i < gl.gl_pathc; i++) {
      FILE* f = fopen(gl.gl_pathv[i], "r");
      if (f == nullptr)
        continue;
      fclose(f);
      strncpy(path, gl.gl_pathv[i], sizeof(path) - 1);
      path[sizeof(path) - 1] = '\0';
      break;
    }
    globfree(&gl);
  }

  if (path[0] == '\0')
    return -1;

  FILE* f = fopen(path, "r");
  if (f == nullptr)
    return -1;

  int busy = -1;
  if (fscanf(f, "%d", &busy) != 1)
    busy = -1;
  fclose(f);

  return busy;
#else
  return -1;
#endif
}

}
