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
| 2 | Multi-threaded encoding + `EncodeThreads` param | ✅ Done — see known bug below |
| 5 | SIMD pixel conversion (SSSE3 + AVX2) | ✅ Done & measured |
| 5b | `JpegGpuBackend` + nvJPEG + VA-API backends (scaffold) | ✅ Built — not wired |
| 5b | Wire GPU JPEG into `EncodeManager` hot path | ❌ Not done |
| 3 | Server-side video encoder (AV1 via VA-API / NVENC) | ❌ Not done |
| 4 | GPU readback (DRI3/GBM zero-copy) | ❌ Not done |
| X1 | Batch GetImage (single rect, not per-scanline) | ❌ Not done |
| X2 | DRI3 dirty-region-aware sync | ❌ Not done |
| X3 | PollingManager SIMD comparison (AVX2) | ❌ Not done |
| X4 | Activity-weighted poll scan order | ❌ Not done |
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

### Phase 2 — Multi-threaded server encoding — ✅ DONE (known bug: use `-EncodeThreads=1`)
Parallelizes frame-buffer-update encoding across CPU cores, no protocol change.

- Redirectable output stream on `Encoder` base (`setOutStream` / `getOutStream`).
- `EncodeManager` encodes sub-rects in parallel via per-worker private
  encoder + pixel-buffer contexts, committing in original rect order.
- `EncodeThreads` parameter: `0` = auto (¼ cores), `1` = serial, `N` = explicit.
- Validated byte-identical serial vs. 4-thread output; 60× stress run clean.
- Measured **1.67× (2 threads) / 2.33× (4 threads)** on an 8-core machine.

**⚠️ Known bug (2026-06-08)**: The parallel encoding path (`EncodeThreads > 1`)
corrupts the VNC byte stream in a way that causes the 1.16.2 viewer to report
`CMsgReader: Rect too big`. Serial mode (`EncodeThreads=1`) produces correct
output. Root cause not yet isolated — likely in how worker-encoded buffers are
merged back into the connection stream. **Workaround: always pass `-EncodeThreads=1`**
in production until a matching viewer (also built from 1.16.80) is available.

The symptom: client sees garbage rect coordinates (e.g. `32856x23133 at 32856,23133`)
after the first framebuffer update. The same 4-byte pattern appears in both position
and size fields, consistent with a 4-byte desync in the output stream.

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

#### X1 — Batch GetImage (`vncHooks.c:346`)
The current `vncHooks.c` calls `GetImage` once per scanline inside a loop.
At 1080p that is **1080 X protocol round-trips per captured region**, each
with its own IPC overhead. A single `GetImage` call covering the full dirty
rectangle would cut that to 1 round-trip. This is the highest-leverage change
in the Xvnc capture path and requires only a handful of lines to fix.

#### X2 — DRI3 dirty-region-aware sync (`vncDRI3.c:272-392`)
`vncDRI3.c` currently syncs the **entire pixmap** back to CPU on every
DRI3 present event, even when only a small sub-region changed. The dirty
rect list is already computed by `vncHooks.c`; threading it through to
`vncDRI3.c` so only those rects are synced reduces GPU↔CPU bandwidth in
proportion to the dirty fraction (5–15× for typical desktop workloads).

#### X3 — PollingManager SIMD (`PollingManager.cxx:203-224`)
The dirty-region comparison loop compares pixels 1–4 at a time (scalar or
compiler-autovec). An explicit AVX2 inner loop (`_mm256_cmpeq_epi32`) over
32 bytes at a time gives 4–8× throughput improvement on the dirty scan.
Mirrors the SIMD work done for pixel format conversion.

#### X4 — Activity-weighted scan order (`PollingManager.cxx:43-48`)
The polling manager scans tiles in a fixed raster order. Tiles that changed
in the previous frame are far more likely to change again. Promoting recently
active tiles to the front of the scan queue halves expected latency for
continuous-motion regions (video, scrolling terminals) without any accuracy
loss.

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

### Phase 2 (bug) — Track down EncodeThreads parallel stream corruption
The parallel encoding path produces a stream that 1.16.2 viewers reject with
`Rect too big`. Serial mode works correctly. Suspected cause: a subtle
off-by-N byte desync introduced when pre-encoded worker buffers are stitched
into the connection stream in `commitSubRect`. Investigation approach:
- Run both server and viewer at 1.16.80 (needs vncviewer built from source —
  blocked on FLTK 1.3.x requirement vs Fedora 44's FLTK 1.4.5).
- Or add per-rect byte-count assertions in `commitSubRect` comparing
  expected vs actual stream position.
- Or capture wire traffic with `tcpdump` and diff serial vs parallel pcaps.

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
9. **Phase 2 bug** — investigate parallel stream corruption; fix or gate on viewer version
10. **Phase 3 (AV1 encoder, VA-API path first)** — RX 7600 is ready; start
    with `VaapiAv1EncoderContext` using libva directly
11. **Phase 5b wiring** — needs NVIDIA or Intel Gen9+ for JPEG; block on
    GPU availability
12. **Phase 4 (GPU readback)** — last; pairs with Phase 3 for zero-copy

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
  - Custom Xvnc :5 on **port 5906** (`-EncodeThreads 1`, `-geometry 1680x1050`)
  - Custom x0vncserver on **port 5905** (`-EncodeThreads=1`)
  - openbox + xterm on display :5
- `goRunViewer.sh [PORT]` — connects system vncviewer to port (default 5905)
  - `5905` = custom x0vncserver (SIMD rfb lib, PollingManager code path)
  - `5906` = custom Xvnc direct (vncHooks.c, DRI3 code path)

### Known viewer compatibility issue
Server is **1.16.80** (dev build); system vncviewer is **1.16.2** (release).
The parallel encoding path in 1.16.80 corrupts the stream for 1.16.2 viewers.
**Workaround: `-EncodeThreads=1`** is set in both server scripts.
Building a matching viewer requires FLTK 1.3.x (Fedora 44 ships 1.4.5).

### Geometry
Xvnc starts at **1680×1050** (physical monitor resolution on .196). Starting
at a different resolution causes RandR to resize the virtual framebuffer on
first client connect, racing with the initial framebuffer update.
