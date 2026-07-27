# TigerVNC Acceleration — Outstanding Work

Companion to `README.copilot.md`, which records what was built and measured.
This file records what is left: work not started, work blocked, and work whose
premise needs re-checking before more effort goes into it.

Branch: `speedups-rebased` — the 23 acceleration commits replayed onto current
`master` (post rfb client/server library split), plus the `lmpMisc` tooling.
**Not pushed.**

Last reviewed: 2026-07-27.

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

### 2.1 GPU JPEG offload (Phase 5b wiring) — blocked on both GPUs

`VaapiJpegBackend` is compiled in and its probe runs, but neither GPU in this
machine exposes a JPEG entrypoint at all, so it can never engage here:

| Device       | GPU                   | Encode support                       |
| ------------ | --------------------- | ------------------------------------ |
| `renderD128` | RX 6400 (Navi 24)     | none — no encode engine in this ASIC |
| `renderD129` | Vega 11 (Raven Ridge) | H.264 + HEVC `EncSlice`; **no JPEG** |

`VAProfileJPEGBaseline` is absent from both. Mesa's radeonsi does not expose
JPEG encode, so this is a driver/hardware limit, not a configuration mistake.
`README.copilot.md` already concluded Phase 5b needs NVIDIA or Intel Gen9+;
that still holds, and the AMD hardware present does not change it.

`NvJpegBackend` builds as a stub (`HAVE_NVJPEG` undefined). nVidia is unavailable.

### 2.2 H.264 encoder — only partly verifiable here

Phase 3 is marked done and validated. On this machine hardware encode is
possible **only** on `renderD129` (Vega 11). The discrete RX 6400 cannot encode
at all, so any test that picks the default render node silently gets the wrong
device. Worth pinning the node explicitly in whatever exercises it.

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

Note on 3b: the roadmap assumed an RX 7600. On the hardware actually present,
AV1 encode is unavailable — Navi 24 has no encoder and Vega 11 predates AV1.
This is now blocked on hardware too, not merely unstarted.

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

- **`speedups-rebased` is unpushed.** 32 commits ahead of `master`: the 23
  acceleration commits plus the `lmpMisc` tooling work. Decide whether it
  replaces `speedups` on the remote or lands separately.
- **`speedups` (the pre-rebase branch) is still on GitHub** at `b7b4c7fa`, on
  the old base `f9ccf87c`. It is a separate lineage, not an ancestor — the two
  branches share no post-`f9ccf87c` history, so replacing it needs a force
  push, not a fast-forward. Delete or retarget once the rebase is accepted.
- **Private LAN address in history.** `192.168.2.196` is baked into the pushed
  `speedups` branch. Scrubbing it means rewriting `helper tasks` and
  force-pushing; the adapted scripts no longer contain it.
- **`README.copilot.md` needs the §1.3 corrections.**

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
