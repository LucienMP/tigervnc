/* rleheuristic_test.cxx — boundary tests for opt/RLEHeuristic.h.
 *
 * shouldUseRLE(rleRuns, area): rleRuns counts colour transitions
 * (0 <= rleRuns <= area-1); true runs = rleRuns + 1; RLE is worth it
 * when average run length exceeds 1.5 (area > trueRuns * 3/2).
 *
 * Also documents the property the old code violated: the historical
 * check `rleRuns <= area*2` is true for every legal input.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>

#include <rfb/opt/RLEHeuristic.h>

using rfb::shouldUseRLE;

static int failures = 0;

static void expect(bool got, bool want, const char* what)
{
  if (got != want) {
    fprintf(stderr, "FAIL %s: got %d want %d\n", what, got, want);
    failures++;
  }
}

int main(int, char**)
{
  // All-unique colours: every pixel a transition -> runs == area,
  // average run length 1.0 -> non-RLE.
  expect(shouldUseRLE(65535, 65536), false, "all-unique 256x256");
  expect(shouldUseRLE(99, 100), false, "all-unique 10x10");

  // One solid run -> definitely RLE.
  expect(shouldUseRLE(0, 65536), true, "single run");

  // Long runs: 16 px average -> RLE.
  expect(shouldUseRLE(4095, 65536), true, "avg 16px runs");

  // Exact threshold: area > trueRuns*3/2.
  // trueRuns = 100 -> threshold 150: area 150 -> false, 151 -> true.
  expect(shouldUseRLE(99, 150), false, "avg 1.5 exactly");
  expect(shouldUseRLE(99, 151), true, "avg just over 1.5");

  // Average run length 2.0 -> RLE.
  expect(shouldUseRLE(49, 100), true, "avg 2px runs");

  // The historical dead check: `rleRuns <= area*2` over every legal
  // (area, rleRuns) pair in a sweep — always true, i.e. never selected
  // the non-RLE encoders.
  for (int area = 1; area <= 4096; area++) {
    for (int runs = 0; runs < area; runs += (area / 7) + 1) {
      if (!(runs <= area * 2)) {
        fprintf(stderr, "FAIL: historical check false at area=%d runs=%d\n",
                area, runs);
        failures++;
      }
    }
  }

  // Sanity over legal range: result must equal the arithmetic spec.
  srand(42);
  for (int i = 0; i < 100000; i++) {
    int area = 1 + rand() % 65536;
    int runs = rand() % area;
    bool want = (double)area / (runs + 1) > 1.5;
    // Integer arithmetic rounds the threshold down, so equality at the
    // boundary differs from the float comparison only when area is
    // exactly divisible; accept the integer spec as authoritative.
    bool got = shouldUseRLE(runs, area);
    bool intWant = area > (runs + 1) * 3 / 2;
    if (got != intWant) {
      fprintf(stderr, "FAIL sweep area=%d runs=%d\n", area, runs);
      failures++;
      break;
    }
    (void)want;
  }

  if (failures) {
    printf("%d FAILURES\n", failures);
    return 1;
  }
  printf("ALL PASS\n");
  return 0;
}
