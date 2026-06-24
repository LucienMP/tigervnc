# TigerVNC Server Encoding Acceleration — Progress & Remaining Work

This document tracks an effort to offload and accelerate the TigerVNC
encode/decode pipeline. It began as a **server-side** effort and, since
2026-06-14, also covers the **viewer** (decode + present). All completed work is
**client-compatible** (standard VNC clients keep working) unless explicitly
noted as opt-in.

Target platforms: **Linux Xvnc** (with DRI3/GBM), **x0vncserver**, and the
**vncviewer** (Linux/X11, with Windows portability noted per change).

---

## Status summary

| Phase | Component                                                      | Status                                              |
| ----- | -------------------------------------------------------------- | --------------------------------------------------- |
| 1     | zlib-ng auto-detect                                            | ✅ Done                                              |
| 2     | Multi-threaded encoding + `EncodeThreads` param                | ✅ Done — parallel path fixed (2026-06-08)           |
| 5     | SIMD pixel conversion (SSSE3 + AVX2)                           | ✅ Done & measured                                   |
| 5b    | `JpegGpuBackend` + nvJPEG + VA-API backends (scaffold)         | ✅ Built — not wired                                 |
| 5b    | Wire GPU JPEG into `EncodeManager` hot path                    | ❌ Not done                                          |
| 5c    | AVX2 `checkSolidTile` / `analyseRect` (encode analysis)        | ✅ Done & measured (2026-06-14)                      |
| 3     | **Server-side H.264 encoder (libav, stock-viewer compatible)** | ✅ Done & validated (2026-06-16)                     |
| 3b    | Server-side AV1 encoder (VA-API / NVENC, custom protocol)      | ❌ Not done — better ratio, needs custom client      |
| 4     | GPU readback (DRI3/GBM zero-copy)                              | ❌ Not done                                          |
| V1    | H.264 **decode**: slice threading + work-buffer padding fix    | ✅ Done & measured (2026-06-14)                      |
| V2    | Viewer async `XShmPutImage` (ShmCompletion events)             | ✅ Done & measured (2026-06-15)                      |
| V3    | AVX2 Tight 2-colour palette **decode** filter                  | ✅ Done & measured (2026-06-15)                      |
| X1    | Batch GetImage (single rect, not per-scanline)                 | ✅ Done — shadow-FB path only                        |
| X2    | DRI3 dirty-region-aware sync                                   | ✅ Done (2026-06-16)                                 |
| X3    | PollingManager SIMD comparison (AVX2)                          | ✅ Done — measured 1.08× (glibc memcmp already AVX2) |
| X4    | Activity-weighted poll scan order                              | ✅ Done                                              |
| X5    | DRM sync fences (async `gbm_bo_map`)                           | ❌ Not done                                          |
| X6    | MIT-SHM double-buffer (x0vncserver)                            | ❌ Not done                                          |
| X7    | Present extension + DRI3 flip (zero-copy GPU desktops)         | ❌ Not done                                          |

> The 2026-06-14..16 pass implemented audit items #1 (→ V1), #3 (→ 5c),
> #4 (→ V2), #7 (→ V3), #2 (→ Phase 3 / H.264) and #6 (→ X2). See
> **Viewer-side acceleration** and **Server-side H.264 encoder** below.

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

| Operation                                   | Before      | After           | Speedup  |
| ------------------------------------------- | ----------- | --------------- | -------- |
| `bufferFromBuffer` bgr888→rgb888 (AVX2)     | 397 Mpix/s  | **1070 Mpix/s** | **2.7×** |
| `bufferFromBuffer` LE↔BE endian swap (AVX2) | 400 Mpix/s  | **1071 Mpix/s** | **2.7×** |
| `rgbFromBuffer` BGRX→RGB24 (SSSE3)          | 453 Mpix/s  | **875 Mpix/s**  | **1.9×** |
| `bufferFromRGB` RGB24→BGRX (SSSE3)          | 1128 Mpix/s | **1552 Mpix/s** | **1.4×** |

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

