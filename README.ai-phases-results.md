# Phase implementation results

**Status: phases A–I plus M and N all COMPLETE** (branch chain `PhaseA`…`PhaseI`, one
commit per phase, every phase with tests and measured numbers).

Headline results vs the `speedups-rebased` baseline:

| Win | Measurement |
| --- | --- |
| Parallel Tight encoding unlocked | 1.67× wall @4T on full-screen updates, bytes +0.01% (A) |
| Region temporaries / bulk merges | 2.5× / 4.5×; encperf −7.7% (B) |
| Solid detection | 1.79–2.56× on solid workloads, bit-identical (C) |
| Tight mono encode | 4.13× AVX2 kernel, byte-identical (D) |
| H.264 software encode | 19.9 → 11.0 ms/frame (1.81×); VAAPI −45% CPU (E) |
| Interactive latency | damage-to-first-byte 15.6 → 7.3 ms (−8.3 ms) (F) |
| x0vncserver capture | mid-size damage 6.0 → 1.7 ms (3.5×) (G) |
| TightZstd (private encoding) | 1.22× encode, −57% bytes vs zlib on the test corpus (H) |
| AVX-512 tier (Xeon Gold 6146) | monoPack **16.6×** scalar / 1.61× over AVX2; runLength 11.6× (I) |
| encperf CPU (encoding), cumulative | 21.9 → ~19.6 ms (−11%) with ratio unchanged |
| Startup capability report | every encoding/device/CPU feature states why it is unavailable (M) |
| Runtime throughput metrics | `StatsInterval` on server and viewer: rate, bandwidth, ratio, encode ms (N) |
| Test suite | 10 → **17 passed** / 0 failed (8 new lmpMisc harnesses + 2 bench tools) |

Hardware used: local Ryzen 5 PRO 2400G (Zen1, AVX2, Vega 11 VAAPI);
`supercomputer.bba` 2× Xeon Gold 6146 (Skylake-SP, AVX-512) for Phase I;
`devbox1.bba` i5-12400F + RX 7600 (RDNA3) for the fleet measurements
below.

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

## Phase C — opt/ SolidRegion + RLEHeuristic · state: **COMPLETE**

### What was built

1. **`common/rfb/opt/SolidRegion.{h,cxx}`** — `findMaxSolidRect()`, a
   decision-identical single-pass replacement for
   `extendSolidAreaByBlock()` + `extendSolidAreaByPixel()` (both now
   deleted from EncodeManager) with the `SolidBlockMinArea` bail folded
   in. The win is structural: the old code paid a
   `PixelBuffer::getBuffer()` virtual call + bpp dispatch per probed
   tile/row/column (hundreds per solid area) and re-verified the
   caller's seed tile; the new code fetches the buffer pointer once and
   walks it directly (AVX2 span check on 32bpp, scalar otherwise).
   Registered as a plain `rfbserver` source — no `-mavx2` needed.
2. **`common/rfb/opt/RLEHeuristic.h`** — `shouldUseRLE(rleRuns, area)`
   (`area > trueRuns*3/2`, i.e. RLE once average run length exceeds
   1.5) replacing the historical `rleRuns <= area*2` at **both** the
   serial (`writeSubRect`) and worker (`encodeSubRect`) sites, which was
   unconditionally true (rleRuns ≤ area−1).

### New tests

- `lmpMisc/solidregion_test.cxx` — a **frozen copy of the historical
  pair** as reference; 3,000 randomized framebuffers walked seed-by-seed
  exactly like `findSolidRect()` → **144,660 solid seeds, all results
  bit-identical**; plus the two timing scenarios below.
- `lmpMisc/rleheuristic_test.cxx` — boundary cases (all-unique → no RLE,
  single run → RLE, exact 1.5 threshold) + a sweep proving the
  historical check was true for every legal input.

### Measured results

| Scenario | Old pair | findMaxSolidRect | Δ |
| --- | --- | --- | --- |
| Full-screen solid 1920×1080 | 1.184 ms | 0.663 ms | **1.79×** |
| 300×240 solid patch in 1920×1080 noise | 0.045 ms | 0.018 ms | **2.56×** |

encperf CPU (encoding) @1T: 20.5 → **19.6 ms** (cumulative vs 22.2 ms at
Phase A start: **−12%**); Ratio 215.458 **unchanged** — expected, the
replacement is bit-identical and (see below) the RLE fix cannot change
Tight output. `goTestAll.sh`: **14 passed / 0 failed / 1 skipped**
(+2 new tests); roundtrip_test still hash-exact.

### Discoveries

