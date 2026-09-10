# TigerVNC Acceleration — Outstanding Work

Companion to `README.ai-phases-results.md`, which records what was built and
measured across phases A–N. This file records what is left: work not started,
work blocked, and work whose premise needs re-checking before more effort goes
into it.

Branch: the phase chain (currently `PhaseM`), descended from
`speedups-rebased` — the 23 acceleration commits replayed onto `master` after
the rfb client/server library split, plus phases A–N and the `lmpMisc`
tooling. **Not pushed.**

`README.copilot.md` is the older roadmap and has not been updated since
2026-06-24; where the two disagree, prefer `README.ai-phases-results.md`.

Last reviewed: 2026-07-29 — against `a8907ee8`.

---

## 1. Needs a decision before more work

These are not bugs to fix so much as premises to confirm. Each was found by
testing on 2026-07-27; each changes what the related roadmap item is worth.

### 1.1 X1 "Batch GetImage" optimises a path Xvnc never executes

`README.copilot.md` marks X1 done and notes it applies to the shadow-framebuffer
path. Testing shows that path is not merely rare — a stock Xvnc never takes it:

| Step                                                                              | Evidence                                             |
| --------------------------------------------------------------------------------- | ---------------------------------------------------- |
| `vncGetScreenImage()` has one caller                                              | `XserverDesktop.cc:550`, in `grabRegion()`           |
| `grabRegion()` returns early unless `shadowFramebuffer` is set                    | `XserverDesktop.cc:539`                              |
| `shadowFramebuffer` is allocated only when `setFramebuffer()` gets a null pointer | `XserverDesktop.cc:128`                              |
| that argument is `vncFbptr[scrIdx]`, always a real allocation                     | `xvnc.c:1002`, from `vncAllocateFramebufferMemory()` |

Confirmed empirically: two 30 s runs under a full-screen `xrefresh` workload
encoded 859 Mpixels and logged **zero** `vncGetScreenImage` calls.
`VNC_GETIMAGE_STAT_INTERVAL` is 500, so nothing was ever logged.

**Decide:** does any supported configuration reach the shadow path? If the
original measurements came from a GPU-backed framebuffer (which would force
`fbptr == nullptr`), X1 belongs with the DRI3 work and should be re-measured
there. If not, `-GetImageBatch` and its stats counter are dead weight and
should be dropped rather than left looking like a live tuning knob.

Until that is settled, `goMeasureX1.sh` cannot produce a number; it exits 2
("no measurement obtained") and `goTestAll.sh` reports it as a skip.

### 1.2 Duplicate parameter registration after the library split

`encperf` prints on every run:

```
Error: Multiple parameters named MaxCutText
Error: Multiple parameters named SecurityTypes
```

It links both `rfbserver` and `rfbclient`, and each registers those parameters.
Harmless today — encperf still runs and reports correctly — but `390a7012`
("Throw exception on ambiguous parameter usage") is in this branch's history,
so it may become fatal if either name is ever *looked up* rather than merely
registered. Affects anything linking both halves.

Not caused by the acceleration work; surfaced by it.

### 1.3 `README.copilot.md` has stale environment assumptions

It refers to the `xtest` user, `/home/lucienmp/tiger/...` paths, a remote build
host at `192.168.2.196` marked DOWN, and an RX 7600 (Navi 33). None hold now:
the test account is `vncuser`, the scripts live in-tree under `lmpMisc/` and
derive their paths, builds are local, and the GPUs are an RX 6400 (Navi 24) and
a Vega 11. The hardware change matters — see section 2.

---

## 2. Blocked on hardware

> **Scope note (2026-07-29).** This section was written against the local box
> alone (RX 6400 + Vega 11). The fleet now also covers `devbox1.bba`
> (i5-12400F + RX 7600, RDNA3) and a 2× Xeon Gold 6146 box. That changes 3b —
> see §3 — but not the JPEG conclusion below. Measured per-machine figures
> live in `README.ai-phases-results.md` §"Comparative performance across the
> fleet"; this section keeps only what is still *blocking*.

### 2.1 GPU JPEG offload (Phase 5b wiring) — still blocked, now across three GPUs

`VaapiJpegBackend` is compiled in and its probe runs, but neither GPU in this
machine exposes a JPEG entrypoint at all, so it can never engage here:

| Device       | GPU                   | Encode support                       |
| ------------ | --------------------- | ------------------------------------ |
| `renderD128` | RX 6400 (Navi 24)     | none — no encode engine in this ASIC |
| `renderD129` | Vega 11 (Raven Ridge) | H.264 + HEVC `EncSlice`; **no JPEG** |

`VAProfileJPEGBaseline` is absent from both, and the RX 7600 adds nothing
here — `vainfo` on it lists JPEG *decode* only, with `EncSlice` for AV1 alone.
Mesa's radeonsi exposes no JPEG encode on any of the three, so this is a
driver/hardware limit, not a configuration mistake. `README.copilot.md`
already concluded Phase 5b needs NVIDIA or Intel Gen9+; that still holds, and
none of the AMD hardware in the fleet changes it.

`NvJpegBackend` builds as a stub (`HAVE_NVJPEG` undefined). nVidia is unavailable.

### 2.2 H.264 encoder — only partly verifiable here

Phase 3 is marked done and validated. On the local box hardware encode is
possible **only** on `renderD129` (Vega 11) — the discrete RX 6400 cannot
encode at all, so any test that picks the default render node silently gets
the wrong device. Worth pinning the node explicitly in whatever exercises it.

On the RX 7600 both `h264_vaapi` and `hevc_vaapi` are unavailable, but that is
**a packaging artefact, not a hardware limit**: Fedora's stock
`mesa-va-drivers` strips the patent-encumbered encoders, which need
`mesa-va-drivers-freeworld` (installed locally, hence the working H.264/HEVC
there). Phase E's probe-and-fallback handles this correctly with no change —
such a host silently uses software H.264.

### 2.3 X2 "DRI3 region sync" — not exercised by any test

Built and committed, but nothing in the suite drives it. It needs a GPU-backed
framebuffer path, which is also the configuration that would make §1.1's shadow
path live. Both questions probably resolve together.

---

## 3. Roadmap items not started

Carried over from `README.copilot.md` §"Recommended implementation order",
unchanged in priority:

| #   | Item                                 | Location                     | Expected gain                                                               |
| --- | ------------------------------------ | ---------------------------- | --------------------------------------------------------------------------- |
| X5  | DRM sync fences — async `gbm_bo_map` | `vncDRI3.c:297,358`          | Overlaps encode with GPU readback                                           |
| X6  | MIT-SHM double-buffer (x0vncserver)  | `Image.cxx:261`              | Removes one capture/encode serialization point                              |
| X7  | Present extension + DRI3 flip        | `vncPresent.c:86`            | Zero-copy for GL/Vulkan desktops; currently reports `PresentCapabilityNone` |
| —   | V2 equivalent for Windows            | `vncviewer` Win32/GDI        | The X11 async-present win does not apply on Windows                         |
| 3b  | Server-side AV1 via VA-API / NVENC   | new `VaapiAv1EncoderContext` | Better ratio than H.264 for a custom client                                 |
| 4   | GPU-accelerated readback (Xvnc)      | `vncDRI3.c`                  | Pairs with 3b for zero-copy                                                 |

**Correction (2026-07-29): 3b is no longer hardware-blocked.** This note
previously said AV1 encode was unavailable because the roadmap assumed an
RX 7600 while only Navi 24 and Vega 11 were present. The fleet now includes
`devbox1.bba` (i5-12400F + RX 7600, Navi 33/RDNA3), which exposes
`VAProfileAV1Profile0 : VAEntrypointEncSlice` and encodes 1080p at
**8.35 ms/frame** — measured, 60/60 payloads, no empty frames.

The blocker moved from hardware to payload format: Mesa's `av1_vaapi` emits
no Temporal Delimiter OBUs, so the raw stream fails `av1_frame_merge` with
"Missing Temporal Delimiter", while the same stream with a TD OBU
(`0x12 0x00`) per temporal unit decodes 60/60. An AV1 rect must therefore
carry a TD OBU, or the client must insert one — the RFB video rect format
has no extradata channel. This is a Phase K requirement; see
`README.ai-phases-results.md` §GPU.

---

## 4. Test coverage gaps

Current state: `./lmpMisc/goTestAll.sh` → **10 passed, 0 failed, 1 skipped**.

Still uncovered:

- **Xvnc server-side paths.** The end-to-end test exercises `x0vncserver`. Xvnc
  builds and runs, but nothing asserts on its behaviour beyond starting.