### Phase 5c — AVX2 `checkSolidTile` / `analyseRect` — ✅ DONE & MEASURED (2026-06-14)
The two per-pixel 32bpp analysis loops `EncodeManager` runs over **every changed
pixel of every update** during encoder selection were purely scalar. Both reduce
to "compare 32-bit pixels against a reference colour", which vectorises cleanly.

- **`avx2_checkSolid32`** — is a whole tile one colour? `_mm256_cmpeq_epi32`
  over 8 pixels, `movemask` to find the first mismatch.
- **`avx2_runLength32`** — number of leading pixels equal to a colour;
  `analyseRect` is restructured to skip through colour runs with it instead of
  advancing one pixel at a time. The restructure is **byte-identical** to the
  original (same palette contents and `rleRuns`).

New `-mavx2` TU, runtime-guarded by `__builtin_cpu_supports("avx2")`; other
depths and non-AVX2 CPUs keep the scalar path.

| Op                             | Scalar   | SIMD         | Speedup   | Notes                  |
| ------------------------------ | -------- | ------------ | --------- | ---------------------- |
| `checkSolid32` 1920×1080 solid | 0.863 ms | **0.418 ms** | **2.07×** | memory-bandwidth bound |
| `runLength32` 1920-px run      | —        | —            | **4.56×** | compute bound          |

**Correctness:** 40 000 randomized primitive trials + 60 000 `analyseRect`
trials (solid / run / few-colour) vs. the original algorithm — identical return
value, `rleRuns`, and palette colour→count. **End-to-end:** live x0vncserver as
`xtest` encoded 72 Solid + 22 Indexed-RLE rects (exactly the SIMD paths) with the
viewer decoding cleanly.

Files: `common/rfb/EncodeManagerSIMD.{h,cxx}` (new, `-mavx2`),
`common/rfb/EncodeManager.cxx` (dispatch in the templated
`checkSolidTile`/`analyseRect`), `common/rfb/CMakeLists.txt`.

---

### Phase 3 — Server-side H.264 encoder (libav) — ✅ DONE & VALIDATED (2026-06-16)
A whole-framebuffer H.264 video path so a client that prefers the **H.264
encoding (number 50)** gets a real video stream instead of per-rect Tight. The
viewer's H.264 **decoder already ships** (and is improved by V1), so this is the
rare protocol upgrade that is **already deployed client-side** — no custom
client required.

#### Design
- **`H264Encoder`** wraps a persistent per-connection libavcodec encoder
  (`libx264` → `libopenh264` → any `AV_CODEC_ID_H264`). One context, full-screen
  geometry: because the geometry is **stable across frames**, the viewer's
  per-rect decoder context persists and each update is a **P-frame** referencing
  the previous one (IDR + `resetAllContexts` only on the first frame / a resize).
- **Wire format** is exactly what `H264Decoder` expects:
  `[U32 len][U32 reset][Annex-B NAL…]` inside one full-screen rect.
- **`ultrafast` / `zerolatency`, 8 slices** — multiple slices let the viewer's
  slice-threaded decoder (V1) parallelise a frame with **no added latency**.
- Native framebuffer → **RGB24 via `PixelFormat::rgbFromBuffer`** (the Phase-5
  SIMD path), then swscale RGB24 → YUV420P — so it is independent of the native
  byte order and works for any pixel format.
- On any encode failure it emits an **empty reset frame** (len 0), so the
  protocol stream never desyncs.

#### EncodeManager integration
- `EncodeManager::supported()` advertises H.264 **only when libav actually
  exposes an encoder** (`H264Encoder::isAvailable()`), so the client's
  preferred-encoding negotiation can select it.
- `prepareEncoders()` gains an H.264 fall-back case for rects still sent the
  normal way (chiefly the cursor).
- `doUpdate()` branches to `writeH264Update()` for lossy-allowed updates when the
  client prefers H.264 and the encoder is ready; it encodes only when the
  framebuffer actually changed (cursor-only updates send no video frame). The
  frame is marked lossy so the existing idle refresh sharpens it.

