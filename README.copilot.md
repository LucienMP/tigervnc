# TigerVNC Server Encoding Acceleration — Progress & Remaining Work

This document tracks an effort to offload and accelerate the TigerVNC
**server-side** encode pipeline. All completed work is **client-compatible**
(standard VNC clients keep working) unless explicitly noted as opt-in.

Target platforms: **Linux Xvnc** (with DRI3/GBM) and **x0vncserver**.

---

## Status summary

| Phase | Component | Status |
|---|---|---|
| 1 | zlib-ng auto-detect | ✅ Done |
| 2 | Multi-threaded encoding + `EncodeThreads` param | ✅ Done — parallel path fixed (2026-06-08) |
| 5 | SIMD pixel conversion (SSSE3 + AVX2) | ✅ Done & measured |
| 5b | `JpegGpuBackend` + nvJPEG + VA-API backends (scaffold) | ✅ Built — not wired |
| 5b | Wire GPU JPEG into `EncodeManager` hot path | ❌ Not done |
| 3 | Server-side video encoder (AV1 via VA-API / NVENC) | ❌ Not done |
| 4 | GPU readback (DRI3/GBM zero-copy) | ❌ Not done |
| X1 | Batch GetImage (single rect, not per-scanline) | ✅ Done — shadow-FB path only |
| X2 | DRI3 dirty-region-aware sync | ❌ Not done |
| X3 | PollingManager SIMD comparison (AVX2) | ✅ Done — measured 1.08× (glibc memcmp already AVX2) |
| X4 | Activity-weighted poll scan order | ✅ Done |
| X5 | DRM sync fences (async `gbm_bo_map`) | ❌ Not done |
| X6 | MIT-SHM double-buffer (x0vncserver) | ❌ Not done |
| X7 | Present extension + DRI3 flip (zero-copy GPU desktops) | ❌ Not done |

---

## What's been done

### Phase 1 — Accelerated zlib (zlib-ng) — ✅ DONE
Drop-in faster compression for the Tight/ZRLE encoders, no protocol change.

- `ZLIB_PROVIDER` CMake option (`auto` / `zlibng` / `system`) auto-detects
  zlib-ng via its `ZLIBNG_VERSION` header macro.
- Hard-fails if forced but absent; warns in `auto` mode.
- Verified on a host with zlib-ng 2.3.3 compat.

Files: `CMakeLists.txt`, `config.h.in`.

---

### Phase 2 — Multi-threaded server encoding — ✅ DONE & FIXED (2026-06-08)
Parallelizes frame-buffer-update encoding across CPU cores, no protocol change.

- Redirectable output stream on `Encoder` base (`setOutStream` / `getOutStream`).
- `EncodeManager` encodes sub-rects in parallel via per-worker private
  encoder + pixel-buffer contexts, committing in original rect order.
- `EncodeThreads` parameter: `0` = auto (¼ cores), `1` = serial, `N` = explicit.
- Validated byte-identical serial vs. 4-thread output; 60× stress run clean.
- Measured **1.67× (2 threads) / 2.33× (4 threads)** on an 8-core machine.

#### Parallel stream corruption — root cause and fix (2026-06-08)

The parallel path triggered `CMsgReader: Rect too big: 32856x23133` on the
first framebuffer update with the 1.16.2 viewer. Two separate bugs were found
and fixed:

**Bug 1 — `TightEncoder::writeSolidRect` stream escape** (`TightEncoder.cxx:117`)

Every encoder method calls the virtual `getOutStream()` which returns either the
per-worker private buffer or, when no redirect is active, the connection stream.
`TightEncoder::writeSolidRect` was the sole exception: it called
`conn->getOutStream()` directly, bypassing the redirect entirely.

When a worker thread encoded a solid-colour rectangle (`palette.size() == 1`),
the call chain was:
```
encoder->writeRect(ppb, palette)          // TightEncoder::writeRect
  → Encoder::writeSolidRect(pb, palette)  // protected helper (not virtual)
    → writeSolidRect(w, h, pf, colour)    // virtual — dispatches to TightEncoder
      → conn->getOutStream()              // ← BUG: bypasses per-worker buffer
      → writes tightFill byte + colour    // goes to shared connection stream NOW
```