- **`vncDRI3` / `vncHooks` damage paths.** No coverage — see §2.3.
- **H.264 decode perf (`goH264Perf.sh`).** Needs `ms.264` / `ss.264` streams,
  which do not exist. `H264_STREAMS=<dir>` points it elsewhere.
- **Windows.** Several viewer changes carry Windows caveats
  (`README.copilot.md` §"Windows portability"); none are built or tested here.

---

## 5. Housekeeping

- **The whole phase chain is unpushed.** `PhaseM` is 51 commits ahead of
  `master`: the 23 acceleration commits, the `lmpMisc` tooling, and phases
  A–N. Ten per-phase branches exist locally (`PhaseA`..`PhaseI`, `PhaseM`) —
  decide whether they collapse into one branch before pushing or land as a
  chain.
- **`speedups` (the pre-rebase branch) is still on GitHub** at `b7b4c7fa`, on
  the old base `f9ccf87c`. It is a separate lineage, not an ancestor — the two
  branches share no post-`f9ccf87c` history, so replacing it needs a force
  push, not a fast-forward. Delete or retarget once the rebase is accepted.
- **Private LAN address in history.** `192.168.2.196` is baked into the pushed
  `speedups` branch. Scrubbing it means rewriting `helper tasks` and
  force-pushing; the adapted scripts no longer contain it.
- **`README.copilot.md` needs the §1.3 corrections.** It has not been touched
  since 2026-06-24 and is now the least reliable of the three documents.
- **Findings still to fold in from `README.ai-phases-results.md`:** the X3/X4
  dead-guard and `HAVE_ZLIBNG` discoveries, and the TightZstd stream-striping
  refinement from Phase H. They are recorded there but have no entry here.

---

## 6. Plan items from the other attempt worth implementing (Opt #1, #4, #5)

Cross-referenced against `plans/cpu-optimization-encoding-pipeline.md`, found in
`/home/lucienmp/newtiger/tigervnc` (an unfinished, uncommitted attempt at the
same encoding-pipeline speedups this branch already has — see
`/home/lucienmp/README.speedup.md` for the full comparison). Of its 5 proposed
optimizations, 2 are already covered here (pixel-conversion via real SIMD in
`PixelFormat.cxx`, and "early termination" which was already stock behavior
before any of this work started). The 3 below are genuine gaps, checked
against current line numbers on `speedups-rebased`. **Re-check line numbers
before patching — they will drift.**

> **Status update (2026-07-29).** Opt #1 and Opt #5 were both implemented in
> Phase C (`531f75d5`), landing exactly where this section proposed:
> `common/rfb/opt/SolidRegion.{h,cxx}`, `common/rfb/opt/RLEHeuristic.h`, and
> the two harnesses `lmpMisc/solidregion_test.cxx` and
> `lmpMisc/rleheuristic_test.cxx`. The subsections below are kept as the
> design record; see `README.ai-phases-results.md` §Phase C for what was
> actually built and measured. Opt #4 remains correctly declined.