#### Validation (local x0vncserver **and** Xvnc as `xtest`)
Under continuous motion the server encoded **271 H.264 P-frames (478 Mpixels)**
which the stock viewer decoded for 10 s with **no protocol errors**; a screenshot
shows the remote content rendered correctly. Also confirmed on the real Xvnc DDX.

#### ⚠️ Caveat — viewer AutoSelect
The viewer only **requests** H.264 with AutoSelect **off**:
```
vncviewer -SecurityTypes None -AutoSelect 0 -PreferredEncoding H.264 host:port
```
With AutoSelect on (the default), `CConn::updateEncoding()` forces Tight
regardless of `-PreferredEncoding`.

#### Relationship to Phase 3b (AV1)
H.264 is the **stock-compatible** server video path (ships today on every
TigerVNC viewer). **AV1 via VA-API** (former "Phase 3", now 3b) remains the
higher-compression option for a *custom* client/protocol — confirmed 52× realtime
on the RX 7600 — and is still unimplemented.

Files: `common/rfb/H264Encoder.{h,cxx}` (new, built under `HAVE_LIBAV`),
`common/rfb/EncodeManager.{h,cxx}`, `common/rfb/CMakeLists.txt`.

---

## Viewer-side acceleration (2026-06-14..16)

New scope: the **vncviewer** decode + present path. All three items live in
shared `common/rfb` decode code or the X11 present path; Windows applicability is
tabulated at the end of this section.

### V1 — H.264 decode: slice threading + padding fix — ✅ DONE & MEASURED
`H264LibavDecoderContext` opened the codec with no options, so libav defaulted to
**one decode thread**. Two fixes:

1. **Slice threading only** (`FF_THREAD_SLICE`, `thread_count = 0`,
   `AV_CODEC_FLAG_LOW_DELAY`). Deliberately **not** frame threading: frame
   threading pipelines output and delays each frame by `(threads-1)` frames,
   which would add input-to-display latency and trips the decode loop's
   `EAGAIN` "no frame yet" path. Slice threading parallelises **within** a frame
   with no added latency, given a multi-slice stream (which the Phase-3 encoder
   emits — 8 slices).
2. **Work-buffer padding bug.** `reserve_len = len + (len % AV_INPUT_BUFFER_PADDING_SIZE)`
   added **zero** padding whenever `len` was a multiple of 64, letting libav's
   optimised bitstream readers **over-read past the allocation**. Always reserve
   a full `AV_INPUT_BUFFER_PADDING_SIZE` block.

**Measured** (8-core host, 1080p libx264, real decoder path via a standalone
harness): 8 slices/frame **370.0 → 183.0 ms/pass (2.02×)**; 1 slice/frame
366.4 → 349.3 ms/pass (no regression).

Files: `common/rfb/H264LibavDecoderContext.cxx`.

### V2 — Viewer async `XShmPutImage` (ShmCompletion events) — ✅ DONE & MEASURED
`getDamage()` issued `XShmPutImage` then **blocked on a full `XSync` round-trip
every frame** to be sure the server had finished reading the shared-memory image
before the decoders overwrote it — pure latency on the render path.

Now the put is issued **asynchronously** (`send_event=True`) and an
outstanding-put count is tracked. A `ShmCompletion` event, caught first via an
`Fl::add_system_handler` hook, clears it during normal FLTK event processing.
`framebufferUpdateStart()` calls a new `waitForUpdate()` before the next frame's
decoders touch the buffer: in the common case the completion has already arrived
(count 0) so it costs nothing; only when frames outrun the server's reads does it
fall back to a sync — **never worse than the old behaviour**. Completion events
are matched by `drawable` and reaped under `XSync` so a stale event can't be
mis-attributed to a later put.

**Measured** (`tests/perf/fbperf`, full-window @1920×1080):
**41.9 → 50.1 fps**, render delay 4.52 → 3.79 ms/frame. **Functional:** 8 s of
continuous full-screen churn (2566 rects, 10.7 Mpixels) with no protocol errors.