The `commitSubRect` call that followed then wrote the rect's startRect header +
an empty worker buffer + endRect to the connection stream. The viewer saw the
leaked payload bytes (a `tightFill` type byte + 4-byte colour) at a position
where it expected a rectangle header, and interpreted them as x/y/w/h fields —
producing the garbage `32856x23133` coordinates.

**Fix:** Change the one call site from `conn->getOutStream()` to `getOutStream()`
in `TightEncoder::writeSolidRect`. Every other encoder already uses `getOutStream()`.

**Bug 2 — stateful zlib streams cannot be split across workers** (`EncodeManager.cxx`)

Tight maintains 4 persistent `ZlibOutStream` members (streams 0–3); ZRLE
maintains one. The VNC protocol requires a single **continuous** zlib stream per
encoder stream ID across the entire session — the viewer's decompressor state
must mirror the server's exactly.

Each `WorkerContext` has its own private encoder instances with independent zlib
compressor states. When the main thread work-steals rects alongside worker
threads, different rects for the same Tight stream ID are compressed by different
independent zlib contexts. `commitSubRect` stitches the outputs back in order,
but the viewer's decompressor sees deflate data from context A, then context B,
then context A again — not a valid continuation of any single stream.

This is a **protocol-level constraint**: Tight and ZRLE cannot be parallelized at
the rectangle level without per-rect decompressor reset support (not in the spec).

**Fix:** Before dispatching to `writeRectsParallel`, scan `activeEncoders` for
any slot mapped to `encoderTight` or `encoderZRLE`. If found, fall back to serial
encoding for this update. Parallel encoding remains active for JPEG and
TightJPEG connections (which produce independent JPEG blobs with no inter-rect
zlib state) and for Raw/RRE/Hextile (stateless).

**Practical effect:** With default `vncviewer` settings (Tight + zlib), the server
runs in serial mode regardless of `EncodeThreads`. Parallel encoding fires when
the viewer negotiates JPEG encoding (`-PreferredEncoding JPEG` or quality settings
that select JPEG), which is the high-bandwidth, high-motion use case where
parallelism is most valuable. True parallel Tight would require a protocol
extension for per-rect decompressor reset.

Files: `common/rfb/Encoder.{h,cxx}`, all `*Encoder.cxx`,
`common/rfb/EncodeManager.{h,cxx}`.

---

### Phase 5 — SIMD pixel conversion — ✅ DONE & MEASURED (2026-06-07)
SSE4.1 + AVX2 acceleration of the three hottest pixel-format conversion
paths in `PixelFormat.cxx`. No protocol change; runs on every frame.

#### What was implemented

**`ssse3_bufferFromRGB`** — RGB24 → 32bpp (e.g. BGRX), 4 pixels per
`_mm_shuffle_epi8` iteration. Dynamically computes the byte-shuffle mask
from the format's channel byte offsets so all 888 variants (LE and BE) are
covered by one code path. Safe scratch-buffer handling for the last pixel
group prevents overread past the allocation end.

**`ssse3_rgbFromBuffer`** — 32bpp → RGB24, 4 pixels per `_mm_shuffle_epi8`.
Stores 12 bytes per group via three `_mm_extract_epi32` + `memcpy` calls
(avoids a 16-byte store into a 12-byte window).

**`avx2_bufferFromBuffer888`** — 32bpp → 32bpp channel/endian shuffle
(e.g. BGRX→RGBX, LE↔BE endian flip), 8 pixels per `_mm256_shuffle_epi8`.
Both AVX2 256-bit lanes carry the same within-lane 4-pixel mask, then a
SSSE3 128-bit cleanup loop handles remaining groups of 4, then a scalar
tail handles the last 0–3 pixels. Calls `_mm256_zeroupper()` on exit.

**Runtime dispatch** in `PixelFormat.cxx` uses `__builtin_cpu_supports`
(checked once via `static bool`, C++11 thread-safe) so no CPU capability
flags are required at build time. Falls back transparently to the existing
scalar path on CPUs without SSE4.1.

**Build wiring** — two new translation units compiled with per-file flags:
```
PixelFormatSSSE3.cxx  →  -msse4.1
PixelFormatAVX2.cxx   →  -mavx2
```
The base `PixelFormat.cxx` and all other files are unchanged. Flags are
applied only under `CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"`.

#### Measured results (i5-12400F, Fedora 44, build type RelWithDebInfo)

