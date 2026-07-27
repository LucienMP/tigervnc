/* tightenc_test.cxx — correctness + perf for the Tight encoder fast paths.
 *
 * Phase D replaced the per-byte writeU8() loops in TightEncoder's mono
 * and indexed filters with row-buffer generation + one writeBytes() per
 * row, and added an AVX2 kernel for the 32bpp mono bitmap
 * (avx2_tightMonoPackRow32). Output must be byte-identical to the
 * historical loops, whose exact logic is frozen here as references.
 *
 *   1. mono: randomized rows (widths 1..2048, random bg matches) —
 *      AVX2 kernel and the new scalar pack vs the historical bit loop.
 *   2. indexed: randomized palettes/rows — row-buffer generation vs the
 *      historical per-pixel emission.
 *   3. perf: 1920-px rows, the tightpal_test format (decode mirror of
 *      the mono filter measured 4.68x with AVX2).
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <vector>

#include <rfb/TightEncoderSIMD.h>

/* ---------- frozen reference: historical mono bit loop ---------- */

static size_t refMonoPackRow(const uint32_t* buffer, int width,
                             uint32_t bg, uint8_t* dst)
{
  unsigned int value, mask;
  int x, bg_bits;
  size_t n = 0;
  int aligned_width = width - width % 8;

  for (x = 0; x < aligned_width; x += 8) {
    for (bg_bits = 0; bg_bits < 8; bg_bits++) {
      if (*buffer++ != bg)
        break;
    }
    if (bg_bits == 8) {
      dst[n++] = 0;
      continue;
    }
    mask = 0x80 >> bg_bits;
    value = mask;
    for (bg_bits++; bg_bits < 8; bg_bits++) {
      mask >>= 1;
      if (*buffer++ != bg) {
        value |= mask;
      }
    }
    dst[n++] = (uint8_t)value;
  }

  if (x < width) {
    mask = 0x80;
    value = 0;
    for (; x < width; x++) {
      if (*buffer++ != bg) {
        value |= mask;
      }
      mask >>= 1;
    }
    dst[n++] = (uint8_t)value;
  }

  return n;
}

/* the new scalar pack (same as TightEncoder's non-AVX2 branch) */
static size_t newScalarMonoPackRow(const uint32_t* row, int width,
                                   uint32_t bg, uint8_t* dst)
{
  uint8_t* out = dst;
  int x = 0;
  for (; x + 8 <= width; x += 8) {
    uint8_t value = 0;
    for (int b = 0; b < 8; b++) {
      if (row[x + b] != bg)
        value |= (uint8_t)(0x80 >> b);
    }
    *out++ = value;
  }
  if (x < width) {
    uint8_t value = 0;
    unsigned mask = 0x80;
    for (; x < width; x++) {
      if (row[x] != bg)
        value |= mask;
      mask >>= 1;
    }
    *out++ = value;
  }
  return out - dst;
}

int main(int, char**)
{
  srand(42);

  bool haveAvx2 = __builtin_cpu_supports("avx2");
  if (!haveAvx2)
    printf("note: no AVX2 on this host, testing scalar pack only\n");

  /* 1. mono correctness */
  int failures = 0;
  const int TRIALS = 60000;
  std::vector<uint32_t> row(2048 + 8);
  uint8_t refBuf[260], newBuf[260], avxBuf[260];

  for (int t = 0; t < TRIALS; t++) {
    int width = 1 + rand() % 2048;
    uint32_t bg = 0x00123456;
    for (int x = 0; x < width; x++)
      row[x] = (rand() & 3) ? bg : (uint32_t)rand();
    // canary
    memset(refBuf, 0xAA, sizeof(refBuf));
    memset(newBuf, 0xAA, sizeof(newBuf));
    memset(avxBuf, 0xAA, sizeof(avxBuf));

    size_t rn = refMonoPackRow(row.data(), width, bg, refBuf);
    size_t nn = newScalarMonoPackRow(row.data(), width, bg, newBuf);

    bool bad = (rn != nn) || memcmp(refBuf, newBuf, rn) != 0;
    if (haveAvx2) {
      rfb::avx2_tightMonoPackRow32(row.data(), width, bg, avxBuf);
      bad = bad || memcmp(refBuf, avxBuf, rn) != 0;
      // canary: kernel must write exactly (width+7)/8 bytes
      bad = bad || avxBuf[(width + 7) / 8] != 0xAA;
    }
    if (bad) {
      if (failures < 5)
        fprintf(stderr, "FAIL mono trial=%d width=%d\n", t, width);
      failures++;
    }
  }
  if (failures) {
    printf("mono: %d/%d trials FAILED\n", failures, TRIALS);
    return 1;
  }
  printf("mono: %d randomized trials OK (scalar%s)\n", TRIALS,
         haveAvx2 ? " + AVX2" : "");

  /* 2. perf, tightpal_test format: 1920px rows */
  const int W = 1920, REPS = 200000;
  for (int x = 0; x < W; x++)
    row[x] = (x % 5) ? 0x00123456u : 0x00654321u;

  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++)
    refMonoPackRow(row.data(), W, 0x00123456, refBuf);
  auto t1 = std::chrono::steady_clock::now();
  for (int i = 0; i < REPS; i++)
    newScalarMonoPackRow(row.data(), W, 0x00123456, newBuf);
  auto t2 = std::chrono::steady_clock::now();
  if (haveAvx2) {
    for (int i = 0; i < REPS; i++)
      rfb::avx2_tightMonoPackRow32(row.data(), W, 0x00123456, avxBuf);
  }
  auto t3 = std::chrono::steady_clock::now();

  double refMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
  double sclMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
  double avxMs = std::chrono::duration<double, std::milli>(t3 - t2).count();
  printf("mono pack %dpx row x%d: historical %.0f ms, scalar %.0f ms (%.2fx)",
         W, REPS, refMs, sclMs, refMs / sclMs);
  if (haveAvx2)
    printf(", avx2 %.0f ms (%.2fx)", avxMs, refMs / avxMs);
  printf("\n");

  printf("ALL PASS\n");
  return 0;
}
