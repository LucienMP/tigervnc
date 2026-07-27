# Phase implementation results

Running log of the phase-per-branch implementation of `README.ai-implement.md`.
Branch chain: `speedups-rebased` → `PhaseA` → `PhaseB` → … → `PhaseF`; each
branch contains all previous phases. Machine: Ryzen 5 PRO 2400G (4C/8T),
Fedora 44, system zlib-ng 1.3.1, libjpeg-turbo 3.1.3.

Baseline (branch `speedups-rebased`, commit `d3b99099`):

| Metric | Value |
| --- | --- |
| encperf `CPU time (encoding)`, capture-normal.rfb (1280×1024) | 21.9 ms ±3% |
| encperf Ratio / Encoded bytes | 215.458 / 239,726 |
| encperf with `-EncodeThreads 4` | identical bytes — **parallel path provably inert for Tight** |
| goTestAll.sh | 10 passed / 0 failed / 1 skipped |

---

## Phase A — parallel Tight encoding · state: **COMPLETE**

### What was built

1. **`TightEncoder` fixed-stream mode** — `setStreamId(int)` binds an encoder
   instance to one wire stream for all three zlib-using rect types
   (full-colour / mono / indexed); `-1` keeps the legacy per-filter streams
   0/1/2. (`TightEncoder.h`, `TightEncoder.cxx` — the three `streamId` sites.)
2. **Stream ownership wiring** — when `nThreads > 1` the EncodeManager
   constructor binds the primary Tight encoder to stream 0 and worker *i* to
   stream *i*+1 (workers 0–2 only — Tight has 4 streams). Serial and parallel
   updates then mix freely on one connection: the serial path only ever uses
   the primary set, so no two deflate contexts ever feed the same client-side
   inflate stream.
3. **Gate change** — `writeRects()` now forces serial only for ZRLE (its wire
   format has no stream IDs or reset flags — permanently serial). Tight goes
   parallel. New min-work gate: below 2 sub-rects per *effective* thread the
   update stays serial (effective = min(nThreads, 4) when Tight is active —
   found and fixed a bug where the raw thread count starved mid-size updates
   into serial at high `EncodeThreads`).
4. **Persistent thread pool** — replaces per-update `std::thread`
   spawn+join: workers sleep on a condition variable, wake per generation,
   drain a shared atomic claim counter, and report completion. Result/output
   buffers (`MemOutStream`s) are grow-only members reused across updates.
   The claim scheme's ordering invariant (monotone indices per worker +
   in-order commit ⇒ each Tight stream's bytes hit the wire in compression
   order) is documented in `workerRun()` as load-bearing.

### New test: `lmpMisc/roundtrip_test.cxx`

Closes the gap that nothing validated EncodeManager's output (encperf writes
to a discarding stream). Encodes 9 synthetic updates (gradient / solid /
mono text / scattered palette / full palette / noise / mixed quadrants)
through the real `EncodeManager`+`SConnection` into a byte log, decodes it
with the real `CConnection`+`DecodeManager` (threaded Tight decode), and
compares a per-update FNV-1a hash of the decoded framebuffer against the
source. Crosses the serial/parallel gate both ways, changes compress level
mid-run, runs at threads 1/4/8 (8 exercises the >4-streams participation
cap) and in lossless + JPEG modes. Registered in `goSimdTest.sh` and
`goTestAll.sh` suite 1.

### Measured results

roundtrip_test, lossless full-screen-update scenario (1024×768, wall time,
includes source-fill + hash overhead — the encoder-only speedup is higher):

| Config | Wall time | Bytes |
| --- | --- | --- |
| threads=1 | 97.0 ms | 1,530,054 |
| threads=4 | **58.1 ms (1.67×)** | 1,530,171 (**+0.01%**) |
| threads=8 (capped to 4 streams) | 58.8 ms | 1,529,787 |

encperf, capture-normal.rfb (small-update interactive workload — the
min-work gate correctly keeps most of it serial; "CPU time" here is total
process CPU, so it measures overhead and ratio, not wall speedup):

| Config | CPU (encoding) | Ratio |
| --- | --- | --- |
| EncodeThreads=1 | 22.2 ms ±3% | 215.458 |
| EncodeThreads=2 | 22.9 ms ±7% | 215.336 |
| EncodeThreads=4 | 24.2 ms ±4% | 214.542 (**−0.4%**) |

