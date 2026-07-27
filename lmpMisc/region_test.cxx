/* region_test.cxx — correctness + perf for core::Region Phase B changes.
 *
 * Phase B stores the pixman region by value (no heap allocation per
 * Region) and adds a bulk rect-set constructor backed by
 * pixman_region_init_rects. This harness:
 *
 *   1. proves the bulk constructor produces exactly the same region as
 *      the old pattern (a loop of assign_union over one-rect regions)
 *      across randomized rect sets, including overlapping and adjacent
 *      rects;
 *   2. times the two patterns at the ComparingUpdateTracker scale
 *      (~510 blocks = a full-screen 1920x1080 change at 64px blocks);
 *   3. times plain Region temporary construction, the cost the by-value
 *      storage change targets.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>

#include <chrono>
#include <vector>

#include <core/Region.h>

using core::Rect;
using core::Region;

static Rect randomRect(int maxW, int maxH)
{
  int x = rand() % maxW;
  int y = rand() % maxH;
  int w = 1 + rand() % 200;
  int h = 1 + rand() % 200;
  return {x, y, x + w, y + h};
}

int main(int, char**)
{
  srand(42);

  /* 1. correctness: bulk ctor == loop union */
  int failures = 0;
  const int TRIALS = 20000;
  for (int t = 0; t < TRIALS; t++) {
    size_t n = 1 + rand() % 40;
    std::vector<Rect> rects;
    rects.reserve(n);
    for (size_t i = 0; i < n; i++)
      rects.push_back(randomRect(2000, 2000));

    Region bulk(rects);

    Region loop;
    for (const Rect& r : rects)
      loop.assign_union(r);

    if (bulk != loop) {
      if (failures < 5)
        fprintf(stderr, "FAIL trial=%d n=%zu: bulk != loop\n", t, n);
      failures++;
    }
  }
  if (failures) {
    printf("%d/%d correctness trials FAILED\n", failures, TRIALS);
    return 1;
  }
  printf("correctness: %d randomized trials OK\n", TRIALS);

  /* 2. perf: full-screen block merge (510 rects, 64px grid like
   *    ComparingUpdateTracker on 1920x1080) */
  std::vector<Rect> blocks;
  for (int y = 0; y < 1080; y += 64)
    for (int x = 0; x < 1920; x += 64)
      blocks.push_back({x, y, std::min(x + 64, 1920), std::min(y + 64, 1080)});

  const int REPS = 2000;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++) {
    Region loop;
    for (const Rect& r : blocks)
      loop.assign_union(r);
  }
  auto t1 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++)
    Region bulk(blocks);
  auto t2 = std::chrono::steady_clock::now();

  double loopMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / REPS;
  double bulkMs = std::chrono::duration<double, std::milli>(t2 - t1).count() / REPS;
  printf("merge %zu blocks: loop-union %.3f ms, bulk %.3f ms (%.1fx)\n",
         blocks.size(), loopMs, bulkMs, loopMs / bulkMs);

  /* 3. perf: temporary construction (the by-value win) */
  const int TEMPS = 2000000;
  volatile int sink = 0;
  auto t3 = std::chrono::steady_clock::now();
  for (int i = 0; i < TEMPS; i++) {
    Region r(Rect(i & 1023, i & 511, (i & 1023) + 64, (i & 511) + 64));
    sink += r.numRects();
  }
  auto t4 = std::chrono::steady_clock::now();
  double perTemp = std::chrono::duration<double, std::nano>(t4 - t3).count() / TEMPS;
  printf("Region(Rect) temporary: %.1f ns each (%d iterations)\n",
         perTemp, TEMPS);

  printf("ALL PASS\n");
  return 0;
}