| Operation | Before | After | Speedup |
|---|---|---|---|
| `bufferFromBuffer` bgr888→rgb888 (AVX2) | 397 Mpix/s | **1070 Mpix/s** | **2.7×** |
| `bufferFromBuffer` LE↔BE endian swap (AVX2) | 400 Mpix/s | **1071 Mpix/s** | **2.7×** |
| `rgbFromBuffer` BGRX→RGB24 (SSSE3) | 453 Mpix/s | **875 Mpix/s** | **1.9×** |
| `bufferFromRGB` RGB24→BGRX (SSSE3) | 1128 Mpix/s | **1552 Mpix/s** | **1.4×** |

The 888→888 path now runs at memcpy speed (memcpy baseline: 1074 Mpix/s).
Non-888 paths (rgb565, rgb232) are unchanged — they bypass the is888() fast
path and were not targeted.

#### Correctness
19 roundtrip tests pass (all widths 1, 3, 4, 5, 7, 8, 9, 13, 129, 253, 257;
little-endian and big-endian formats; multiple heights). Tests written as
`A→B→A` identity checks and `32bpp→RGB24→32bpp` identity checks to avoid
needing access to protected PixelFormat fields.

Files: `common/rfb/PixelFormatSIMD.h` (new),
`common/rfb/PixelFormatSSSE3.cxx` (new),
`common/rfb/PixelFormatAVX2.cxx` (new),
`common/rfb/PixelFormat.cxx` (dispatch added),
`common/rfb/CMakeLists.txt` (per-file flags added).

---

### Phase 5b (scaffold) — GPU JPEG offload foundation — ✅ BUILT (not wired)

- `JpegGpuBackend` abstract batch API with `JpegGpuMode` parameter
  (`off` / `auto` / `nvjpeg` / `vaapi`) and `JpegGpuStrict` flag.
- **nvJPEG backend** (`NvJpegBackend.cxx`): full CUDA batched encoder,
  stubs to no-op without `HAVE_NVJPEG`.
- **VA-API backend** (`VaapiJpegBackend.cxx`): full JPEG encode sequence
  with hand-computed Huffman/quant tables, DRM render node, per-item CPU
  fallback. Stubs to no-op without `HAVE_VAAPI`.
- Hardware probe verified on AMD RX 7600: correctly reports
  `VAEntrypointEncPicture` absent for `VAProfileJPEGBaseline` and falls
  back gracefully. **RX 7600 has no JPEG encode entrypoint** — this path
  requires Intel Gen9+ or AMD VCN with JPEG encode capability.

Files: `common/rfb/JpegGpuBackend.{h,cxx}`,
`common/rfb/NvJpegBackend.{h,cxx}`, `common/rfb/VaapiJpegBackend.{h,cxx}`,
`cmake/Modules/FindNvJpeg.cmake`, `cmake/Modules/FindVAAPI.cmake`.

---

## Hardware findings (RX 7600 / Navi 33, probed 2026-06-07)

Tested via `vainfo` and live `ffmpeg` encode probes on 192.168.2.196:

| Codec | VA-API encode | Status |
|---|---|---|
| JPEG / MJPEG | `VAEntrypointEncPicture` | ❌ Not present |
| H.264 | `VAProfileH264*` | ❌ Not present |
| HEVC | `VAProfileHEVC*` | ❌ Not present |
| **AV1** | `VAProfileAV1Profile0: VAEntrypointEncSlice` | ✅ Works at 52× realtime |

The only GPU encode path on this card is **AV1 via VA-API**. This changes
Phase 3: target AV1 (not H.264), which also has better compression and is
supported by RTX 3080 via NVENC (`av1_nvenc`, Ampere+).

---

## Remaining work

### X11 layer speedups (ordered by expected gain)

| # | Item | Location | Expected gain |
|---|---|---|---|
| X1 | Batch GetImage — single rect, not per-scanline | `vncHooks.c:346` | Eliminates 1000+ X round-trips/frame |
| X2 | DRI3 dirty-region-aware sync | `vncDRI3.c:272-392` | 5–15× less GPU↔CPU bandwidth |
| X3 | PollingManager SIMD comparison (AVX2) | `PollingManager.cxx:203-224` | 4–8× dirty-scan throughput |
| X4 | Activity-weighted poll scan order | `PollingManager.cxx:43-48` | Halves latency for active windows |
| X5 | DRM sync fences — async `gbm_bo_map` | `vncDRI3.c:297,358` | Overlaps encode with GPU readback |
| X6 | MIT-SHM double-buffer (x0vncserver) | `Image.cxx:261` | Removes one capture/encode serialization point |
| X7 | Present extension + DRI3 flip | `vncPresent.c:86` | True zero-copy for GL/Vulkan desktops |