Acceptance: ratio regression −0.4% ≪ 5% limit ✓; wall scaling 1.67× @4T on
parallel-eligible content ✓ (vs the 2.33× the stateless encoders measured —
the remaining gap is the capped stream count and Amdahl on the serial
commit); serial path unregressed ✓.

`goTestAll.sh`: **11 passed / 0 failed / 1 skipped** (the +1 is
roundtrip_test itself). All 269 unit tests pass. Live end-to-end server
bring-up + RFB handshake pass.

### Discoveries

- encperf's `CPU time (encoding)` is process CPU, not wall clock — it cannot
  show multi-thread wall gains. Wall-clock scaling evidence lives in
  roundtrip_test; a wall-time column in encperf would be a worthwhile
  follow-up.
- Test-harness trap: with depth-24 pixel formats the top byte of 32bpp
  pixels is never transmitted — synthetic content generators must keep it
  zero or hash comparison fails spuriously.
- The min-work gate must be computed from *effective* parallelism (stream
  cap included), not configured thread count (fixed in this phase).

---

## Phase B — Region/pixman churn · state: **COMPLETE**

### What was built

1. **`core::Region` stores its pixman region by value** — removes one heap
   allocation + free from every Region temporary, and the update pipeline
   creates hundreds to thousands per frame. pixman's non-const API is
   bridged with a private `pix()` accessor. (`common/core/Region.{h,cxx}`;
   `pixman.h` moves into the public header — its include dirs were already
   PUBLIC on the core CMake target.)
2. **Bulk constructor** `Region(const Rect*, size_t)` /
   `Region(const std::vector<Rect>&)` backed by `pixman_region_init_rects`
   (one validated merge instead of N incremental unions).
3. **Call sites converted:**
   - `ComparingUpdateTracker`: `compareRect()` now collects changed blocks
     into a plain rect vector; `compare()` merges them in one bulk Region
     (was: one heap temporary + pixman union per changed 64px block —
     ~510 on a full-screen 1080p change).
   - `vncExtInit.cc` (`vncAddChanged`/`vncAddCopied`, Xvnc): one bulk
     region per drawing op instead of one temporary + union per box.
   - `EncodeManager::startRect`/`commitSubRect`: the 2-3 region ops per
     sub-rect (lossyRegion/pendingRefreshRegion) become per-update rect
     batches applied by a new `flushRegionBatches()` in 3 bulk ops per
     update (sub-rects are disjoint, so batch order is irrelevant).

### New test: `lmpMisc/region_test.cxx`

20,000 randomized correctness trials (bulk ctor must equal loop-union
exactly, overlapping/adjacent rects included) + timing. Registered in
`goSimdTest.sh` + `goTestAll.sh`.

### Measured results (before = PhaseA build, after = PhaseB)

| Metric | Before | After | Δ |
| --- | --- | --- | --- |
| `Region(Rect)` temporary construct+destroy | 19.5 ns | 7.8 ns | **2.5×** |
| Merge 510 blocks (full-screen 1080p compare) | 0.036 ms (loop) | 0.008 ms (bulk) | **4.5×** |
| encperf CPU (encoding), EncodeThreads=1 | 22.2 ms | 20.5 ms | **−7.7%** |
| encperf Ratio | 215.458 | 215.458 | unchanged |

`goTestAll.sh`: **12 passed / 0 failed / 1 skipped** (+region_test);
269/269 unit tests; E2E passes against the rebuilt Xvnc (bulk
`vncAddChanged`). roundtrip_test still byte-exact — the batched
lossy/refresh bookkeeping changes no wire bytes.

### Discoveries

- The dominant win is at the *call sites*, not inside pixman: the bulk
  constructor is 4.5× the loop, but removing the per-subrect region ops
  entirely (batching) is what moved encperf.
- The Xvnc DDX build copies `hw/vnc` sources into the xserver tree at
  setup — editing the repo requires re-syncing the file before the
  incremental make (`goCompile.sh` handles it on full runs).

## Phase C — opt/ SolidRegion + RLEHeuristic · state: not started

## Phase D — Tight encode SIMD + JPEG hoisting · state: not started

## Phase E — H.264 conversion collapse + VAAPI · state: not started

## Phase F — event-driven latency · state: not started