Linux/MIT-SHM only — see the Windows table below.

Files: `vncviewer/PlatformPixelBuffer.{h,cxx}`, `vncviewer/CConn.cxx`,
`tests/perf/fbperf.cxx` (FLTK-1.4 `fl_open_display` fix so the harness runs).

### V3 — AVX2 Tight 2-colour palette decode filter — ✅ DONE & MEASURED
`TightDecoder::FilterPalette`'s 2-colour case (Tight **bitmap** rects — sharp
text, the common desktop content) expanded one packed index bit per pixel in a
scalar per-bit inner loop. Replaced with an AVX2 **per-byte blend**: test all 8
bits of an index byte at once and blend between the two palette colours.

- Runtime-guarded by `__builtin_cpu_supports("avx2")`; 32bpp output only; other
  depths / non-AVX2 CPUs / the 256-colour path stay scalar.
- **A 256-colour AVX2 gather was tried and measured *slower* than the scalar
  lookup on x86**, so that case is deliberately left scalar.

**Measured:** 2-colour 1920-px row **4.68×**. **Correctness:** 30 000 randomized
trials vs. the scalar reference (widths incl. non-multiples of 8, no buffer
overrun) — byte-identical. **End-to-end:** 7 s of scrolling-text decode from
x0vncserver, no errors.

Files: `common/rfb/TightDecoderSIMD.{h,cxx}` (new, `-mavx2`),
`common/rfb/TightDecoder.cxx`, `common/rfb/CMakeLists.txt`.

### Windows portability of the viewer changes
The Windows viewer is built with **MinGW** (MSVC is hard-blocked in
`CMakeLists.txt`), i.e. GCC — so `__builtin_cpu_supports`, the `-mavx2` per-file
flags, and the AVX2 intrinsics all compile, exactly like the existing Phase-5
SIMD that already ships on Windows.

| Change                                  | In the Windows viewer?           | Why                                                                                                                                                                                                                                                             |
| --------------------------------------- | -------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **V3** Tight 2-colour SIMD              | ✅ Yes                            | Shared `common/rfb` decode; MinGW = GCC, Windows x86 has AVX2 → runtime check passes.                                                                                                                                                                           |
| **V1** H.264 decode threading + padding | ⚠️ Only if that build uses libav | `H264DecoderContext::createContext()` prefers `H264LibavDecoderContext` when `HAVE_LIBAV`, else the Media-Foundation `H264WinDecoderContext`. A Windows build **without** ffmpeg uses MF (different decoder) and gets neither fix; **with** libav it gets both. |
| **V2** Async XShm / ShmCompletion       | ❌ No                             | `#if !defined(WIN32)` — MIT-SHM/X11 only. `waitForUpdate()` is a no-op on Windows; the present path is `Surface_Win32` (untouched). A Win32/GDI equivalent would be a separate change.                                                                          |
| Phase 5c (encode SIMD)                  | n/a to viewer                    | Server-side; the Windows package is viewer-only and never encodes.                                                                                                                                                                                              |

The FLTK-1.4 build fixes (`<X11/X.h>` in `touch.h`, `<FL/platform.H>` in
`vncviewer.cxx`) are X11-guarded or use the cross-platform FLTK header, so they
neither break nor change the Windows build.

---

## Hardware findings (RX 7600 / Navi 33, probed 2026-06-07)

Tested via `vainfo` and live `ffmpeg` encode probes on 192.168.2.196:

| Codec        | VA-API encode                                | Status                  |
| ------------ | -------------------------------------------- | ----------------------- |
| JPEG / MJPEG | `VAEntrypointEncPicture`                     | ❌ Not present           |
| H.264        | `VAProfileH264*`                             | ❌ Not present           |
| HEVC         | `VAProfileHEVC*`                             | ❌ Not present           |
| **AV1**      | `VAProfileAV1Profile0: VAEntrypointEncSlice` | ✅ Works at 52× realtime |

