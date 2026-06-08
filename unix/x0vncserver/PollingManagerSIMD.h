#ifndef __POLLINGMANAGERSIMD_H__
#define __POLLINGMANAGERSIMD_H__

// AVX2-accelerated dirty-tile detection for PollingManager::checkRow().
// Only called after runtime CPU capability check.
//
// pm_avx2_check_tiles_32bpp:
//   Scans `nTiles` consecutive 128-byte tiles (32 pixels × 4 bytes/pixel).
//   Sets changeFlags[i] = true for each tile where any pixel differs.
//   changeFlags must have at least nTiles elements; existing true entries
//   are preserved (OR semantics, matching the original code).
void pm_avx2_check_tiles_32bpp(const char *old_row, const char *new_row,
                                bool *changeFlags, int nTiles);

#endif