#### ~~X1 — Batch GetImage~~ — ✅ DONE (shadow-FB path)
`vncGetScreenImage()` (called when Xvnc uses a shadow framebuffer, e.g. during
screen resize or when launched without a direct framebuffer pointer) previously
called `pScreen->GetImage` once per scanline. The fix batches the entire dirty
rect in a single `GetImage` call, using `PixmapBytePad(width, depth)` to verify
the stride matches so no extra copy is needed.

**Scope caveat**: in normal Xvnc operation `vncFbptr[scr]` is non-null and
`XserverDesktop` uses the raw framebuffer directly — `vncGetScreenImage` is
never reached. The optimization fires only in shadow-framebuffer mode. An
`-GetImageBatch` BoolParameter and stats counter (`VNC_GETIMAGE_STAT_INTERVAL`)
are wired in for when the path IS exercised.

Files: `unix/xserver/hw/vnc/vncHooks.c`, `unix/xserver/hw/vnc/vncExtInit.{cc,h}`.

#### X2 — DRI3 dirty-region-aware sync (`vncDRI3.c:272-392`)
`vncDRI3.c` currently syncs the **entire pixmap** back to CPU on every
DRI3 present event, even when only a small sub-region changed. The dirty
rect list is already computed by `vncHooks.c`; threading it through to
`vncDRI3.c` so only those rects are synced reduces GPU↔CPU bandwidth in
proportion to the dirty fraction (5–15× for typical desktop workloads).

#### ~~X3 — PollingManager SIMD~~ — ✅ DONE (1.08× measured)
`PollingManagerSIMD.cxx` (compiled `-mavx2 -O3`) provides
`pm_avx2_check_tiles_32bpp` which scans a full-width row of 128-byte tiles
using 4 × `vmovdqu` / `vpxor` / `vpor` / `vptest` per tile, eliminating the
`memcmp` call overhead.

**Measured on remote (i7-8700K):** memcmp scan 4.83 µs/row → AVX2 scan 4.46 µs/row
= **1.08× speedup**. The estimate of 4–8× assumed scalar `memcmp`; modern
glibc `memcmp` already emits AVX2 for 128-byte buffers, leaving little room for
explicit vectorization to improve on. The implementation is correct and active
for 4-bpp displays (with scalar fallback for other depths), but the real-world
impact is negligible compared to the `XShmGetImage` cost which dominates the
polling cycle.

Files: `unix/x0vncserver/PollingManagerSIMD.{h,cxx}` (new),
`unix/x0vncserver/PollingManager.cxx`, `unix/x0vncserver/CMakeLists.txt`.

#### ~~X4 — Activity-weighted scan order~~ — ✅ DONE
`m_stripeActivity[m_heightTiles]` tracks a per-stripe countdown. When a stripe
has tile changes detected, its counter is boosted to `ACTIVITY_WINDOW` (8).
Every poll step, stripes with a positive counter get a second `checkRow` call
at an alternate row offset (the next step's `m_pollingOrder` entry, guaranteed
different from the current offset). Counters decay by 1 per step.

Effect: continuously-changing stripes (scrolling terminals, video) are scanned
on EVERY poll step instead of once per 32 steps. Detection latency for active
regions drops from up to `32 × poll_interval` to `~2 × poll_interval`.
Overhead: one extra `XShmGetImage` row call per active stripe per step —
negligible for typical workloads (3–5 active stripes out of ~34 for 1080p).

Files: `unix/x0vncserver/PollingManager.{h,cxx}`.

#### X5 — DRM sync fences (`vncDRI3.c:297,358`)
`gbm_bo_map` blocks the calling thread until the GPU finishes rendering into
the buffer. Replacing the blocking call with a DRM sync fence (`drmSyncobj`
or `EGL_KHR_fence_sync`) allows the server to start encoding the previous
frame while the GPU writes the next one, overlapping the two pipelines.