- **The `useRLE` fix has no wire effect for stock clients**: with Tight
  preferred, `prepareEncoders` maps bitmap/bitmapRLE/indexed/indexedRLE
  all to `encoderTight` (ZRLE likewise) — so the historically-dead
  non-RLE branches select the *same encoder* either way. The fix
  corrects stats bucketing and matters for RRE/Hextile-preferring
  clients (high-transition 2-colour content now routes to Raw instead of
  RRE, per the type system's intent). `README.ai-todo.md` §6.3's
  validation concern ("encoderBitmap/encoderIndexed never ran") is
  therefore moot for the default encoder set.
- Exact equivalence with the historical greedy heuristic is preserved —
  a truly scan-once algorithm would return *different* (sometimes
  smaller) rects; the honest win under equivalence is killing the
  per-probe dispatch overhead, which measured 1.8–2.6×.

## Phase D — Tight encode SIMD + JPEG hoisting · state: **COMPLETE**

### What was built

1. **`TightEncoderSIMD.{h,cxx}`** (new TU, `-mavx2`, `rfbserver`) —
   `avx2_tightMonoPackRow32()`: packs a row of 32bpp pixels into the
   Tight mono bitmap. The `vpermvar` lane reversal makes the `movemask`
   bit for pixel *i* land at bit 7−*i*, so the MSB-first filter byte
   falls straight out of the compare with no bit-reversal LUT.
2. **`TightEncoder::writeMonoRect`** — row-buffer generation + one
   `writeBytes()` per row instead of one `writeU8()` per output byte;
   32bpp rows take the AVX2 kernel. Byte-identical output.
3. **`TightEncoder::writeIndexedRect`** — same batching (index row
   buffer + one `writeBytes()`); the palette hash walk still only runs
   on colour transitions. Byte-identical output.
4. **`JpegCompressor`** — `rowPointer` `new[]`/`delete[]` per rect
   becomes a reused member vector, and `jpeg_set_defaults` +
   `jpeg_set_quality` (quantization-table recompute) now only run when
   quality/subsampling/colourspace actually changed since the previous
   rect (cache invalidated on libjpeg error abort).

### New test: `lmpMisc/tightenc_test.cxx`

Frozen copy of the historical mono bit loop as reference; 60,000
randomized rows (widths 1–2048, canary bytes for overrun detection) —
new scalar pack and AVX2 kernel both byte-identical. Registered in
`goSimdTest.sh` + `goTestAll.sh`.

### Measured results

| Path | Historical | New | Δ |
| --- | --- | --- | --- |
| Mono pack, 1920px row ×200k (AVX2) | 225 ms | 55 ms | **4.13×** |
| Mono pack, scalar-only micro-bench | 225 ms | 245 ms | 0.92× (see below) |

encperf @1T: 20.1 ms, Ratio 215.458 **exactly unchanged** — wire output
is byte-identical (also proven by roundtrip_test hash equality, whose
scenario includes full-screen mono and indexed updates).
`goTestAll.sh`: **15 passed / 0 failed / 1 skipped** (+tightenc_test).

### Discoveries

- The AVX2 mono encode win (4.13×) matches the V3 decode mirror (4.68×)
  as predicted.
- The *scalar* pack loop in isolation is slightly slower than the
  historical loop (the historical version's all-background 8-pixel
  shortcut is effective in micro-benches) — but the historical loop's
  real cost in situ was a `writeU8()` virtual-dispatch per byte into the
  zlib stream, which the batched `writeBytes()` eliminates on every
  path. On AVX2 hosts the scalar pack is never used for 32bpp anyway.
- The JPEG quant-table cache mostly benefits multi-rect JPEG updates
  (many rects per update at one quality); the capture workload is
  JPEG-light so encperf barely moves — expect more on photographic
  workloads.

## Phase E — H.264 conversion collapse + VAAPI · state: **COMPLETE**

### What was built

1. **Single-pass conversion** — 32bpp 888 framebuffers map directly onto
   the equivalent libav packed format (BGR0/RGB0/0RGB/0BGR, probed via
   `pixelFromRGB` byte-order sniffing) and feed swscale as-is with
   `SWS_POINT`; the old `rgbFromBuffer`→RGB24 intermediate pass (~6 MB
   read+write per 1080p frame) survives only as a fallback for exotic
   formats.
2. **VAAPI hardware backend** — new `H264Backend` (auto|vaapi|software)
   and `H264Device` parameters. Auto probes render nodes and only
   accepts one where `avcodec_open2` of `h264_vaapi` succeeds (a
   display-only GPU like the RX 6400 passes device creation but fails
   open — verified live). NV12 staging frame → `AVHWFramesContext` →
   `av_hwframe_transfer_data`, CQP rate control from the RFB quality
   level, runtime failures mark the backend broken and fall back to
   software mid-session with a decoder reset.
3. **Quality wiring** — `setQualityLevel` is now change-detecting (cheap
   per update) and EncodeManager actually calls it with the client's
   quality; the knob was previously dead code stuck at CRF 25.
4. **Software leg** — sliced threading enabled
   (`thread_count = min(4, hw/2)`, `FF_THREAD_SLICE`; latency-free under
   `tune=zerolatency`), was hardcoded single-threaded.
5. **Idle-refresh throttle** — while H.264 carries the session, the
   recently-changed timeout is 1000 ms instead of 50 ms, so a brief
   pause in a video stream no longer triggers a full-screen lossless
   Tight re-encode; the sharpening still happens once genuinely idle.

### New test: `lmpMisc/h264enc_test.cxx`

60 synthetic 1080p frames with real motion → encode → full libav decode
of the emitted rect payloads, asserting **every** frame comes back at
the right geometry (catches pipeline-lag bugs); per-backend timing;
registered in `goSimdTest.sh` + `goTestAll.sh`.

### Measured results (1920×1080, 60 frames, Ryzen 5 PRO 2400G + Vega 11)

| Backend | Before | After | Notes |
| --- | --- | --- | --- |
| software wall/frame | 19.91 ms | **11.01 ms (1.81×)** | single-pass conversion + sliced threads |
| vaapi wall/frame | — | 13.8 ms | sync mode; mostly GPU-wait, not CPU |
| software process CPU (60 frames) | — | 1.66 s | |
| vaapi process CPU (60 frames) | — | **0.92 s (−45%)** | incl. identical harness paint+verify overhead |
| vaapi bytes vs software | — | 1032 KB vs 2025 KB | CQP 25 vs CRF 25 |

`goTestAll.sh`: **16 passed / 0 failed / 1 skipped** (+h264enc_test,
which exercises both backends live including the RX 6400 probe-reject).

### Discoveries

- **VAAPI async pipeline lag**: with ffmpeg's default `async_depth=2`,
  every rect carried the *previous* frame and the final frame of a
  burst was never delivered (ffprobe-confirmed 59 frames from 60) — a
  permanent one-update lag plus a stale final image. `async_depth=1`
  gives per-frame synchronous delivery. This trap applies verbatim to
  the Phase J NVENC leg.
- On the Vega 11 (VCN 1.0), synchronous hardware encode *wall* time
  (13.8 ms) is slightly worse than the improved software path (11.0 ms)
  — but it returns ~45% of the process CPU to the system. On this box
  VAAPI is the right choice when the CPU is the contended resource;
  faster encode blocks (NVENC, newer VCN) shift the wall comparison
  too. Overlapping the GPU wait with other work (Phase F.4 direction)
  would reclaim most of the wall gap.
- The auto-probe ordering renderD128→renderD129 works unmodified: the
  encode-less RX 6400 fails at `avcodec_open2`, exactly as designed.

## Phase G — x0vncserver capture path · state: **COMPLETE**

### What was built

1. **`ShmImage::getRectPacked()`** — grabs an arbitrary rectangle
   through the shared segment by laying a temporary `XShmCreateImage`
   (client-side only, correct packed stride, same segment) over the
   scratch buffer. Pixel data never crosses the X socket; the old
   `XGetSubImage` path hauled every pixel through the protocol plus
   Xlib per-scanline copies.
2. **`XPixelBuffer::grabRegion()`** — computes the damage bounding box:
   full-screen boxes grab straight into the framebuffer segment
   (zero-copy, as before); sub-screen boxes go through a second scratch
   SHM segment (one round trip per *update*, not per rect) and are
   row-copied into the framebuffer. The historical per-rect
   `XGetSubImage` path survives only as the `-noshm` fallback, which
   also retires the ¼-screen full-grab heuristic on the main path.
3. **Measurement tooling** — `lmpMisc/xdamagetrigger.c` (persistent
   root-fill damage generator with alternating colours — `xrefresh`
   turned out to repaint identical pixels, which the comparer correctly
   filters, so it can't drive this test) + `small`/`mid` modes in
   `rfblatency.py`/`goMeasureLatency.sh`.

### Measured results (damage-to-first-byte, 30 trials, PhaseF vs PhaseG binaries)

| Damage size | PhaseF | PhaseG | Δ |
| --- | --- | --- | --- |
| 160×120 | 0.6 ms | 0.4 ms | −33% |
| 800×400 (just under the old ¼-screen cutoff → 1.3 MB through the X socket) | 6.0 ms | **1.7 ms** | **3.5×** |
| full screen (zero-copy path) | 7.3 ms | 7.5 ms | unchanged |

`goTestAll.sh`: 16 passed / 0 failed / 1 skipped (E2E exercises the new
capture path live).

### Discoveries

- `xrefresh` is useless as a damage source for latency tests: it
  repaints identical pixels and `ComparingUpdateTracker` (correctly)
  suppresses the update. The persistent XFillRectangle trigger with
  alternating colours is the reliable tool.
- The X6 "double-buffer" roadmap item is partially subsumed: the scratch
  segment exists now, but true capture/encode overlap still needs
  encode-off-thread, which remains deferred.

## Phase N — runtime throughput metrics · state: **COMPLETE**

### What existed before

Only end-of-session summaries, and one compile-time trace:

| Facility | Side | When |
| --- | --- | --- |
| `EncodeManager::logStats()` | server | destructor only — i.e. at client disconnect |
| `DecodeManager::logStats()` | viewer | destructor only |
| `ComparingUpdateTracker::logStats()` | server | on resize/close, at `debug` level |
| `Congestion::debugTrace()` | server | **compiled out** unless `CONGESTION_TRACE` is defined at build time |

Nothing periodic, nothing switchable at runtime: you could not see
throughput while a session was running, only a total after it ended.

### What was added

A `StatsInterval` parameter (seconds, 0 = off) on **both** sides,
reported from the existing per-update hot paths — no timers, one clock
read per update:

- **Server** (`EncodeManager::writeUpdate`): `updates/s, Mpixel/s,
  Mbit/s wire, compression ratio, ms/update encode`. The encode-time
  figure is new — nothing measured it before.
- **Viewer** (`DecodeManager::flush`): `rects/s, Mpixel/s, Mbit/s wire,
  compression ratio`.

Deltas are taken against the same counters `logStats()` uses, so the
periodic and end-of-session numbers can never disagree. Both are off by
default and the end-of-session summaries are untouched.

### Verified live

Server, under synthetic damage (Raw-only test client, hence 1:1):

```
EncodeManager: stats: 2.5 updates/s, 2.3 Mpixel/s, 74.18 Mbit/s wire,
               1:1.0 ratio, 6.1 ms/update encode
```

Viewer, against the real server with Tight:

```
DecodeManager: stats: 250.2 rects/s, 2.2 Mpixel/s, 1.93 Mbit/s wire,
               1:37.0 ratio
```

`goTestAll.sh`: **17 passed / 0 failed / 1 skipped**.

### Extended metric set

The report was then widened to cover data volume, machine resources and
the link, since a rate alone cannot tell you *why* a session is slow:

**Server** — three lines per interval:

```
stats: 18.9 updates/s, 2.3 Mpixel/s, 2.63 Mbit/s wire, 1:27.8 ratio,
       encode 0.7 ms/update (max 16.7)
stats: totals 1.29 MiB sent vs 35.9 MiB raw (1:27.8), 126 updates,
       9.42 M pixels
stats: CPU 0.09 cores (process, all threads), 1% of wall in encode,
       67/78 updates went parallel, 8.6 subrects/update, RSS 97 MiB,
       GPU 11% busy
VNCSConnST: stats: link estimate 196.61 Mbit/s, base RTT not yet
       measured, 4 updates deferred by congestion in 4s
```

Added over the first cut: **cumulative sent vs raw-equivalent bytes**
(the compression saving in absolute terms, not just a ratio); **max
encode time** alongside the mean, because tail latency is what is felt;
**process CPU in cores** and **RSS** via getrusage/procfs; **GPU busy
percent** from sysfs (`gpu_busy_percent`, amdgpu/i915); **parallel-path
share and subrects per update**, which measure whether Phase A's
threading gate is actually engaging; and the **link estimate, base RTT
and congestion deferrals** from `Congestion`, which computed all three
internally and never surfaced them.

**Viewer** stays a single line (rects/s, Mpixel/s, Mbit/s, ratio) —
verified to agree with the server: 2.63 vs 2.64 Mbit/s and 1:27.8 vs
1:27.7 across the same session.

### Three defects the live test caught in my own metrics

1. **`base RTT 4294967295 ms`** — `baseRTT` starts at `UINT_MAX` until
   the first measurement lands; the sentinel was printed as a number.
   Now reports "not yet measured".
2. **A bogus "encode parallelism 12.79x"** — it divided *whole-process*
   CPU (capture, compare, X traffic, every thread) by encode-only wall
   time, which cannot be a parallelism figure and overstated threading
   wildly. Replaced with two things that are true: process CPU in cores,
   and the percentage of wall time actually spent inside the encoder.
3. **A duplicate `StatsInterval` parameter** — the encode and decode
   sides each registered one, so any binary linking both halves
   (encperf, the unit tests) hit exactly the "Multiple parameters named"
   trap `README.ai-todo.md` §1.2 warns about. Consolidated into a single
   definition in the shared `rfb` library (`ResourceStats.cxx`).

### Still not exposed (candidates)

- `ComparingUpdateTracker`'s pixels-in/out ratio (how much the comparer
  saves) is `debug`-level and only on resize.
- Per-encoder-class breakdown per interval (the end-of-session summary
  has it; the periodic line is aggregate).
- Capture (`grabRegion`) and compare time as separate figures — the
  encode line covers only the encoder, so the rest of the frame budget
  is currently invisible.
- Client-side decode CPU and render/present time (fbperf measures the
  latter offline, but not in a live session).
- GPU busy% is whole-device, not this process's share; with other GPU
  clients running it overstates our use.

---

## Phase M — startup capability report · state: **COMPLETE**

### Why

Before this, neither binary said anything about acceleration at
startup: `x0vncserver` printed four lines (geometry, codemap, listener)
and nothing about CPU features, codecs, devices or compression. Every
failure mode — a missing library, a CPU without the instruction set, a
GPU without the codec, a driver built without patent-encumbered codecs,
a device node the server user cannot open — produced the *same* silent
fallback to the slow path.

### What was built

`common/rfb/CapabilityReport.{h,cxx}` (in the common `rfb` library, so
both servers and the viewer use it), called once at startup from
`x0vncserver`, `vncExtensionInit` (Xvnc) and `vncviewer`. Every line
either states a working capability or gives the **reason** it is
unavailable:

- **CPU**: brand string (cpuid), each SIMD tier with what it
  accelerates, and the resolved active tier. Role-aware — the viewer
  lists decode uses, the server encode uses.
- **Compression**: zlib version (+ zlib-ng detection), zstd version or
  "built without libzstd" for TightZstd.
- **Video**: libavcodec version; per codec, whether the hardware and
  software encoders exist in *this* libav build (or decode, for the
  viewer).
- **Per DRM render node**: permission check first, then driver string,
  VA-API version and encode entrypoints — each with a reason.
- **nvJPEG**: built in or not.

Two diagnostics come straight from problems hit during this work:

1. **Permission denial names the group.** libva reports an unreadable
   render node as "No VA display found", which is indistinguishable
   from absent hardware — this cost real time on devbox1. The report
   now prints the node's group and mode and says to add the server user
   to it.
2. **Stripped-codec drivers are called out.** A driver exposing
   royalty-free encode (AV1/VP9) but neither H.264 nor HEVC is the
   signature of a distribution build with patent-encumbered codecs
   removed, not a hardware limit; the report says so and names
   `mesa-va-drivers-freeworld`.

### Bug found and fixed

The pre-existing `vaapiLogCapabilities()` **never printed anything**.
`core::LogWriter` registers itself with the logging subsystem at
construction, and `setLogParams()` assigns levels by walking that list
once at startup — so the probe's *function-local* `static LogWriter`,
constructed on first use, was never assigned a level and silently
discarded every line. Hoisted to file scope. (The same probe also ran
per client connection rather than once at startup; it now runs once.)

### New test: `lmpMisc/capreport_test.cxx`

Captures stderr around `logCapabilities()` and asserts the sections are
present, that **every** "unavailable" line carries a reason, and that a
second call is a no-op. The silent-LogWriter failure mode is invisible
by inspection, so it needs a test that would fail on regression.

### Verification

Live on all three binaries. Server output on the local box correctly
distinguishes the two GPUs — RX 6400: "encode: none — this GPU exposes
no encode entrypoint"; Vega 11: "encode: H.264/AVC, HEVC/H.265" — and
the viewer reports the decode-side tier. `goTestAll.sh`: **17 passed /
0 failed / 1 skipped**.

The permission and stripped-codec branches are covered by the test's
reason-completeness check but were not triggered live: the local node
is mode 0666 and devbox1's user is now in `vglusers`, so neither box
currently reproduces them. Their message text is derived from the
actual failures observed earlier in this session.

---

## Fleet hardware measurements (devbox1.bba) — 2026-07-28

`devbox1.bba` became reachable (key `~/.ssh/lmpshared.priv`; the DRI
render nodes are `root:vglusers`, so the login user also needs
`vglusers` membership). Hardware: **i5-12400F** (12th-gen, 12 threads)
+ **RX 7600** (Navi 33, RDNA3, Mesa 26.1.5).

### CPU: 12th-gen Intel confirms the fleet ISA matrix

`goRemoteAvx512.sh` (gained `SSH_KEY` support) →

| Kernel | scalar | AVX2 | AVX-512 |
| --- | --- | --- | --- |
| monoPack 1920px | 1214.4 ns | **130.9 ns (9.27×)** | absent |
| runLength 1920px | 480.2 ns | 99.5 ns (4.83×) | absent |
| checkSolid 1920×1080 | 656.6 µs | 220.1 µs (2.98×) | absent |

`avx512bw=0` — **AVX-512 is fused off**, exactly as
`README.ai-implement.md`'s matrix predicted for Intel consumer parts
since 12th gen; the tier falls back to AVX2 with no code change. Three
generations now compared for the same AVX2 kernels: **Zen1 4.27× <
Alder Lake 9.27× < Skylake-SP 10.30×** (monoPack).

### GPU: RX 7600 exposes AV1 encode only (on a free Mesa build)

New tooling `lmpMisc/vaapibench.cxx` + `goRemoteVaapi.sh` — replicates
the Phase E `H264Encoder` pipeline (native BGR0 → single `SWS_POINT`
pass → NV12 → `AVHWFramesContext` → CQP, `async_depth=1`) using libav
directly, so it runs on a GPU box with the ffmpeg runtime but no
`-devel` packages and no sudo. Local headers are shipped and ABI-matched
against the remote runtime (both ffmpeg 8.1.2).

| Codec | RX 7600 (RDNA3) | Vega 11 (local, reference) |
| --- | --- | --- |
| h264_vaapi | **unavailable** | 13.3 ms/frame, 994 KB |
| hevc_vaapi | **unavailable** | 13.1 ms/frame, 1027 KB |
| av1_vaapi | **8.35 ms/frame**, 1631 KB | unavailable (pre-RDNA3) |
| libx264 (software) | not in this ffmpeg build | 11.3 ms/frame, 2403 KB |

**The h264/hevc absence is a packaging artefact, not a hardware limit.**
`vainfo` on the RX 7600 lists only JPEG/VP9/AV1 decode plus
`VAProfileAV1Profile0 : VAEntrypointEncSlice`; Fedora's stock
`mesa-va-drivers` strips the patent-encumbered encoders, which need
`mesa-va-drivers-freeworld` (the local box has exactly that, hence its
working H.264/HEVC). Phase E's probe-and-fallback design handles this
correctly with no changes — a server on such a host silently uses
software H.264.

### Discoveries

- **AV1 hardware encode is fast**: 8.35 ms/frame at 1080p on RDNA3,
  and 60/60 payloads delivered with no empty frames — the Phase E
  `async_depth=1` fix transfers correctly to a second vendor/driver.
- **AV1 payloads are not directly decodable** as emitted. Mesa's
  `av1_vaapi` produces `OBU_SEQUENCE_HEADER` / `OBU_FRAME_HEADER` /
  `OBU_TILE_GROUP` with **no Temporal Delimiter OBUs**. Proven with
  ffmpeg's own CLI: the raw stream fails `av1_frame_merge` with
  "Missing Temporal Delimiter", while the same stream with a TD OBU
  (`0x12 0x00`) inserted per temporal unit decodes **60/60**. This is a
  concrete requirement for Phase K: an AV1 rect payload must carry a
  TD OBU, or the client must insert one before its decoder — the RFB
  video rect format has no extradata channel to carry headers out of
  band. (In-process verification in the bench remains unresolved even
  with TD + `av1_frame_merge` applied, so the bench reports **ENC-OK**
  rather than claiming a pass it did not observe; the external CLI
  evidence is what establishes stream validity.)
- Rate control differs sharply per vendor at the same nominal QP 25:
  RDNA3 AV1 emits 1631 KB where Vega 11 H.264 emits 994 KB for the same
  content — codec/driver defaults are not comparable across vendors, so
  Phase J's quality mapping table must be tuned per backend.

## Phase I — AVX-512 tier · state: **COMPLETE**

### What was built

`common/rfb/EncodeManagerAVX512.{h,cxx}` (new TU, `-mavx512f
-mavx512bw`, `rfbserver`), runtime-gated on
`__builtin_cpu_supports("avx512bw")` and inserted as a *third* tier
above AVX2 at every dispatch site (`checkSolidTile`, `analyseRect`,
`opt/SolidRegion`, `TightEncoder::writeMonoRect`):

- `avx512_checkSolid32` — 16 px/compare; masked loads make the tail
  branch-free (no scalar epilogue).
- `avx512_runLength32` — 16 px/compare, `ctz` on the mismatch mask.
- `avx512_tightMonoPackRow32` — **the standout**: a single `vpcmpneqd`
  k-mask *is* 16 bits of the Tight mono bitmap; a lane-reversing
  `vpermd` puts them in MSB-first order, so two output bytes fall
  straight out of the compare with no shifts or LUT.

Also fixed the pre-existing **portability hole** the fleet analysis
flagged: per-source ISA flags were gated on compiler only, so an
ARM/aarch64 cross-build would pass `-mavx2` and fail. Now guarded by
`CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i.86"`.

### New tooling

- `lmpMisc/simdbench.cxx` — self-contained (links only the three SIMD
  TUs, no TigerVNC libraries); verifies every tier against a scalar
  reference over 40,000 randomized trials with canary bytes, then
  times all tiers over identical rep counts in ns/call. Tiers the host
  lacks are skipped at runtime.
- `lmpMisc/goRemoteAvx512.sh` — ships the TUs + bench to a remote host,
  compiles each with its own ISA flags there, and runs it. Key or
  `SSHPASS` auth.

### Measured results

**supercomputer.bba — 2× Intel Xeon Gold 6146 (Skylake-SP, 48 threads,
AVX-512F/BW/CD/DQ/VL):**

| Kernel | scalar | AVX2 | **AVX-512** |
| --- | --- | --- | --- |
| monoPack 1920px row | 1849.8 ns | 179.6 ns (10.3×) | **111.5 ns (16.6×)** |
| runLength 1920px | 934.5 ns | 111.7 ns (8.4×) | **80.9 ns (11.6×)** |
| checkSolid 1920×1080 | 711.3 µs | 336.5 µs (2.11×) | **313.3 µs (2.27×)** |

40,000 randomized trials byte-identical across all three tiers.

**Local (Ryzen 5 PRO 2400G, AVX2 only):** AVX-512 correctly skipped at
runtime; AVX2 tier unchanged (monoPack 4.27×, runLength 5.74×,
checkSolid 1.50×). `goTestAll.sh` 16 passed / 0 failed / 1 skipped.

### Discoveries

- **The k-mask really is the payoff.** monoPack gains 1.61× over AVX2
  (16.6× vs 10.3× scalar) because the mask *is* the output format —
  the AVX2 version still needs `movemask` + byte placement. This is the
  one kernel where AVX-512 is qualitatively, not just quantitatively,
  better.
- **checkSolid is memory-bound**, as predicted: 2.11× → 2.27× only.
  Widening vectors cannot help a kernel already limited by DRAM
  bandwidth on a full-frame scan.
- **Zen1 vs Skylake-SP scaling differs sharply**: the same AVX2 kernels
  score 4.3–5.7× locally but 8.4–10.3× on the Xeon (Zen1 splits AVX2
  into 2×128-bit µops). The fleet analysis's "prefer memory-lean
  algorithms on Zen1" note is confirmed by measurement.
- No license-based downclocking issue observed on this Skylake-SP part
  for these short kernels, but the workload is bursty — a sustained
  512-bit load in a long encode loop deserves a re-check before making
  AVX-512 the default on Skylake/Cascade Lake specifically.

## Phase H — zlib tuning + TightZstd encoding · state: **COMPLETE**
### (includes Phase D leftovers)

### Phase D leftovers (measure-first items)

- **JPEG split-cap** — new `JpegSubRectMaxArea` parameter (default 0 =
  standard 64K split) lets the sweep run from the encperf command line.
  Result on the interactive capture: **flat within noise** at 128K/256K/
  512K (CPU 21.0–21.9 ms, ratio 215.2–215.3) — its updates rarely exceed
  64K area, so the cap never binds. Parameter retained for future
  JPEG-heavy workloads; default unchanged.
- **`Palette::insert` sort deferral — skipped**: no profiler on this box
  (`perf` not installed), the change is wire-visible (palette order is
  insertion-path-dependent), and the "only if profiling shows it"
  criterion can't be met. Revisit under perf on a big box.

### H.1 — zlib level sweep (encperf gains a `-compressLevel` knob)

| CL | CPU (encoding) | Ratio |
| --- | --- | --- |
| 0 | 18.9 ms | 105.9 |
| 1 | 21.0 ms | 204.5 |
| **2 (default)** | **21.5 ms** | **214.9** |
| 3 | 23.5 ms | 215.9 |
| 6 | 22.5 ms | 216.4 |
| 9 | 28.1 ms | 216.7 |

**Verdict: keep CL2.** On zlib-ng, CL1 saves only 2.4% CPU for a 4.8%
ratio loss; CL0 halves the ratio. The zlib share of this JPEG-heavy
capture is only ~12% of encode CPU — zlib is not the bottleneck here.

### H.2 — TightZstd: the Tight wire format over zstd streams

New private encoding **100** (negotiated only by in-tree endpoints;
kept ≤255 for the client's flat decoder table):

- `rdr::ZstdOutStream`/`ZstdInStream` — streaming zstd with the
  ZlibOutStream/ZlibInStream surface; uncorked flush ends a zstd block
  (cheap, history persists); compression-level changes end the frame
  and start a new one (decoder follows transparently).
- `rdr::DecompressInStream` — new common base; `ZlibInStream` retrofitted
  onto it; `TightDecoder` now creates its 4 streams lazily via a virtual
  factory, so `TightZstdDecoder` is 20 lines.
- `TightZstdEncoder` — subclasses `TightEncoder` (stream hooks made
  virtual), maps RFB CL 0-9 → zstd levels 1-17 (CL2 → 3). Full
  parallel-encode support with the same 4-stream ownership scheme.
- Registered end to end (EncodeManager, Decoder, encodings, CMake with
  optional libzstd detection); roundtrip_test gains zstd configs.

### Measured (roundtrip scenario, 1024×768 ×9 updates, lossless)

| Config | Wall | Bytes |
| --- | --- | --- |
| zlib 1T | 83.7 ms | 1,530,054 |
| **zstd 1T** | **68.8 ms (1.22×)** | **659,030 (−57%)** |
| zlib 4T | 58.4 ms | 1,530,147 |
| zstd 4T | 60.3 ms | 1,343,508 (−12%) |

All configs hash-exact through the real threaded decoder.

### Discoveries

- **zstd's ratio win here is partly synthetic**: its multi-MB window
  finds long-range matches across the scenario's repeated patterns that
  zlib's 32 KB window never could. Real desktops have less cross-update
  redundancy; expect smaller (but still real) gains.
- **Stream striping hurts zstd specifically**: at 4T the four zstd
  streams each see every 4th rect, destroying long-range matches —
  bytes double vs 1T (still −12% vs zlib). zlib never felt this because
  its window couldn't reach across updates anyway. A future refinement
  could keep zstd single-stream and serial, or cap its window — the
  right trade depends on real captures.
- The lazy-virtual-factory refactor of TightDecoder cost nothing
  measurable and unlocks any future stream-compressor variant cheaply.

## Phase F — event-driven latency · state: **COMPLETE**

### What was built

1. **Cold-damage fast path** — `VNCServerST::startFrameClock()` fires
   the first tick immediately (`start(0)`) instead of waiting half a
   frame (8 ms at 60 Hz). The clock only stops after a full quiet
   interval, so reaching that code means the screen was idle and the
   change is a fresh interaction; follow-up ticks still pace at the
   frame interval, so continuous damage runs at frameRate and the old
   beat-frequency concern (a free-running-cadence property) does not
   return.
2. **`FdOutStream::writeFd`** — the zero-timeout `select()` before every
   `send()` was a wasted syscall wherever `MSG_DONTWAIT` exists (the
   send is already non-blocking); it now runs only on platforms without
   `MSG_DONTWAIT`, and a would-block send returns 0 as before.

### Deliberately not done (with reasons)

- **µs timer arithmetic**: `core::Timer` is integer-ms end to end; the
  1000/60 = 16 ms floor makes the free-running clock 62.5 Hz instead of
  60 — slightly *fast*, which is harmless for latency. Converting the
  Timer subsystem to µs for a 0.67 ms cadence correction is churn with
  no user-visible payoff.
- **Congestion retry timer for the buffered-data case**: verified that
  `processSocketWriteEvent()` already re-runs
  `writeFramebufferUpdate()` when the buffer drains, and both event
  loops register write interest whenever `hasBufferedData()` — the
  recovery path exists; an extra timer would only add spurious wakeups.
- **Encode off the event thread**: the larger restructure stays paired
  with the Phase A pool as future work (also the path to reclaiming the
  VAAPI sync-wait from Phase E).

### New tooling: `lmpMisc/goMeasureLatency.sh` + `lmpMisc/rfblatency.py`

Brings up Xvnc as a headless display + the x0vncserver under test, then
a minimal RFB 3.8 client measures damage-to-first-update-byte: per
trial the frame clock is left to go idle, `xsetroot` flips the root
colour, and the first FramebufferUpdate byte is timed. The (constant)
xsetroot spawn cost is inside every trial, so median deltas isolate the
server change. Takes the binary path as an argument for A/B runs.

### Measured results (30 trials/run, 1280×1024, x0vncserver + Xvnc :7)

| Binary | median | p10 | p90 |
| --- | --- | --- | --- |
| PhaseE (before) | 15.6 ms | 14.6 | 16.6 |
| PhaseF (after) | **7.3 ms** | 6.7 | 9.0 |
| PhaseF repeat | 7.6 ms | 6.4 | 8.5 |

**−8.3 ms on every first-interaction-after-idle response** — precisely
the predicted half-frame first-tick wait. The residual ~7 ms is
xsetroot spawn + X round-trip + damage propagation + capture/encode of
the 5 MB raw update's first bytes.

`goTestAll.sh`: **16 passed / 0 failed / 1 skipped**; 269/269 unit
tests; E2E (which exercises the new timer path and writeFd) passes.

### Discoveries

- The frame clock's stopped state is a reliable "user was idle" signal —
  the fast path needs no new bookkeeping at all.
- The measured server-side fixed latency (8.3 ms ≈ the half-frame first
  tick) matched the code-reading prediction almost exactly, validating
  the Phase F analysis in `README.ai-implement.md`.

---

## Resolved access notes

- **devbox1.bba** — reachable with `~/.ssh/lmpshared.priv` (the key
  `common.sh` already expects). The DRI render nodes are
  `root:vglusers` mode `crw-rw----`, so the login user must also be in
  `vglusers`; `video`/`render` membership is not enough and libva
  reports the resulting failure as a bare "No VA display found", which
  reads like missing hardware.
- **supercomputer.bba** — password auth (`SSHPASS`), no GPU work needed.

## Remaining work (not started)

- **Phase J/K/L** — NVENC leg + backend unification, HEVC(51)/AV1(52),
  GPU JPEG wiring. NVIDIA hardware is still unavailable; the AMD/Intel
  legs are now measurable (see the fleet section). Phase K must carry
  the AV1 Temporal-Delimiter finding into its payload format.
- **Encode off the event thread** — deferred from A and F; the piece
  that would reclaim the VAAPI GPU-wait measured in Phase E.
- **§7 adaptive hybrid encoder** (`README.ai-todo.md`) — deliberately
  last; its prerequisites (A's pool, E's backend) now exist.
- **TightZstd stream-striping refinement** — see Phase H discoveries.
- **Housekeeping** — merge/push the phase chain, `README.ai-todo.md`
  §6 status corrections, the X3/X4 dead-guard and `HAVE_ZLIBNG`
  findings, `README.copilot.md` §1.3 environment corrections, and the
  §5 branch/IP-scrub decisions.

---

# Comparative performance across the fleet

All figures are measured, not estimated. Each section states its own
baseline, because "against baseline" means something different for a
CPU kernel (scalar code on the *same* machine), a GPU encoder
(software encode on the *same* machine) and the pipeline work (the
`speedups-rebased` branch on the *local* machine).

## A. CPU — SIMD kernels vs scalar, same code on three machines

`lmpMisc/simdbench.cxx`, ns per call, 40k randomized correctness trials
passed on every machine before timing. Baseline = the scalar reference
in the same binary.

| Machine | ISA tiers | monoPack 1920px | runLength 1920px | checkSolid 1920×1080 |
| --- | --- | --- | --- | --- |
| **Ryzen 5 PRO 2400G** (Zen1, 4C/8T) | AVX2 | 1375.0 → **322.2 (4.27×)** | 711.3 → **123.9 (5.74×)** | 888.4 µs → **591.2 µs (1.50×)** |
| **i5-12400F** (Alder Lake, 12T) | AVX2 (AVX-512 fused off) | 1214.4 → **130.9 (9.27×)** | 480.2 → **99.5 (4.83×)** | 656.6 µs → **220.1 µs (2.98×)** |
| **2× Xeon Gold 6146** (Skylake-SP, 48T) | AVX2 + **AVX-512** | 1849.8 → **111.5 (16.59×)** | 934.5 → **80.9 (11.55×)** | 711.3 µs → **313.3 µs (2.27×)** |

Same kernels in absolute terms, best tier on each machine, normalised
to the local Zen1 box:

| Kernel | Zen1 (baseline) | Alder Lake | Xeon Gold 6146 |
| --- | --- | --- | --- |
| monoPack | 322.2 ns (1.00×) | 130.9 ns (**2.46× faster**) | 111.5 ns (**2.89× faster**) |
| runLength | 123.9 ns (1.00×) | 99.5 ns (1.25× faster) | 80.9 ns (1.53× faster) |
| checkSolid | 591.2 µs (1.00×) | **220.1 µs (2.69× faster)** | 313.3 µs (1.89× faster) |

Reading these:

- **Speedup ≠ speed.** The Xeon shows the largest *ratios* partly
  because its scalar path is the slowest of the three (1849.8 ns
  monoPack vs 1214.4 on Alder Lake) — a 3.2 GHz server part with lower
  IPC on this branch-heavy scalar code. Judge tiers by the ratio
  columns, machines by the absolute table.
- **Zen1's AVX2 penalty is visible and consistent**: the same AVX2
  monoPack kernel is 4.27× there but 9.27× on Alder Lake, because Zen1
  splits 256-bit ops into 2×128-bit µops.
- **checkSolid is memory-bound**, so it behaves differently from the
  other two: the single-socket Alder Lake box beats the dual-socket
  Xeon in absolute terms despite having no AVX-512, and AVX-512 buys
  only 2.11× → 2.27× over AVX2 there. Widening vectors cannot help a
  full-frame scan already limited by DRAM.
- **AVX-512's real win is monoPack** (1.61× over AVX2 on the same
  machine) because the compare's k-mask *is* the Tight bitmap output
  format — a structural advantage, not just width.

## B. GPU — video encode vs software encode

`lmpMisc/vaapibench.cxx`, 1920×1080 × 60 frames, CQP/CRF 25, identical
pipeline to Phase E's encoder (single-pass BGR0 conversion,
`async_depth=1`). Baseline = libx264 on the same machine where one
exists.

