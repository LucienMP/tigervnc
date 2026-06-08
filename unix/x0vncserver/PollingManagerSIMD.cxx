// PollingManagerSIMD.cxx — AVX2 dirty-tile comparison for PollingManager
//
// This file is compiled with -mavx2 -O3 (see CMakeLists.txt).
// PollingManager.cxx calls pm_avx2_check_tiles_32bpp() only after
// confirming AVX2 support via __builtin_cpu_supports("avx2") at runtime.

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <immintrin.h>
#include "PollingManagerSIMD.h"

// Compare `nTiles` tiles of 128 bytes each (32 pixels × 4 bytes/pixel).
// For each tile, set changeFlags[tile] = true if any of the 128 bytes differ.
// Preserves existing true entries (OR with current value).
void pm_avx2_check_tiles_32bpp(const char *old_row, const char *new_row,
                                bool *changeFlags, int nTiles)
{
    // Each tile: 4 × 32-byte AVX2 loads.
    // XOR old vs new, OR all 4 results together.
    // _mm256_testz_si256(acc, acc) returns 1 iff all bits are zero (no change).
    for (int tile = 0; tile < nTiles; tile++) {
        const __m256i *po = (const __m256i *)(old_row + tile * 128);
        const __m256i *pn = (const __m256i *)(new_row + tile * 128);

        __m256i d0 = _mm256_xor_si256(_mm256_loadu_si256(po),     _mm256_loadu_si256(pn));
        __m256i d1 = _mm256_xor_si256(_mm256_loadu_si256(po + 1), _mm256_loadu_si256(pn + 1));
        __m256i d2 = _mm256_xor_si256(_mm256_loadu_si256(po + 2), _mm256_loadu_si256(pn + 2));
        __m256i d3 = _mm256_xor_si256(_mm256_loadu_si256(po + 3), _mm256_loadu_si256(pn + 3));

        __m256i any = _mm256_or_si256(_mm256_or_si256(d0, d1), _mm256_or_si256(d2, d3));

        if (!_mm256_testz_si256(any, any))
            changeFlags[tile] = true;
    }
    _mm256_zeroupper();
}