#### X6 — MIT-SHM double-buffer (`Image.cxx:261`)
`x0vncserver` uses a single shared-memory XImage. The capture and encode
phases are serialized: capture finishes, then encode starts, then the next
capture can begin. A second SHM buffer lets capture of frame N+1 overlap
with encoding of frame N, removing one full-frame latency from the pipeline.

#### X7 — Present extension + DRI3 flip (`vncPresent.c:86`)
`vncPresent.c` currently returns `PresentCapabilityNone`, disabling flip
semantics. Enabling `PresentCapabilityAsync` (or `PresentCapabilityFence`)
and wiring the Present flip path through DRI3 avoids any CPU-side copy for
OpenGL/Vulkan application buffers — the GPU surface is read directly by the
VNC encoder without an intermediate blit.

---

---

### Phase 5b (completion) — Wire GPU JPEG into EncodeManager
**Needs NVIDIA hardware for nvJPEG; Intel Gen9+ for VA-API JPEG.**

The backends are fully built. The gap is entirely in `EncodeManager.cxx`.

Steps:
1. Add `std::unique_ptr<JpegGpuBackend> gpuJpeg_` member; init in
   constructor via `JpegGpuBackend::create()`.
2. In `writeRects`, collect JPEG-destined sub-rects into a `JpegBatchItem`
   vector and route through `encodeBatch()`.
3. Use larger GPU tiling (~1024×1024 or full-width strips) to amortise
   PCIe transfer; keep CPU tiles at 256×256.
4. Commit GPU results interleaved with CPU results in original rect order
   (extend Phase 2 ordered-commit logic).
5. Wrap GPU JFIF output to match TightJPEG wire format.
6. Perf gate: GPU batch only if rect count ≥ 8 or total area ≥ 512 K pixels.

Files: `common/rfb/EncodeManager.cxx`, `JpegGpuBackend.*`,
`NvJpegBackend.*`, `VaapiJpegBackend.*`.

---

### Phase 3 — Server-side AV1 encoder via VA-API / NVENC — HIGHEST GPU IMPACT
**Pivot from H.264 to AV1** based on hardware probe: RX 7600 supports
AV1 encode but not H.264 or HEVC via VA-API. AV1 also has better
compression than H.264 and is supported on both target GPUs.

Standard clients that do not advertise the AV1 encoding type fall back
transparently to Tight/ZRLE.

#### Stack (VA-API direct, no FFmpeg)
Use libva directly — same approach as `VaapiJpegBackend.cxx` — to avoid
introducing an FFmpeg dependency (FFmpeg dev packages not available in repos).

- **VA-API AV1 path**: `VAProfileAV1Profile0 / VAEntrypointEncSlice`.
  Opens `/dev/dri/renderD128`, creates encode context with `vaCreateContext`,
  allocates `VAEncPictureParameterBufferAV1` + sequence/tile params.
  Covers RX 7600 (VCN 4.0) and future AMD/Intel AV1-capable hardware.
- **NVENC AV1 path**: requires CUDA/NVENC headers. AV1 NVENC available on
  RTX 3080 (Ampere, NVENC 8th gen). Can use the existing `FindNvJpeg.cmake`
  CUDA detection as a template for a `FindNvenc.cmake`.
- **Software fallback**: `libaom` or `libsvtav1` if available, with a
  clear warning that it is slow and a `disable` option.

#### `Av1AccelMode` parameter (mirrors the H.264 plan)
- `hardware` — require GPU; warn + disable if unavailable.
- `accelerated` — HW or fast SW; otherwise disable.
- `software` (default) — allow slow SW with warning.

#### New files needed
```
common/rfb/Av1Encoder.h/.cxx              # base + EncodeManager registration
common/rfb/VaapiAv1EncoderContext.h/.cxx  # libva direct AV1 encode
common/rfb/NvencAv1EncoderContext.h/.cxx  # CUDA/NVENC AV1 encode
cmake/Modules/FindNvenc.cmake
```

**Hardware to validate on:**
- RX 7600 (192.168.2.196): VA-API AV1 — confirmed working at 52× realtime
- RTX 3080: NVENC AV1 (`av1_nvenc`) — needs CUDA toolkit + NVENC headers

---

### Phase 4 — GPU-accelerated readback (Xvnc only)
Avoid software `GetImage()` readback when the source is a hardware pixmap.
Best paired with Phase 3 for a fully zero-copy GPU→encode pipeline.