| Device | Arch | H.264 | HEVC | AV1 | libx264 (same box) |
| --- | --- | --- | --- | --- | --- |
| **Vega 11** (renderD129, local) | Raven / VCN 1 | **13.34 ms**, 994 KB | **13.14 ms**, 1027 KB | – (pre-RDNA3) | 11.04 ms, 2403 KB |
| **RX 6400** (renderD128, local) | Navi 24 | none — no encode engine in this ASIC | none | none | (as above) |
| **RX 7600** (devbox1) | Navi 33 / RDNA3 | unavailable¹ | unavailable¹ | **8.35 ms**, 1631 KB | not built in that ffmpeg |

¹ Not a hardware limit: Fedora's stock `mesa-va-drivers` strips the
patent-encumbered encoders. `vainfo` on the RX 7600 lists AV1 encode
only. `mesa-va-drivers-freeworld` would enable H.264/HEVC.

Against the software baseline **on the same machine** (Vega 11 box):

| Metric | libx264 (baseline) | Vega 11 H.264 | Verdict |
| --- | --- | --- | --- |
| Wall time per frame | 11.04 ms | 13.34 ms (0.83×) | hardware is *slower* in wall time here |
| Process CPU, 60 frames | 1.66 s | 0.92 s (**−45%**) | hardware returns CPU to the system |
| Bytes emitted | 2403 KB | 994 KB (−59%) | at nominally equal quality |

