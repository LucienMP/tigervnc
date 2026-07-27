# TigerVNC next-round acceleration — implementation plan

Companion to `README.ai-todo.md` (outstanding work) and `README.copilot.md` (what was built and
measured). This file is the approved implementation plan for the next round of speedups, produced
by verifying `README.ai-todo.md` §6 against current code and auditing the codebase for hot spots
the plan missed. Goal: the highest real-world encode-throughput gains for stock clients.

Branch: `speedups-rebased`. Plan written: 2026-07-28, against HEAD `640356e1`.
**Re-check line numbers before patching — they will drift.**

## Context

**Verdicts on README.ai-todo.md §6 (all verified):**
- **§6.1 (single-pass solid detection): valid.** The two-phase block+pixel extend is real and has 6
  distinct redundant-scan sites (seed tile re-checked by `extendSolidAreaByBlock`; pixel-extend
  re-scans block-extend's perimeter; capping discards scanned pixels which `analyseRect` re-reads).
  Corrections: the FIXME at `EncodeManager.cxx:975-980` refers to the `SubRectMax*` capping, not
  the extend pair; `extendSolidAreaByBlock` (`:1387-1441`) grows down+right only;
  `extendSolidAreaByPixel` is `:1444-1487`.
- **§6.2 (split caching): correctly rejected** — stronger than stated: with LastRect clients
  (all modern ones) `computeNumRects()` is called **zero** times per update (`EncodeManager.cxx:486-494`).
- **§6.3 (RLE heuristic): valid.** `rleRuns` ≤ area−1 (single increment site `EncodeManager.cxx:1641`,
  charged to distinct pixels), so `useRLE = rleRuns <= area*2` at `:1149`/`:1239` is always true;
  `encoderBitmap`/`encoderIndexed` are dead code. The `analyseRect` bail path routes to
  `encoderFullColour`, so the bound holds regardless.

**Two structural findings README.ai-todo.md missed (bigger than §6):**
1. **The multi-threaded encoder never runs for real clients.** `writeRects`
   (`EncodeManager.cxx:1073-1092`) forces serial whenever Tight or ZRLE is active — and every stock
   viewer negotiates Tight. The branch's measured 2.33× @ 4 threads is unreachable in practice.
   Also: threads are spawned+joined per update (no pool), per-update `MemOutStream` allocation,
   default `nThreads = hardware_concurrency()/4`.
2. **pixman Region heap churn.** `core::Region` `new`s a `pixman_region16` per temporary
   (`common/core/Region.cxx:37,43,49`). A full-screen change costs ~510 alloc+union pairs in
   `ComparingUpdateTracker::compare()` (`:230-231`), `vncAddChanged` unions per-rect
   (`vncExtInit.cc:438-446`), and `EncodeManager::startRect` does 2-3 region ops **per sub-rect**
   (`:855-861`, mirrored in `commitSubRect` `:1302-1306`) — hundreds to >1000 mallocs+pixman ops
   per frame of pure bookkeeping.

Scope confirmed: **all four work streams** (A–D below), harness first.

---

## Phase 0 — Round-trip verification harness (prerequisite for A and C)

encperf does **not** validate its own output — its `SConn` writes to a discarding `DummyOutStream`
(`tests/perf/encperf.cxx:155-179, 322-327`). Streams A and C.2 change wire behaviour, so build this first.

- Extend encperf (or add `tests/perf/transcodeperf.cxx`): feed `SConn` output into a second
  `CConnection` decoding into a shadow framebuffer; pixel-compare against the encode-source `pb`
  after each update. encperf's `CConn` (`:191-199`, `setState(RFBSTATE_NORMAL)`) shows the pattern.
- Two modes: JPEG on (compare lossless rects only) and quality unset (all full-colour through
  zlib Tight — harshest stream-discipline test). Multiple updates per run; cross the
  serial/parallel gate; include a mid-run compressLevel change.
- Wire into `lmpMisc/goTestAll.sh`.

## Phase A — Parallel Tight encoding (highest impact, ~2× on multicore)

Design: **per-worker zlib stream ownership** (protocol-verified). The Tight control byte declares
streamId (bits 4-5) per rect and filter/stream are independent; TigerVNC's decoder derives
everything per-rect (`TightDecoder.cxx:419`), as do TightVNC/TurboVNC/noVNC. JPEG/solid rects and
<12-byte payloads bypass zlib entirely. No reset bits needed: bind each `TightEncoder` instance to
one stream ID for the connection's lifetime — main set → stream 0, worker *i* → stream *i*+1.
Serial-path updates only use the main set, so serial/parallel mixing stays consistent.
Wire-order correctness already holds: workers claim monotonically increasing subrect indices via
`nextIdx.fetch_add` and commit is in index order, so each stream's bytes appear in compression order.

1. **`TightEncoder` fixed-stream mode** — `TightEncoder.h:67`: add `int fixedStreamId = -1` +
   `setStreamId()`. At `TightEncoder.cxx:169` (copy→0), `:291` (mono→1), `:374` (indexed→2):
   use `fixedStreamId` when ≥ 0. `getZlibOutStream()` already applies per-call compression levels
   (mid-stream level switches are handled by `ZlibOutStream::checkCompressionLevel`'s
   `Z_SYNC_FLUSH + deflateParams`, `common/rdr/ZlibOutStream.cxx:150-177`).
2. **`EncodeManager` wiring** — ctor (`:218-227`): bind stream IDs when `nThreads > 1`.
   Gate (`:1073-1092`): only `encoderZRLE` forces serial (ZRLE's wire format has no stream IDs or
   reset flags — it stays serial permanently). `writeRectsParallel` (`:1312-1359`): cap workers at 3
   when Tight is active (4 streams total incl. main thread); comment the ordering invariant at the
   `fetch_add` loop — it is load-bearing.
3. **Structural fixes (separable commit, helps all encoders)** — persistent thread pool replacing
   per-update spawn/join (`:1343-1351`; cv + generation counter, shutdown in dtor `:246-257`);
   hoist `results`/`buffers` (`:1320-1323`) to grow-only members reused via `MemOutStream::clear()`;
   min-work gate `subRects.size() < 2*nThreads` → serial; measure whether auto `nThreads` should
   become `min(4, hw/2)` for the Tight path.
4. **Risks to encode in comments/tests**: worker exception mid-update must tear down the connection
   (it does — don't catch-and-continue); expected compression-ratio cost of stream striping is low
   single-digit % on zlib bytes (acceptance: < 5% ratio regression on the text-heavy capture).
5. *(Fleet amendment)* Many-core EPYC/TR/Xeon: the 4-Tight-stream cap limits zlib workers to 4,
   but workers 5..N can take **JPEG/solid rects only** (no zlib stream constraint) — the hybrid
   deferred from v1 becomes the many-core follow-up. Revisit `nThreads` auto (`hw/4` = 24 threads
   on a 96-core EPYC — cap sensibly, e.g. 4 zlib + up-to-4 JPEG workers).

## Phase B — Region/pixman churn

1. `common/core/Region.{h,cxx}`: store `pixman_region16_t` **by value** (drop the `new` at
   `Region.cxx:37,43,49`) — removes one malloc/free from every temporary in the update path.
2. Add a bulk constructor/assign backed by `pixman_region_init_rects` (single validated merge),
   e.g. `Region(const Rect* rects, size_t n)`.
3. Convert the three churn sites:
   - `ComparingUpdateTracker.cxx:230-231`: accumulate changed-block rects in a vector; one bulk
     assign per `compare()`. (Optional micro-fix while there: the per-row 32-byte `memcmp` crop
     ladders at `:188`/`:216`.)
   - `vncExtInit.cc:438-446` (`vncAddChanged`): one bulk region instead of per-rect unions.
   - `EncodeManager.cxx:855-861` + `:1302-1306`: batch `lossyRegion`/`pendingRefreshRegion`
     updates per update (collect rects during `writeRects`, apply once) instead of per sub-rect.
4. Validate with the existing ctest unit suite + encperf CPU numbers.

## Phase C — README §6 items (new `common/rfb/opt/` directory)

Register new `.cxx` as plain `rfbserver` sources in `common/rfb/CMakeLists.txt`; no `-mavx2` needed
when only calling existing `EncodeManagerSIMD.h` entry points (`avx2_checkSolid32`, `avx2_runLength32`).

1. **C.1 `opt/SolidRegion.{h,cxx}`** — `findMaxSolidRect()` per README.ai-todo.md §6.1 sketch
   (seed row's maximal run fixes candidate width → row-at-a-time extend, one `checkSolidTile`-
   equivalent per row → width narrowing reusing row results; no pixel visited twice). Integration:
   replace the `extendSolidAreaByBlock`/`ByPixel` calls inside `findSolidRect`
   (`EncodeManager.cxx:960`, `:972`); keep the 16×16 seed loop, `SubRectMax*` capping, emission,
   and recursion untouched. `checkSolidTile` is private to EncodeManager — replicate the small bpp
   dispatch in `SolidRegion.cxx` calling the public AVX2 entry points with scalar fallback.
   Test: `lmpMisc/solidregion_test.cxx` — randomized equivalence vs. the current pair (thousands of
   trials) + timing on (a) full-screen solid, (b) small solid in a large search rect.
2. **C.2 `opt/RLEHeuristic.h`** (header-only) — `shouldUseRLE(info, area)` = `area > (rleRuns+1)*3/2`
   (tunable). Replace `EncodeManager.cxx:1149` and `:1239` **identically** (serial + worker paths
   must match). Highest-risk part: `encoderBitmap`/`encoderIndexed` have never run in production —
   Phase 0's round-trip harness must cover both branches; verify output size flat-or-better vs.
   always-RLE on the captures. Test: `lmpMisc/rleheuristic_test.cxx` (boundary cases).

## Phase D — Tight encode-side SIMD

The decode mirror (V3) measured 4.68×; the encode side is still scalar.

1. `TightEncoder.cxx:325-360` (`writeMonoRect`): AVX2 bit-packing of the 2-colour filter output.
   New entry point in a `TightEncoderSIMD.cxx` compiled with `-mavx2`
   (`common/rfb/CMakeLists.txt` per-source flag pattern at `:34-35`), runtime-guarded like
   `checkSolidTile` (`__builtin_cpu_supports("avx2")`, 32bpp fast path).
   *(Fleet amendment)* On AVX-512 hosts this gains the Phase I `avx512_monoPack32` tier — the
   bitmap falls directly out of `vpcmpeqd` k-masks; AVX2 remains the consumer-Intel/Zen2-3 path.
2. `TightEncoder.cxx:407-418` (`writeIndexedRect`): replace per-pixel `zos->writeU8` +
   `palette.lookup()`-per-colour-change with chunked index-buffer generation (small direct-mapped
   colour→index cache in front of the hash walk), then bulk `writeBytes`.
   *(Fleet amendment)* Gains the Phase I `avx512_indexRemap32` tier for palettes ≤ 16.
3. Optional adjunct if profiling shows it: defer `Palette::insert`'s insertion sort
   (`common/rfb/Palette.h`) — up to 256 element moves per insert, called once per colour run in
   `analyseRect`; sort once at the end instead.
4. *(From follow-up analysis)* Hoist `JpegCompressor` per-rect setup: `rowPointer` `new[]` per rect
   (`JpegCompressor.cxx:313`) becomes a reusable member; cache quantization tables so
   `jpeg_set_defaults`/`jpeg_set_quality` (`:283-291`) only recompute on a quality change.
5. *(From follow-up analysis)* Raise the split cap for JPEG-selected regions
   (`SubRectMaxArea = 65536` → try 256 K; TurboVNC uses much larger blocks) — fewer per-rect fixed
   costs (JFIF table emission, rect headers, payload copy at `TightEncoder.cxx:278-279`). Pick by
   measurement; balance against Phase A's parallelism grain.
6. Test: `lmpMisc/tightenc_test.cxx` following the `tightpal_test.cxx` pattern (scalar reference
   vs. SIMD, randomized trials, before/after timing).

---

# Phases E–H — follow-up analysis (2026-07-28)

Second analysis round, looking specifically at 3rd-party libraries, CPU instructions, different
encoders, and GPU abilities. Hardware context (measured on this machine): **Ryzen 5 PRO 2400G**
(Zen1 4C/8T — AVX2/BMI2/SHA_NI, **no AVX-512**; AVX2 executes as 2×128-bit, so memory-lean
algorithms beat wider vectors), GPUs **RX 6400** (renderD128, no encode engine) and **Vega 11**
(renderD129, VA-API H.264/HEVC `EncSlice` — usable, currently unused).

## Phase E — Hardware H.264 encode via `h264_vaapi` on the Vega 11

> **Fleet note:** subsumed by Phase J below — these steps survive as the VA-API leg of the
> two-backend design, and step 1's single-pass conversion applies to the software fallback too.

Current `H264Encoder` (`common/rfb/H264Encoder.cxx`) is software libx264 ultrafast with
`thread_count=1`, runs on the main event thread, and does two full-frame conversion passes first:
`rgbFromBuffer` BGRX→RGB24 (`:178-179`) then `sws_scale` RGB24→YUV420P with pointless
`SWS_BICUBIC` (`:181-192`) — ~16 MB memory traffic per 1080p frame before the codec runs.
`setQualityLevel()` is dead code (CRF stuck at 25; `H264Encoder` is not an `Encoder` subclass so
`EncodeManager.cxx:734-741` never reaches it). The idle lossless-refresh timer re-encodes the whole
screen with Tight over a live video stream (`EncodeManager.cxx:551` → `:422-443`).

**Zero new link-time dependencies**: `av_hwdevice_ctx_create`/`AVHWFramesContext` are in libavutil
(already linked); `h264_vaapi` resolves at runtime by name.

1. Single-pass conversion: feed `pb->getBuffer()` straight to swscale as `AV_PIX_FMT_BGR0`
   (`srcStride = stride*4`), target NV12, `SWS_POINT`. Delete `rgbBuf`. Wins even without VAAPI.
2. VAAPI backend: `av_hwdevice_ctx_create(AV_HWDEVICE_TYPE_VAAPI, <node>)` +
   `av_hwframe_transfer_data` + `avcodec_find_encoder_by_name("h264_vaapi")`, runtime fallback to
   libx264. Add a device-pinning parameter — the existing `VaapiJpegBackend` probe takes the
   *first* render node (`:313-368`), wrong here since renderD128 cannot encode; require an H.264
   `EncSlice` entrypoint (which `vaapiLogCapabilities()` `:651-727` already probes, then ignores).
3. Wire `setQualityLevel` → CRF/QP; suppress the idle full-screen Tight refresh while H.264 active.
4. x264 fallback: `thread_count > 1` (sliced threads are latency-free with `tune=zerolatency` +
   `slices=8` already set).

Expected: encode CPU for motion content near zero (hardware); 1080p HW encode ≈ 1-3 ms vs ~10+ ms
software on Zen1; the conversion fix alone removes ~40% of the non-codec cost. HEVC via the same
plumbing is a later in-tree-viewer option (Vega 11 supports it; stock viewers don't).

## Phase F — Event-driven updates: remove the fixed 8–16 ms tick latency

Damage arms the frame clock with an **8 ms** first tick (`VNCServerST.cxx:866`), then free-runs at
16 ms (`1000/60` integer division — effectively 62.5 Hz, `:715`). Capture → compare → encode →
socket write for all clients run synchronously inside that timer callback on the main thread
(`:892-931`); overruns silently drop ticks (`common/core/Timer.cxx:139`). Smaller stalls: the
buffered-data congestion branch arms no retry timer (`VNCSConnectionST.cxx:898-922`), and
`FdOutStream::writeFd` does a zero-timeout `select()` before every `send`
(`common/rdr/FdOutStream.cxx:98-146`).

1. Cold-damage fast path: when the frame clock is idle, fire the first update immediately
   (`start(0)`), then pace at the frame interval — ~8 ms off every first-frame-after-idle
   interaction at zero throughput cost.
2. Microsecond timer arithmetic (16.67 ms, not 16).
3. Arm the congestion retry timer in the buffered-data branch; drop the redundant `select()`.
4. (Larger; pairs with Phase A's pool) move encode+write off the event thread so a slow encode
   cannot block X event / socket servicing — the frame tick then only captures + compares.

Expected: ~8 ms mean / 16 ms worst-case latency removed on interactive input; no silent frame-rate
halving when encode overruns the tick.

## Phase G — x0vncserver capture: eliminate per-rect X round-trips

Beyond the roadmap's X6: `ShmImage::get` (`unix/x0vncserver/Image.cxx:317-327`) uses SHM **only**
when a rect covers > ¼ of the screen (then grabs the *entire* screen); every smaller rect goes
through **`XGetSubImage` — a synchronous X protocol round-trip per damaged rect, inside the frame
tick** (`XPixelBuffer::grabRegion` loops per rect, `XPixelBuffer.cxx:77-85`). Typing/UI workloads
with N small damage rects pay N round-trips per frame.

1. Per-rect `XShmGetImage` into a scratch SHM segment (or grab the damage region's bounding box in
   one SHM call when rects are clustered) — retire the protocol-copy path.
2. Retire/raise the ¼-screen full-grab heuristic once small grabs are SHM.
3. Then X6 (two SHM images, capture N+1 while encoding N) actually pays off — capture and encode
   currently serialize inside the 16 ms tick.

Expected: removes N × (X server RTT) per update on the x0vncserver path; shrinks Phase F's
per-tick critical section.

## Phase H — zstd for the zlib-carried Tight payload; zlib level sweep for stock clients

Default sessions run zlib levels 3/3/2 (idx/mono/raw — `TightEncoder.cxx:52-63`) and pay a
`Z_SYNC_FLUSH` per rect (`flushZlibOutStream`, `:263-275`). System libz is already zlib-ng in
compat mode, so "switch to zlib-ng" is done. Remaining wins:

1. **Cheap, in-protocol**: benchmark zlib level 1 vs 2/3 with encperf (`CPU time` vs `Ratio`) —
   zlib-ng level 1 is very fast; on LAN the ratio loss is irrelevant. Optionally auto-select by
   bottleneck using data the server already has (`Congestion` RTT/window vs measured encode time).
2. **Bigger, custom encoding**: both ends build from this tree — add a negotiated Tight-Zstd
   variant (new encoding number, per-connection `ZSTD_CCtx` streaming, level 1-3; ~3-6× faster
   than zlib at equal-or-better ratio; block flush far cheaper than `Z_SYNC_FLUSH`). Falls back to
   standard Tight for foreign clients. New dependency: libzstd. Matches the "custom client"
   direction `README.ai-todo.md` §3 already contemplates.

## Considered and rejected (local Ryzen box only)

> **Fleet note:** the first three verdicts are conditional on the local hardware and are
> **superseded by Phases I–L** when fleet hardware is in play (AVX-512 → Phase I; GPU JPEG →
> Phase L; AV1 → Phases J/K).

- **AVX-512 / wider SIMD**: this CPU lacks it (Zen1). Existing AVX2 targeting is correct locally.
- **GPU JPEG**: no JPEG entrypoint on either local GPU (`README.ai-todo.md` §2.1).
- **AV1**: no capable local hardware; software AV1 too slow for realtime on 4C/8T.
- **WebP**: encode slower than libjpeg-turbo — wrong direction for encode time (unconditional).
- **Viewer-side VAAPI decode**: slice threading already gave 2.02×; hwaccel adds a GPU→CPU
  readback plus the existing RGB swscale pass — likely a wash. Revisit only if the viewer machine
  becomes the bottleneck.

---

# Phases I–L — hardware-portability addendum (2026-07-28)

Assumption change: design not just for the local box but for a fleet — **NVIDIA GTX 1080 Ti →
RTX 5090, modern AMD GPUs, Intel Arc; Xeon (Skylake-SP → current), EPYC/Threadripper, Intel
consumer i9 up to current gen**. All hardware-specific paths must keep probe + graceful-fallback
structure (the `JpegGpuStrict` precedent) so unsupported hosts fall back silently.

## Capability facts the phases build on

**CPU ISA** (all gains runtime-dispatched; binaries stay portable):

| Feature | Available on | NOT available on |
|---|---|---|
| AVX2 | entire fleet | — |
| AVX-512 F/BW/VL/DQ | Xeon Skylake-SP+, EPYC/TR Zen4+, Ryzen 7000+ | **all Intel consumer 12th-gen+ (fused off, incl. current i9/Core Ultra)**, Zen1–3 |
| AVX-512 VBMI/VBMI2/GFNI/VAES | Xeon Ice Lake+, Zen4+ | Skylake/Cascade Lake Xeon |
| GFNI (VEX 128/256-bit) | Intel consumer 11th-gen+/E-cores, Zen4+ | older |
| Fast PEXT/PDEP (BMI2) | Intel Haswell+, Zen3+ | **Zen1/2 (microcoded — gate by family, not CPUID flag)** |
| AMX | Xeon Sapphire Rapids+ | rejected — matrix-multiply only |

Caution: 512-bit-heavy code on Skylake/Cascade Lake Xeon triggers license-based downclocking —
default the 512-bit paths to Ice-Lake+/Zen4+ (or parameterize); old Xeons keep AVX2.

**GPU encode** (all reachable through the already-linked ffmpeg API by encoder name — no new
link-time deps for NVENC/VA-API; nvJPEG needs the CUDA runtime `FindNvJpeg.cmake` already locates):

| GPU | H.264 | HEVC | AV1 enc | JPEG | Notes |
|---|---|---|---|---|---|
| GTX 1080 Ti (Pascal) | ✓ (+YUV444) | ✓ | – | nvJPEG | 2 NVENC engines |
| RTX 20/30 (Turing/Ampere) | ✓ | ✓ | – | nvJPEG | quality jump at Turing |
| RTX 40 (Ada) | ✓ | ✓ | ✓ | nvJPEG | dual NVENC on upper SKUs |
| RTX 5090 (Blackwell) | ✓ +4:2:2 | ✓ +4:2:2 | ✓ (UHQ) | nvJPEG | 3 NVENC engines |
| Intel Arc A/B | ✓ | ✓ | ✓ | **✓ VA-API `EncPicture`** | existing `VaapiJpegBackend` engages **unchanged** |
| AMD RDNA2 | ✓ | ✓ | – | – | VA-API |
| AMD RDNA3/4 | ✓ | ✓ | ✓ | – | VA-API |

Two backends cover everything on Linux: **NVENC** (`*_nvenc`) and **VA-API** (`*_vaapi`, AMD +
Intel); QSV adds nothing VA-API doesn't give on Arc. Bonus: NVENC accepts BGRA system-memory
frames directly (`AV_PIX_FMT_BGR0`) — the NVIDIA path needs **no pixel conversion at all**.

### Performance characteristics — which format when

The four formats split into two families with opposite cost models. The **video codecs**
(H.264/HEVC/AV1) encode the *whole frame* every update and exploit temporal redundancy with
inter-prediction — unbeatable for full-motion content, wasteful for a 40×12 px cursor blink.
**JPEG** is intra-only and per-rect: it encodes *only the damaged rects*, carries no temporal
state, and slots into the existing Tight update model unchanged. For a mostly-static desktop the
rect family usually wins on total bytes *and* CPU; for video playback or window dragging the video
family wins decisively.

- **H.264** — the latency/compatibility workhorse. Fastest hardware encode of the three
  (~1-3 ms/1080p frame on any listed GPU), lowest client decode cost (hw decode everywhere,
  cheap software fallback), and the only one a *stock* TigerVNC viewer already decodes
  (encoding 50). Worst compression ratio of the three — typically fine on LAN, first to saturate
  a WAN link. NVENC's YUV444 profile removes chroma-smeared text at ~30-50% more bitrate.
  Pick it for lowest interactive latency and any-client compatibility.

- **HEVC** — same engines, ~30-40% fewer bits at equal quality. Encode speed on NVENC/VCN is
  near-identical to H.264 (dedicated silicon, not a preset knob), so on bandwidth-constrained
  links it is nearly free ratio — but only for the in-tree client (encoding 51), and client
  decode is heavier if the viewer machine lacks hardware HEVC decode. Pick it when the link, not
  the encoder, is the bottleneck.

- **AV1** — best ratio (another ~20-30% under HEVC) and, uniquely, **screen-content coding tools**:
  palette mode and intra block copy are purpose-built for flat colours, sharp edges, and repeated
  glyphs — exactly desktop content, where AV1's advantage widens well beyond the headline
  percentages. Hardware encode only on the newest gens (Ada/Blackwell/Arc/RDNA3+), with encode
  latency slightly above H.264 on the same silicon but still comfortably realtime. Client decode
  via dav1d is fast but the most CPU-expensive of the three in software. Pick it for WAN/limited
  bandwidth and text-heavy screens when both ends support it — it's the quality-per-bit ceiling.

- **JPEG (nvJPEG / VA-API `EncPicture`)** — not a video competitor but a Tight-path accelerator.
  Benefits: no keyframes, no temporal drift, no reset logic, partial-screen updates for free, and
  **zero client-side change** (any Tight-JPEG client decodes it). The GPU win is *throughput*, not
  ratio — batching many rects amortizes the PCIe upload/download round-trip that makes single-rect
  GPU JPEG *slower* than libjpeg-turbo (the batch-threshold rationale at `JpegGpuBackend.h:20-25`).
  Offloading it frees CPU for the zlib/palette rects that can't be offloaded. Pick it to cut CPU
  on the normal desktop path without touching latency semantics or client compatibility.

Backend note: NVENC and VA-API both fully offload, but NVENC's rate-control quality per bit is
generally ahead (especially Turing+), its capability matrix is uniform per generation, and it
skips input conversion entirely (BGRA direct); VA-API quality and feature support vary by
vendor/driver (radeonsi vs iHD), which is why every VA-API path needs the probe-and-fallback
structure rather than assumptions.

**In-tree facts (verified):**
- `NvJpegBackend.cxx` is a **complete** nvJPEG encoder (`:36-267`) — but `createJpegGpuBackend()`
  has **zero callers**; the whole GPU-JPEG subsystem (nvJPEG *and* VA-API) is compiled-in dead
  code. The real work is EncodeManager wiring, not the backends.
- The H.264 rect format `[U32 len][U32 flags][payload]` is codec-agnostic; codec identity is
  hardcoded in exactly 4 places (`H264LibavDecoderContext.cxx:53`, `H264Encoder.cxx:53-55,109-113`,
  `encodings.cxx:39,54`) plus the `createContext(rect)` signature (`H264DecoderContext.cxx:36-44`
  — which also has a fall-off-the-end missing-return bug to fix while there).
- **Rect encoding numbers must be ≤ 255**: `DecodeManager.h:64` indexes a flat
  `decoders[encodingMax+1]` array. 51/52 are free → HEVC=51, AV1=52. The `0x574d56xx` vendor tags
  in `encodings.h:66-68` are pseudo-encodings only — unusable for rects.
- SIMD infra gaps to fix when adding a tier: **no arch guard** (`-mavx2` is set for all GNU/Clang
  targets — ARM cross-compile is broken today); no central CPU-feature helper (7 inline
  `__builtin_cpu_supports` sites; `PixelFormat.cxx:450-459` is the only 2-tier site and the model
  to copy); MSVC call sites unguarded (latent).

## Phase I — AVX-512 SIMD tier (server CPUs + Zen4/5)

New TUs `common/rfb/EncodeManagerAVX512.cxx` (+ `PixelFormatAVX512.cxx`), per-source
`COMPILE_FLAGS "-mavx512f -mavx512bw -mavx512vl"` following the `common/rfb/CMakeLists.txt:28-37`
pattern; plain-pointer signatures in headers only (existing discipline); dispatch via
`__builtin_cpu_supports("avx512bw")` + an Ice-Lake+/Zen4+ gate for 512-bit-width paths.

Entry points, in value order:
1. `avx512_monoPack32` — **the standout win**: `vpcmpeqd` writes its result as a k-mask, so the
   Tight mono (2-colour) bitmap falls out of the compare itself — 16 pixels → 16 bitmap bits per
   instruction, `kunpck` assembles 64-bit rows. Replaces the whole scalar bit-pack loop in
   `writeMonoRect` (Phase D item 1's AVX-512 tier).
2. `avx512_checkSolid32` / `avx512_runLength32` — 16 px/iteration (2× AVX2), masked tails kill the
   scalar epilogues; drop-in third tier at the `EncodeManager.cxx:1572/:1603` dispatch sites.
3. `avx512_indexRemap32` — palette ≤ 16: broadcast-compare each palette entry, accumulate index
   masks; feeds Phase D item 2 with a vector colour→index path.
4. `avx512_bufferFromBuffer888` — third tier at `PixelFormat.cxx:450-459`.

Infra in the same commit: wrap all SIMD TU registration in
`if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i[3-6]86")` (fixes the existing ARM break);
optionally a tiny `core::cpuFeatures()` helper consolidating the 7 dispatch sites. Optional niche:
GFNI 8×8 bit-transpose for mono packing on AVX2-only consumer Intel — only if profiling shows
`writeMonoRect` still hot there. Skip AMX.

Test: extend `lmpMisc/encsimd_test.cxx` with the AVX-512 entry points (runtime-skip when the host
lacks them so the suite stays green on the Ryzen box); correctness vs scalar + AVX2 references.

## Phase J — Unified hardware video-encode backend (generalizes Phase E)

Phase E's VAAPI-only design becomes a two-backend matrix behind one parameter pair, following the
`JpegGpuMode` precedent (`JpegGpuBackend.cxx:38-62`):
- `VideoBackend` = `auto|nvenc|vaapi|software` (auto: nvenc → vaapi → software) and
  `VideoDevice` = CUDA index or DRM node (fills the device-selection gap both existing GPU
  backends have).
- Per backend: NVENC — `avcodec_find_encoder_by_name("h264_nvenc")`, feed `AV_PIX_FMT_BGR0`
  frames directly (zero conversion); VAAPI — Phase E as designed (single-pass swscale→NV12,
  `av_hwdevice_ctx_create`, `AVHWFramesContext`).
- Per-encoder option mapping table (x264 `crf` / nvenc `rc+cq` / vaapi `qp`) — `av_opt_set` on an
  unknown key silently no-ops, so the shared quality knob must translate per backend; this is
  where the currently-dead `setQualityLevel` gets wired for all three.
- Keyframe forcing via `pict_type = AV_PICTURE_TYPE_I` works across all backends (keep).
- Multi-NVENC engines (Ada dual, Blackwell triple): used automatically across multiple
  clients/sessions; per-frame band-split across engines is future/experimental only.

## Phase K — HEVC (51) and AV1 (52) for the in-tree client + 4:4:4 mode

Wire format unchanged. Server: generalize `H264Encoder` into a codec-table-driven `VideoEncoder`
({encoding#, `AVCodecID`, encoder-name preference list, option mapping}) — touch points are the
`encodingH264` switches at `EncodeManager.cxx:231, 373-374, 479-482, 516-560, 609`. Client: thread
a codec ID through `H264DecoderContext::createContext` (fix its missing-return bug), register at
`Decoder.cxx:71-110`, `parameters.cxx:116-131`, `OptionsDialog.cxx:388-390`. Foreign clients never
advertise 51/52, so interop is safe by negotiation.

- **HEVC**: hardware encode on the *entire* GPU fleet incl. GTX 1080 Ti; ~30-40% better ratio than
  H.264 at the same cost once Phase J exists (same backends, different name string).
- **AV1**: hardware on Ada/Blackwell/Arc/RDNA3+; on many-core EPYC/Threadripper, **software
  SVT-AV1** (`libsvtav1`, preset 10-13) is realtime at 1080p+ and its **screen-content tools
  (palette mode) are ideal for desktop text**. Decode via dav1d (`libdav1d`, `av1` fallback).
  Absorbs/supersedes `README.copilot.md` Phase 3b (`Av1AccelMode` sketch at `:580`).
- **4:4:4 chroma option** (`Video444` param): NVENC H.264/HEVC YUV444 profiles (Pascal+) fix
  chroma-smeared text in 4:2:0 video mode; VA-API 444 support is spotty → capability-probe, fall
  back to 4:2:0. Blackwell's 4:2:2 is the middle ground when present.

## Phase L — Wire up GPU JPEG (nvJPEG on NVIDIA; existing VA-API backend on Intel Arc)

The backends exist; nothing calls them. Work:
1. Batch collection in EncodeManager: during the subrect loop, defer JPEG-selected rects into a
   `JpegBatchItem` list (`JpegGpuBackend.h:46-51`), GPU-encode as one `encodeBatch()` while the
   CPU path handles the other rects, then commit in rect order — structurally rides Phase A's
   per-subrect `MemOutStream` + ordered-commit machinery (the GPU batch is "another worker").
   Engage only above a minimum batch size (rationale documented at `JpegGpuBackend.h:20-25`).
2. Fix `NvJpegBackend.cxx:238,247` per-item `cudaStreamSynchronize` → one sync per batch (the
   current code serializes the batch, defeating its own overlap design), and the partial-failure
   early-returns at `:212,216`.
3. Device pinning: reuse Phase J's `VideoDevice` / add `JpegGpuDevice` (nvJPEG is hardcoded to
   CUDA device 0 at `:95`; the VAAPI probe takes the first node at `VaapiJpegBackend.cxx:321-355`).
4. On Intel Arc/iGPU the **existing** `VaapiJpegBackend` becomes live hardware with zero backend
   changes — `README.ai-todo.md` §2.1's "blocked on hardware" is AMD-specific, not universal.

## Rejected for the fleet

- **AMX**: nothing in this pipeline is a matrix multiply.
- **QSV as a third backend**: VA-API already drives Arc on Linux.
- **NVFBC capture**: driver-locked to professional SKUs; not portable.
- **Zero-copy hw-decode presentation in the viewer**: the viewer is pure FLTK + XShm/XRender with
  no GL/EGL/Vulkan anywhere (`Surface_X11.cxx`, `PlatformPixelBuffer.cxx`) — DMA-BUF→EGLImage
  presentation means introducing a GL windowing layer first. Revisit only if viewer CPU becomes
  the bottleneck at 4K/AV1.

---

## Implementation order & conventions

Phase 0 (harness) first, always. Then by use case:
- H.264/video path the priority → **E/J** next (independent of A–D; J requires NVIDIA/Intel
  hardware to validate its non-VAAPI legs — E's VAAPI leg is testable locally on the Vega 11).
- Interactive Tight desktops the priority → **A** → **F** → **G** → **B** → **C** → **D**.
- **H.1** (zlib level sweep) is a one-day measurement any time; **H.2** (zstd) is its own phase
  after the harness exists.
- **I–L** (fleet phases) need matching hardware to measure: I needs an AVX-512 machine
  (correctness still testable locally via the runtime-skip harness), J/K/L need the target GPUs.
  K's SVT-AV1 software leg needs a many-core box. Sequence them when that hardware is available;
  build-and-fallback correctness can land earlier since every path probes and degrades gracefully.

Each phase is a separate commit (or two where marked separable), `a211ea84`-style messages:
randomized-correctness trial counts + measured before/after timing in the commit body. New lmpMisc
tests must be added to **both** hardcoded lists: `goSimdTest.sh` `TESTS=(...)` and `goTestAll.sh`
suite 1.

## Verification

- Build: `./lmpMisc/goCompileOnly.sh` per change; `./lmpMisc/goCompile.sh --local` before end-to-end.
- Unit: `./lmpMisc/goSimdTest.sh` (incl. new tests), ctest suite.
- End-to-end: `./lmpMisc/goTestAll.sh` — baseline is 10 pass / 0 fail / 1 skip; must not regress.
- Perf: encperf with `$BUILD_DIR/capture-normal.rfb` (`.encargs` sidecar:
  `-width 1280 -height 1024 -format rgb888`; regenerate via `goRecordCapture.sh` if missing).
  Record `CPU time (encoding)` + `Ratio` before/after each phase; for Phase A run
  `EncodeThreads=1/2/4` and require scaling comparable to the stateless 2.33× with < 5% ratio loss.
- Round-trip: Phase 0 harness green after every phase (it is the stream-discipline and
  never-before-run-encoder safety net).
- Live: `goRunLocalServer.sh` + `goRunViewer.sh` (stock viewer defaults exercise threaded Tight
  decode against the new stream usage): scroll text, drag windows; no decode errors/artifacts.
- Phase E: live run pinned to `renderD129`, `vainfo` confirming the profile, `radeontop` confirming
  VCN engine load; verify the libx264 fallback still works with VAAPI unavailable.
- Phase F: measure damage-to-first-byte with a timestamped `xrefresh` + packet capture
  before/after.
- Phase I: `encsimd_test` extended (runtime-skips on non-AVX-512 hosts); encperf on an AVX-512
  machine; `goTestAll.sh` stays green on the Ryzen box.
- Phases J/K: Phase 0 round-trip harness per codec/backend (encode→decode→compare, keyframe-reset
  and mid-stream quality-change cases); live viewer test per GPU vendor; `vainfo` /
  `nvidia-smi encoder.stats` to confirm hardware sessions; encperf ratio + CPU columns.
- Phase L: batch path A/B against libjpeg-turbo on the same capture; round-trip harness with JPEG
  tolerance mode.

## Documentation updates (same branch, end of work)

Update `README.ai-todo.md`: mark §6.2 resolved-rejected; fix §6.1's line/FIXME attributions (above);
add the two structural findings. Also record two newly-found dead-code facts for the housekeeping
list: X3/X4 polling optimizations sit behind `!haveDamage` (`XDesktop.cxx:230-232`) and never run on
a modern X server, and `HAVE_ZLIBNG` is defined but never consumed.