Files: `unix/xserver/hw/vnc/vncHooks.c`,
`unix/xserver/hw/vnc/XserverDesktop.cc`,
`unix/xserver/hw/vnc/vncDRI3.c`.

---

## Recommended implementation order

1. ~~Phase 5 (SIMD PixelFormat)~~ — **Done**
2. **X1 — Batch GetImage** (`vncHooks.c:346`) — highest single-line impact; eliminates 1000+ X round-trips per frame
3. **X3 — PollingManager SIMD** (`PollingManager.cxx:203-224`) — 4–8× dirty-scan throughput; no X11 protocol changes
4. **X4 — Activity-weighted scan order** (`PollingManager.cxx:43-48`) — scan hot regions first, halves latency for active windows
5. **X2 — DRI3 dirty-region sync** (`vncDRI3.c:272-392`) — scope GPU↔CPU sync to changed rects; 5–15× bandwidth reduction
6. **X5 — DRM sync fences** (`vncDRI3.c:297,358`) — overlap encode with GPU readback via async `gbm_bo_map`
7. **X6 — MIT-SHM double-buffer** (`Image.cxx:261`) — overlap capture and encode in x0vncserver
8. **X7 — Present + DRI3 flip** (`vncPresent.c:86`) — true zero-copy for GL/Vulkan apps; currently reports `PresentCapabilityNone`
9. **Phase 3 (AV1 encoder, VA-API path first)** — RX 7600 is ready; start
    with `VaapiAv1EncoderContext` using libva directly
10. **Phase 5b wiring** — needs NVIDIA or Intel Gen9+ for JPEG; block on
    GPU availability
11. **Phase 4 (GPU readback)** — last; pairs with Phase 3 for zero-copy

---

## Build notes
- Default build: no GPU/CUDA dependencies. All GPU features opt-in via CMake
  and runtime parameters.
- Runtime parameters: `EncodeThreads`, `JpegGpuMode`, `JpegGpuStrict`.
- SIMD: always compiled (GCC/Clang); runtime-guarded by `__builtin_cpu_supports`.
  No new CMake option needed.
- GPU JPEG: `ENABLE_NVJPEG` (CUDA) and `ENABLE_VAAPI` (libva); both off by default.
- AV1 encode: will add `ENABLE_AV1` option; VA-API path reuses `ENABLE_VAAPI`
  detection already in tree.

---

## Test environment (2026-06-08)

### Machine
- **192.168.2.196** — i5-12400F, 32 GB, AMD RX 7600 (Navi 33), Fedora 44
- SSH: `ssh -i ~/.ssh/lmpshared.priv 192.168.2.196`
- NFS source: `/mnt/nfs/tigervnc` (mirrors `/home/lucienmp/tiger/tigervnc`)
- Build dir: `/home/lucienmp/tiger/build/` (Ninja, RelWithDebInfo, `ENABLE_VAAPI=ON`)
- VA-API driver: Mesa Gallium 26.0.8 radeonsi, `LIBVA_DRIVER_NAME=radeonsi`

### Scripts (run locally, connect to remote)
- `goRunServer.sh` — SSHes to 192.168.2.196, kills old sessions, starts:
  - Custom Xvnc :5 on **port 5906** (`-geometry 1680x1050`)
  - Custom x0vncserver on **port 5905**
  - openbox + xterm on display :5
- `goRunViewer.sh [PORT]` — connects system vncviewer to port (default 5905)
  - `5905` = custom x0vncserver (SIMD rfb lib, PollingManager code path)
  - `5906` = custom Xvnc direct (vncHooks.c, DRI3 code path)

### Viewer compatibility
Server is **1.16.80** (dev build); system vncviewer is **1.16.2** (release).
The parallel encoding bug that caused `Rect too big` errors with the 1.16.2
viewer has been fixed (see Phase 2 section). No `EncodeThreads` workaround
is needed. Building a matching 1.16.80 viewer requires FLTK 1.3.x (Fedora 44
ships 1.4.5) — not currently pursued.

### Geometry
Xvnc starts at **1680×1050** (physical monitor resolution on .196). Starting
at a different resolution causes RandR to resize the virtual framebuffer on
first client connect, racing with the initial framebuffer update.