New code for these goes in a new directory, **`common/rfb/opt/`**, kept
separate from `EncodeManager.cxx` so each piece is unit-testable in isolation
before wiring into the real call sites (same reasoning as
`EncodeManagerSIMD.cxx` being split out). Register new `.cxx` files in
`common/rfb/CMakeLists.txt` as plain `rfbserver` sources — no `-mavx2` flag
needed unless a file uses intrinsics directly (calling the existing
`avx2_checkSolid32`/`avx2_runLength32` entry points doesn't require it). Add
matching harnesses under `lmpMisc/`, following the `analyse_test.cxx` /
`tightpal_test.cxx` naming and the `a211ea84`-style validation format
(randomized correctness trials + measured before/after timing in the commit
message).

### 6.1 Opt #1 — unified single-pass solid-region detection — ✅ DONE (Phase C)

Implemented in `531f75d5` as `common/rfb/opt/SolidRegion.{h,cxx}`;
`extendSolidAreaByBlock()` / `extendSolidAreaByPixel()` are gone from
`EncodeManager` along with their declarations. Design record follows.

**File:** `common/rfb/opt/SolidRegion.h` / `.cxx`

`EncodeManager::findSolidRect()` (`EncodeManager.cxx:925`) still does the
original two-phase search: 16×16 block scan (`SolidSearchBlock`, line 83) →
`extendSolidAreaByBlock()` (~941-991, block-granularity extend in all 4
directions) → `extendSolidAreaByPixel()` (~999-1022, one row/column at a
time, **only if** the block phase didn't already cover the full rect). The
`FIXME` right after both calls ("This should ideally be done whilst scanning
to avoid scanning the same area twice") is still there, unaddressed. `a211ea84`
made the per-tile primitive (`checkSolidTile`) faster; it didn't remove the
double-scan structure — the pixel-extend phase still re-examines pixels the
block-extend phase already looked at. Confirmed no single-pass alternative
exists: `grep -rn "findMaxSolidRect\|flood"` returns nothing.

**Build:**

```cpp
// SolidRegion.h
namespace rfb {
class PixelBuffer;
// Largest solid rect containing seed point (dx,dy) within `rect`, given it's
// known to hold `colourValue`. Single pass — replaces
// extendSolidAreaByBlock() + extendSolidAreaByPixel(); no pixel is passed to
// checkSolidTile/avx2_checkSolid32 more than once across the whole call.
core::Rect findMaxSolidRect(const core::Rect& rect, int dx, int dy,
                            const uint8_t* colourValue, const PixelBuffer* pb);
}
```

Algorithm: (1) find the seed row's maximal solid run in one linear pass to
fix a candidate width; (2) extend upward/downward one row at a time, checking
the *same* candidate width span with a single `checkSolidTile()` call per row
(replacing the 16-pixel block stepping, which currently re-invokes
`checkSolidTile` per tile and discards partial-tile info); (3) only after
height is fixed, check whether narrowing width extends height further,
reusing already-computed row results rather than re-scanning pixel by pixel.

**Integration:** replace `EncodeManager.cxx:970-991` (the
`extendSolidAreaByBlock`/`extendSolidAreaByPixel` pair) with one call to
`findMaxSolidRect()`. Leave the 16×16 seed loop, `SubRectMaxWidth`/
`SubRectMaxArea` capping, solid-rect emission, and the four-way recursive
leftover search untouched.

Optionally fold in the "quick whole-rect" bailout from the other attempt
(check if the whole `findSolidRect` input rect is solid before the seed loop
even starts) — but cap it by width, since `checkSolidTile` only
short-circuits at the first mismatch and a wide non-solid rect could scan far
before failing. Full trade-off in `README.speedup.md`, Idea 1.

**Test:** new `lmpMisc/solidregion_test.cxx` — randomized framebuffers with
known solid regions, assert `findMaxSolidRect()` returns the exact same rect
the current block+pixel pair does (thousands of trials, `a211ea84`-style).
Measure `findSolidRect()` wall-clock on (a) full 1920×1080 solid fill and
(b) a small solid area inside a much larger search rect — the case the old
approach pays the double-scan tax on. Report both in the commit message.

### 6.2 Opt #4 — rectangle split-result caching: **premise doesn't hold, don't implement**

The plan describes caching a `countSplitRects()` because "each call
re-computes the split count" and it's "called for every large rectangle in
every update cycle." Checked against the real code — this doesn't match:

- No `countSplitRects()` exists in this codebase or in the plan's own source
  repo; the real function is `EncodeManager::computeNumRects()`
  (`EncodeManager.cxx:800`, declared `EncodeManager.h:83`).
- It does **not** enumerate sub-rects — it's closed-form arithmetic per rect
  (`numRects += ((w-1)/sw+1) * ((h-1)/sh+1)`), O(1), no pixel access.
- Called at most twice per outgoing update (`EncodeManager.cxx:493-494`,
  `:533`) over the region's rect list (tens of rects, not thousands) — to
  size `writeFramebufferUpdateStart(nRects)`. Not called repeatedly per rect.
- The actual per-pixel work happens once, in `writeRects()`
  (`EncodeManager.cxx:1030`) → `writeSubRect()` per piece — already
  non-redundant within an update. Across updates, dirty-rect boundaries
  rarely repeat exactly, so a cross-frame cache would have a low hit rate
  while adding real cost (hashing, storage, invalidation).

**Recommendation:** skip this one. If you want to confirm rather than take
this on faith, profile `computeNumRects()` under `perf` during a normal
session — it should not register as measurable.

### 6.3 Opt #5 — real RLE cost heuristic — ✅ DONE (Phase C)

Implemented in `531f75d5` as `common/rfb/opt/RLEHeuristic.h`. The
always-true condition described below is upstream code, present in
`master` and at the base `f9ccf87c`; `bec6c441` duplicated it into the
worker-thread path, which is why both sites had to change together.
Worth reporting upstream independently of this branch. Design record
follows.

**File:** `common/rfb/opt/RLEHeuristic.h` (header-only, no `.cxx` needed)

`RectInfo` (`EncodeManager.cxx:113-116`) has `int rleRuns`, incremented once
per colour transition in `analyseRect()` (`EncodeManager.cxx:1595`), bounded
`0 <= rleRuns <= area - 1`. The decision — duplicated verbatim at
`writeSubRect()` line **1149** and its worker-thread mirror
`encodeSubRect()` line **1239** — is:

```cpp
useRLE = info.rleRuns <= (rect.area() * 2);
```

**Since `rleRuns` can never exceed `area - 1`, this is always true** — not
"conservative"/"rarely selects RLE" as the plan claims, the opposite: `useRLE`
is unconditionally `true` for every rect that reaches this switch. Trace the
`switch (info.palette.size())` right below (1151-1169, and the 1241-1259
copy): `encoderBitmap` and `encoderIndexed` (the non-RLE variants) can never
be selected — dead code. Confirm with
`grep -n "useRLE" common/rfb/EncodeManager.cxx`.

**Build:**

```cpp
// RLEHeuristic.h
namespace rfb {
struct RectInfo;
// Real cost-based replacement for the (currently always-true) useRLE check.
// info.rleRuns is a transition count; true run count is rleRuns + 1.
// Average run length = area / (rleRuns + 1) — pick RLE only once runs are
// actually long enough to pay for their own overhead.
inline bool shouldUseRLE(const RectInfo& info, int area) {
  int trueRuns = info.rleRuns + 1;
  return area > trueRuns * 3 / 2;   // tunable — validate against real captures
}
}
```

**Integration:** replace both `EncodeManager.cxx:1149` and `:1239`
identically with `useRLE = shouldUseRLE(info, rect.area());` — they must
change together or the single-threaded and worker-thread paths diverge.
`#include <rfb/opt/RLEHeuristic.h>` in `EncodeManager.cxx`.

**Safe protocol-wise** — `encodingBitmap`/`encodingBitmapRLE` and
`encodingIndexed`/`encodingIndexedRLE` are both standard Tight sub-encodings
already understood by any client that supports one; this only changes which
correct encoding gets picked. What actually needs validation:

1. **Decoded pixels unchanged** — add a round-trip test (encode, decode,
   compare to source) for both branches. The non-RLE branches have
   presumably never run in production (they were dead code), so there could
   be a latent bug simply because nothing ever exercised them.
2. **Output size flat or better** vs. always-RLE on real captures (desktop,
   text, video) — since `useRLE` was always true before, verify the
   conditional doesn't pick worse encodings anywhere in the corpus.
3. New `lmpMisc/rleheuristic_test.cxx`: boundary cases — all-unique-colours
   (should pick non-RLE), long runs (should pick RLE), the exact `3/2`
   threshold boundary.

Budget real testing time for exercising `encoderBitmap`/`encoderIndexed` for
the first time, not just the heuristic arithmetic — that's the highest-risk
part of this item.

---

## 7. Deferred: adaptive hybrid encoder — content-aware region routing

**Sequencing: deliberately last.** This is scheduled *after* every phase in
`README.ai-implement.md` (0, A–L) completes. It depends on Phase 0 (round-trip harness), Phase A
(ordered-commit + worker machinery), and Phase J (video backend/session management); it benefits
from Phase K (HEVC/AV1 regions) and Phase D item 4 (quant-table cache). Analysis date 2026-07-28,
line numbers verified against `640356e1` — **re-check before patching, they will drift.**

### 7.1 The gap

TigerVNC is already content-adaptive *spatially*: `analyseRect()` classifies every ≤64K-pixel
subrect (solid → 1 px, 2-colour → mono filter, ≤256 colours → palette+zlib, photographic → JPEG;
switch at `EncodeManager.cxx:1151-1169`). But nothing is adaptive *temporally* — no code anywhere
tracks how a region behaves over time — and the H.264 mode is all-or-nothing: when the client
prefers encoding 50, the **entire framebuffer** becomes one full-screen video rect per update
(gate at `EncodeManager.cxx:473-485`, `fullRect` at `:538`), with no damage heuristic and no
per-region decision.

The pain case is mixed content: video playing in one window while text is edited in another.
Pure Tight turns the video window into a JPEG-rect firehose (CPU + bytes); pure H.264 makes all
text 4:2:0-smeared. A hybrid gets sharp lossless text *and* efficient motion simultaneously.

Prior art: RDP's mixed-mode graphics (MS-RDPEGFX) routes regions to different codecs; KasmVNC
does per-block change-frequency quality treatment; Chrome Remote Desktop streams whole-frame
VP8/9 with lossless refresh. Nothing in the TigerVNC lineage does region routing.

### 7.2 Why this is cheaper than it looks — the machinery already exists

| Enabler                   | Where                                                                                                                            | State                                                                                                                                                                                                                                                                                              |
| ------------------------- | -------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Multi-region H.264 decode | `H264Decoder.cxx:25` (`MAX_H264_INSTANCES 64`), `:124-133`                                                                       | The stock decoder already keeps up to 64 **per-rect** decode contexts keyed by rect geometry. Multi-region video is protocol-legal and stock-viewer-decodable today; the server just never sends more than one full-screen rect.                                                                   |
| Per-context reset flags   | `H264Decoder.cxx:40-43`, encoder mirror `H264Encoder.cxx:43-44`                                                                  | `resetContext=0x1` exists on the wire but the encoder never uses it (`H264Encoder.cxx:240` — `(void)resetContext;`). This is the tool for retiring a region's context cleanly.                                                                                                                     |
| Per-block change signal   | `ComparingUpdateTracker.cxx:158-236`                                                                                             | `compare()` already walks every damaged 64-px block every frame, for both Xvnc and x0vncserver (`VNCServerST::writeUpdate` `:892-931`). A churn counter is a few lines in a loop that already runs — the signal is nearly free. (~510 counter bytes per 1080p screen at one byte per 64×64 block.) |
| Content-class signal      | `writeSubRect` (`EncodeManager.cxx:1095-1179`)                                                                                   | `analyseRect`'s outcome (palette vs photographic) is computed per subrect anyway — it can be recorded per block at zero extra scan cost.                                                                                                                                                           |
| Exit cleanup              | `lossyRegion`/`pendingRefreshRegion` (`EncodeManager.cxx:855-861`), idle refresh (`:431-443`, `RecentChangeTimeout=50` at `:88`) | The lossless-refresh machinery that upgrades lossy areas when things go quiet already exists; a video region that cools down gets its sharp repaint through existing code.                                                                                                                         |
| Activity-model precedent  | `PollingManager` X4 work (dead behind XDamage, `XDesktop.cxx:230-232`)                                                           | The per-tile activity-weighting *idea* was already validated on this branch; the concept transfers, the code does not.                                                                                                                                                                             |
| CopyRect exclusion        | `ComparingUpdateTracker.cxx:77-79`                                                                                               | Copies are replayed into `oldFb`, not compared — so Xvnc scrolling via CopyRect naturally does not count as churn.                                                                                                                                                                                 |

### 7.3 Stage M1 — adaptive per-rect quality (no protocol change, stock-compatible)

Route by churn only, within the existing Tight/JPEG encoding. Any client that speaks Tight-JPEG
benefits; none can tell the difference.

1. **Churn map**: per-64×64-block `uint8` counters stored alongside `oldFb` in
   `ComparingUpdateTracker`; on block change `c = min(15, c+2)`, decay `c -= 1` per frame tick.
   Two thresholds for hysteresis (enter hot ≥ 6, exit < 2) so quality doesn't pump visibly.
2. **Application**: in `writeSubRect`/`encodeSubRect` (both — they must stay mirrored, same rule
   as the §6.3 fix), when a JPEG-selected rect lies mostly in hot blocks, drop its effective
   quality ~2 levels and force 4:2:0; static rects keep the client-requested quality.
   Hook: `prepareEncoders` sets per-connection quality once per update
   (`EncodeManager.cxx:734-741`); a per-rect override is a `setQualityLevel()` call around
   `writeRect` (it just stores ints — cheap) with restore after. Phase D item 4 (quant-table cache
   keyed by quality) must land first or this re-triggers the per-rect quant recompute cost.
3. **Cleanup**: nothing new — hot JPEG rects already enter `lossyRegion` (`:855-861`) and the
   existing idle refresh repaints them lossless when they cool.

### 7.4 Stage M2 — regional video contexts

1. **Region formation**: coalesce hot blocks into bounding boxes (row-scan blob merge is adequate
   at 30×17 grid granularity for 1080p). Stabilize aggressively: align out to 64 px, **expand
   eagerly, shrink lazily** (~1 s), cap concurrent regions at 2-4 by merging nearest pairs.
   Geometry stability is the whole game — every geometry change allocates a fresh decoder context
   and forces an IDR.
2. **The anti-misclassification device — require *photographic*, not just *hot***: scrolling text
   is high-churn but analyses as palette content. Gate video candidacy on churn **AND** the
   recorded `analyseRect` class (§7.2 row 4): only blocks that are both hot and photographic
   enter a video region. Scrolling code stays palette → stays Tight → stays sharp. This single
   rule kills the classic hybrid-encoder failure mode.
3. **Emission**: in `doUpdate`, replace the binary gate (`:473-485`): for each active motion
   region write a video rect (own `H264Encoder` instance per region, map rect→encoder), then
   `changed.assign_subtract(regions)` and fall through to normal `writeRects` for the rest.
   Cursor path unchanged. H.264 regions work with **stock viewers**; HEVC/AV1 regions (better
   ratio) need the in-tree client after Phase K.
4. **Context lifecycle**: on region exit — final frame, then lossless refresh via
   `pendingRefreshRegion`, then free the encoder. Use the currently-unused `resetContext` flag
   (§7.2 row 2) so the decoder can retire the context too; without that, region churn leaks
   decoder slots toward the 64 cap (`MAX_H264_INSTANCES`) and only `resetAllContexts` (a full
   video reset) reclaims them.
5. **Session limits**: each region is a hardware encode session. Consumer NVENC has historically
   capped concurrent sessions (single digits); VA-API contexts are cheaper but not free. The 2-4
   region cap is a hardware constraint, not just tidiness — Phase J's backend layer should own
   session accounting.
6. **Congestion interplay (open question)**: today's `Congestion` model measures per-update
   bursts bracketed by RTT-ping fences (`VNCSConnectionST.cxx:1078-1082`); steady video bitrate
   changes the traffic shape. Verify window behaviour under sustained streams before enabling by
   default; a video region that keeps the pipe constantly half-full may starve the Tight rects'
   burst headroom.

### 7.5 Risks (beyond the above)

- **Flapping** despite hysteresis (e.g. intermittent animation) → visible quality oscillation;
  tune thresholds against real workloads, not synthetic ones.
- **Double-machinery cost**: both the video and Tight paths active per frame; the win is bytes
  and *net* CPU, but the floor cost rises — measure on the small-update path (a 2-region setup
  must not slow pure-typing workloads).
- **Testing surface**: region lifecycle × codec × backend × client-capability is a real matrix;
  lean on the Phase 0 harness for the wire-level half.

### 7.6 Verification plan

- Classifier unit test (new `lmpMisc/` harness, standard pattern): synthetic damage sequences →
  expected region sets, hysteresis timing, photographic-gate behaviour.
- Round-trip harness extension: multi-rect video updates decode correctly; forced region churn
  past 64 geometries must not corrupt (context-exhaustion test).
- Live A/B on the video-in-window + typing workload: bytes/s, CPU, and text-sharpness screenshot
  compare vs pure-Tight and pure-H.264 modes. Success = strictly between the two on bytes/CPU
  with text sharpness equal to pure-Tight.

---

## Reproducing any of this

```bash
sudo ./lmpMisc/goPreReq.sh          # all build + test prerequisites
./lmpMisc/goCompile.sh --local      # server, Xvnc
./lmpMisc/goCompileViewer.sh --local
cmake --build "$(pwd)-build-viewer" --target fbperf -- -j"$(nproc)"
./lmpMisc/goRecordCapture.sh        # capture for decperf/encperf
./lmpMisc/goTestAll.sh              # everything; --bench adds the long runs
```

Paths derive from the checkout location — see `lmpMisc/common.sh`. Servers run
as `vncuser`, whose processes are cleared between runs.