The only GPU encode path on this card is **AV1 via VA-API**. This changes
Phase 3: target AV1 (not H.264), which also has better compression and is
supported by RTX 3080 via NVENC (`av1_nvenc`, Ampere+).

---

## Remaining work

### X11 layer speedups (ordered by expected gain)

| #   | Item                                             | Location                     | Expected gain                                  |
| --- | ------------------------------------------------ | ---------------------------- | ---------------------------------------------- |
| X1  | ✅ Batch GetImage — single rect, not per-scanline | `vncHooks.c:346`             | Eliminates 1000+ X round-trips/frame           |
| X2  | ✅ DRI3 dirty-region-aware sync (bounded ops)     | `vncDRI3.c`, `vncDRI3Draw.c` | Region vs whole-surface GPU↔CPU copy           |
| X3  | ✅ PollingManager SIMD comparison (AVX2)          | `PollingManager.cxx:203-224` | 4–8× dirty-scan throughput                     |
| X4  | Activity-weighted poll scan order                | `PollingManager.cxx:43-48`   | Halves latency for active windows              |
| X5  | DRM sync fences — async `gbm_bo_map`             | `vncDRI3.c:297,358`          | Overlaps encode with GPU readback              |
| X6  | MIT-SHM double-buffer (x0vncserver)              | `Image.cxx:261`              | Removes one capture/encode serialization point |
| X7  | Present extension + DRI3 flip                    | `vncPresent.c:86`            | True zero-copy for GL/Vulkan desktops          |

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

#### ~~X2 — DRI3 dirty-region-aware sync~~ — ✅ DONE (2026-06-16)
Every wrapped GC operation on a DRI3 (GPU-backed) pixmap synced the **whole
pixmap** from the GPU before the op and back afterwards (each marked
`/* FIXME: Compute what we need to sync */`) — a full `gbm_bo_map` +
`pixman_blt` of the entire surface per drawing call.

Added region-limited sync helpers (`vncDRI3SyncDrawableRegion{To,From}GPU` /
`vncDRI3SyncPixmapRegion`) that `gbm_bo_map` and blit only the affected
rectangle, and used them for the operations whose touched area is exactly known:
**PutImage, CopyArea, CopyPlane** (their dst rect) and **PolyFillRect** (the
bounding box of its rects — an upper bound, safe since the GC clip only shrinks
the real write). The region is clamped to the buffer, so an over-estimate is
safe.

**Coordinate safety:** drawable→pixmap translation is only applied where it is
provably `op + drawable-origin` — a pixmap drawable, or a window backed directly
by the **screen pixmap**. Redirected/composited windows use a window-local pixmap
whose mapping isn't derived here, so they (and all other ops:
lines/arcs/text/Render) **fall back to the original whole-pixmap sync** — always
correct.

**Validation:** local Xvnc relinked against the updated rfb (remote build host
unreachable). A hardware-GL client (`glxgears` on the AMD RX 6400 via DRI3)
renders **correctly** through the viewer with no corruption and no crash, and
unthrottled throughput is unchanged (~1100 fps) — i.e. **no regression**. A
direct speed-up isn't separately measurable with glxgears because it whole-window
GPU-Presents and doesn't exercise the partial *CPU-draw-onto-a-GPU-pixmap* path
this optimises; that benefit is **by construction** (region vs. whole-surface
copy). Note glxgears' on-screen FPS is Present/vblank-throttled (~1.4 fps); use
`vblank_mode=0` to see real throughput.

Files: `unix/xserver/hw/vnc/vncDRI3.{c,h}`,
`unix/xserver/hw/vnc/vncDRI3Draw.c`.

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

### Phase 3b — Server-side AV1 encoder via VA-API / NVENC — HIGHEST GPU IMPACT
The **CPU** H.264 encoder (Phase 3, done) ships today on every stock viewer.
AV1 is the **GPU/custom-client** follow-on: better compression than H.264, and on
the RX 7600 it is the *only* GPU encode entrypoint (no H.264/HEVC via VA-API).
Unlike H.264, **no stock client decodes an "AV1" RFB encoding** — this needs a new
encoding number and a matching custom viewer (or wiring AV1 into the viewer's
libav decoder). Clients that don't advertise it fall back to Tight/ZRLE.