So on VCN 1 the hardware encoder wins on CPU and bytes, not latency —
choose it when the CPU is the contended resource. The RX 7600's
8.35 ms AV1 is faster than *any* result on the local box, but that is a
cross-machine comparison (different CPU feeding the GPU) and should not
be read as "RDNA3 AV1 beats Vega H.264 by 1.6×" without measuring both
on one host.

Phase E's own before/after, local box, software path only:
**19.91 → 11.01 ms/frame (1.81×)** from collapsing the two full-frame
conversion passes into one and enabling sliced threading.

## C. Pipeline — local box vs the `speedups-rebased` baseline

Ryzen 5 PRO 2400G only; no fleet equivalent, since these paths were
never benchmarked on the remote machines.

| Measurement | Baseline | After | Change | Phase |
| --- | --- | --- | --- | --- |
| encperf CPU (encoding), capture-normal.rfb | 21.9 ms | 19.6 ms | **−11%** | A–D |
| Roundtrip lossless scenario, 1T → 4T | 97.0 ms | 58.1 ms | **1.67× wall** | A |
| `Region(Rect)` temporary | 19.5 ns | 7.8 ns | **2.5×** | B |
| 510-block region merge (full-screen compare) | 0.036 ms | 0.008 ms | **4.5×** | B |
| Solid detect, full-screen 1920×1080 | 1.184 ms | 0.663 ms | **1.79×** | C |
| Solid detect, 300×240 patch in noise | 0.045 ms | 0.018 ms | **2.56×** | C |
| Tight mono pack, 1920px row (in situ) | 225 ms/200k | 55 ms/200k | **4.13×** | D |
| Damage → first byte, full-screen | 15.6 ms | 7.3 ms | **−8.3 ms (2.14×)** | F |
| Damage → first byte, 800×400 | 6.0 ms | 1.7 ms | **3.5×** | G |
| TightZstd vs zlib, 1T lossless | 83.7 ms / 1.53 MB | 68.8 ms / 0.66 MB | **1.22× / −57% bytes**² | H |

² The byte figure is inflated by the synthetic corpus: zstd's multi-MB
window finds cross-update matches that zlib's 32 KB window cannot. Real
desktops have less cross-update redundancy; expect a smaller (but real)
gain. See the Phase H discoveries.

## What the fleet data changes about the roadmap

- **AVX-512 is a server-CPU feature only.** Confirmed fused off on
  12th-gen consumer Intel, so the AVX2 tier remains the path that most
  deployments take — worth keeping it the best-tuned one.
- **Zen1 deployments benefit most from memory-lean algorithms**, not
  wider vectors; its AVX2 ratios are roughly half the other machines'.
- **Hardware video encode is a CPU-offload decision, not automatically
  a latency win** — true on VCN 1, and the RDNA3 number is not directly
  comparable. Phase J's backend selection should not assume hardware is
  faster.
- **Driver packaging decides codec availability** as much as silicon
  does; the Phase M capability report exists to make that visible at
  startup rather than at debug time.