> Note: H.264 *software* encode (libx264, Phase 3) and AV1 *GPU* encode solve
> different problems — H.264 = compatibility + CPU; AV1 = ratio + GPU offload.
> Both can coexist.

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

**Done:** Phase 5 (SIMD PixelFormat), 5c (encode-analysis SIMD), X1 (Batch
GetImage), X2 (DRI3 region sync), X3 (PollingManager SIMD), X4 (activity-weighted
scan), Phase 3 (H.264 encoder), V1/V2/V3 (viewer decode + present).

**Remaining, in order:**
1. **X5 — DRM sync fences** (`vncDRI3.c`) — overlap encode with GPU readback via async `gbm_bo_map`
2. **X6 — MIT-SHM double-buffer** (`Image.cxx:261`) — overlap capture and encode in x0vncserver
3. **X7 — Present + DRI3 flip** (`vncPresent.c:86`) — true zero-copy for GL/Vulkan apps; currently reports `PresentCapabilityNone`
4. **V2 for Windows** — a Win32/GDI equivalent of the async-present latency win (the X11 version doesn't apply on Windows)
5. **Phase 3b (AV1 encoder, VA-API path first)** — better ratio than H.264 for a *custom* client; RX 7600 ready, start with `VaapiAv1EncoderContext` using libva directly
6. **Phase 5b wiring** — needs NVIDIA or Intel Gen9+ for JPEG; block on GPU availability
7. **Phase 4 (GPU readback)** — last; pairs with Phase 3b for zero-copy

---

## Build notes
- Default build: no GPU/CUDA dependencies. All GPU features opt-in via CMake
  and runtime parameters.
- Runtime parameters: `EncodeThreads`, `JpegGpuMode`, `JpegGpuStrict`.
- SIMD: always compiled (GCC/Clang); runtime-guarded by `__builtin_cpu_supports`.
  No new CMake option needed. SIMD TUs (each `-mavx2`/`-msse4.1` per-file):
  `PixelFormatSSSE3`, `PixelFormatAVX2`, `EncodeManagerSIMD` (5c),
  `TightDecoderSIMD` (V3).
- H.264 **encoder** (Phase 3): built under `HAVE_LIBAV` (the same libav that
  `ENABLE_H264` already pulls in for the decoder). Needs a libav H.264 **encoder**
  at runtime (`libx264`/`libopenh264`); `EncodeManager::supported()` won't
  advertise H.264 otherwise. No new CMake option.
- GPU JPEG: `ENABLE_NVJPEG` (CUDA) and `ENABLE_VAAPI` (libva); both off by default.
- AV1 encode (3b): will add `ENABLE_AV1` option; VA-API path reuses `ENABLE_VAAPI`
  detection already in tree.

---

## Test environment

### ⚠️ Remote build host is DOWN (as of 2026-06-16)
**`192.168.2.196` is unreachable** ("No route to host"), so `goCompileTest.sh`
and the remote path of `goRunNewServer.sh` do **not** work. The 2026-06-14..16
pass was built and tested **entirely locally** on the dev box / VNC client
(**192.168.2.105**, "fedora", AMD RX 6400, Fedora 44, FLTK 1.4.5, AVX2). The
former remote machine details (i5-12400F, RX 7600, NFS `/mnt/nfs/tigervnc`,
`/home/lucienmp/tiger/build/`) are retained below for when it returns.

### Local build (current, works on 192.168.2.105)
- **Viewer + rfb + x0vncserver + perf tools** — `build-viewer/`:
  ```
  cmake -G Ninja -S tigervnc -B build-viewer \
    -DBUILD_VIEWER=ON -DENABLE_H264=ON -DENABLE_VAAPI=OFF \
    -DZLIB_PROVIDER=auto -DOK_FLTK_VERSION=ON
  cmake --build build-viewer -- -j8
  ```
  `-DOK_FLTK_VERSION=ON` bypasses the stale "FLTK must be 1.3" check (Fedora 44
  ships 1.4.5; the viewer needed the `<X11/X.h>`/`<FL/platform.H>` include fixes,
  now committed). **Do not use the old `build/` CMake** — it was configured
  against the now-missing `/mnt/nfs/tigervnc` and `cmake --build build` fails
  trying to reconfigure.
- **Xvnc** — relink the existing `build/unix/xserver` autotools tree against the
  fresh `build-viewer` rfb (it builds the rfb library, so `build/`'s CMake isn't
  needed):
  1. Fix the two NFS-dangling symlinks → local source:
     `ln -sf …/unix/common/RandrGlue.h …/hw/vnc/RandrGlue.h` and
     `ln -sf …/unix/xserver/hw/vnc/XorgGlue.h …/hw/vnc/XorgGlue.h`.
  2. For **hw/vnc** source edits (e.g. `vncDRI3.c`): the build uses **stale
     copies**, not symlinks — `cp` the edited `.c/.h` into
     `build/unix/xserver/hw/vnc/`.
  3. If an autotools reconfigure cascade fires ("cannot run C compiled
     programs"), freeze mtimes: `touch -t 202001010000` the maintainer files
     (`configure*`, `Makefile.in`, `aclocal.m4`, `*.m4`) then `touch` the
     generated ones (`Makefile`, `config.status`, `*config.h`).
  4. Build/relink:
     ```
     cd build/unix/xserver/hw/vnc
     make -j8 Xvnc \
       TIGERVNC_SRCDIR=/home/lucienmp/tiger/tigervnc \
       TIGERVNC_BUILDDIR=/home/lucienmp/tiger/build-viewer \
       CPPFLAGS="-I. -I/home/lucienmp/tiger/tigervnc/common -I/home/lucienmp/tiger/tigervnc/unix/common"
     ```

### Local test as the `xtest` user
`xtest@localhost` SSH works (`~/.ssh/lmpshared.priv`). Run the server **as
xtest**; connect the viewer as yourself (VNC is just a TCP port).
- `goLocalTest.sh` — brings up `build-viewer` **x0vncserver** as xtest on
  `:5`/**5906** (display provided by the existing Xvnc binary).
- **Full Xvnc** (all server features) — start directly as xtest, e.g.
  `Xvnc :8 -rfbport 5908 -SecurityTypes None -geometry 1680x1050 -depth 24 -fp built-ins -EncodeThreads 6`.
- Connect: `build-viewer/vncviewer/vncviewer -SecurityTypes None localhost:5908`
  (add `-AutoSelect 0 -PreferredEncoding H.264` to exercise the H.264 path).
- **DRI3 testing**: `glxgears` runs on the AMD RX 6400 via DRI3
  (`/dev/dri/renderD128`). Its on-screen FPS is Present/vblank-throttled
  (~1.4 fps); use `vblank_mode=0 glxgears` for real throughput.

### Standalone perf/correctness harnesses (not in-tree; under `/home/lucienmp/tiger/`)
`h264perf.cxx` (+ `goH264Perf.sh`), `encsimd_test.cxx`, `analyse_test.cxx`,
`tightpal_test.cxx` — built directly against `build-viewer`'s static libs; used
for the V1 / 5c / V3 measurements above.

### Viewer compatibility / FLTK
A matching **1.16.80 viewer now builds against FLTK 1.4.5** (the earlier blocker).
The parallel-encoding `Rect too big` bug is fixed (Phase 2). A leftover
uncommitted clang-format reformat of `vncviewer.cxx`/`touch.h` (broke the FLTK
1.4 build) is parked in `git stash`, not discarded.

### Geometry
Xvnc starts at **1680×1050**. Starting at a different resolution causes RandR to
resize the virtual framebuffer on first client connect, racing with the initial
framebuffer update.
