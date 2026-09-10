# Session Park — machine transfer handoff

Written 2026-07-29 against `PhaseM` @ `43a8871f`, on the local Ryzen 5 PRO
2400G box. This file exists so the work can be picked up on another machine
with nothing lost. It is a handoff record, not a task list — the task lists
live in the documents named in §4.

---

## 1. DO THIS FIRST — 17 commits exist only on this disk

`git ls-remote origin` has `master`, `speedups`, and `speedups-rebased`
(@ `d3b99099`) and **nothing else**. All ten phase branches are local only.
Phases A through N — every commit after `d3b99099` — exist on this machine
and nowhere else. Losing the disk loses them.

```bash
cd /home/lucienmp/tigervnc
git push -u origin PhaseM          # saves all 17 commits
```

One push is enough. `PhaseM` is a linear descendant of `d3b99099` and
contains every other phase branch as an ancestor (verified with
`git merge-base --is-ancestor` for A..I). The nine other `Phase*` branches
are only markers along that same chain; push them individually only if the
per-phase history matters to you as separate refs:

```bash
git push origin PhaseA PhaseB PhaseC PhaseD PhaseE PhaseF PhaseG PhaseH PhaseI
```

Working tree is clean and there are no stashes, so the push captures
everything.

---

## 2. What does NOT come across with a push

None of this is in git. Decide per item whether to copy, rebuild, or drop.

| Path                      | Size | What it is                                                  | Recommendation                                              |
| ------------------------- | ---- | ----------------------------------------------------------- | ----------------------------------------------------------- |
| `~/tigervnc-build`        | 328M | server + Xvnc build, incl. the recorded RFB captures        | rebuild; re-record captures                                 |
| `~/tigervnc-build-viewer` | 159M | viewer + `fbperf` build                                     | rebuild                                                     |
| `~/tigervnc-cache`        | 4.9M | xorg-server 21.1.23 tarball                                 | re-downloads automatically                                  |
| `~/tiger/tigervnc`        | 40M  | the original pre-rebase checkout                            | historical; the `tiger` git remote points here              |
| `~/newtiger/tigervnc`     | 539M | the other unfinished attempt, source for §6 of the todo doc | copy if you want that cross-reference to stay live          |
| `~/README.speedup.md`     | 16K  | comparison write-up referenced by §6                        | **copy this** — it is referenced but lives outside the repo |

Two dangling references to fix on the new machine:

- The **`tiger` remote is a local path** (`/home/lucienmp/tiger/tigervnc`).
  It will not resolve elsewhere. `git remote remove tiger` unless you copy
  that tree too.
- `README.ai-todo.md` §6 cites `/home/lucienmp/newtiger/tigervnc` and
  `/home/lucienmp/README.speedup.md` by absolute path.

Everything under `lmpMisc/` **is** in git and derives its paths from the
checkout location (`lmpMisc/common.sh`), so the tooling itself transfers
cleanly and needs no editing.

---

## 3. Rebuilding on the new machine

```bash
sudo ./lmpMisc/goPreReq.sh            # all build + test prerequisites
./lmpMisc/goCompile.sh --local        # rfb libs, x0vncserver, Xvnc
./lmpMisc/goCompileViewer.sh --local  # vncviewer
cmake --build "$(pwd)-build-viewer" --target fbperf -- -j"$(nproc)"
./lmpMisc/goRecordCapture.sh          # RFB capture for decperf/encperf
./lmpMisc/goTestAll.sh                # expect 17 passed / 0 failed
```

Requirements the prereq script covers, worth knowing because each cost time
to find: `xorg-x11-font-utils` (autoreconf dies without it),
`xorg-x11-util-macros`, `xorg-x11-xtrans-devel`, `gtest-devel` (without it
CMake skips `tests/unit` silently and ninja still exits 0), and `xrefresh`
(absent, `goMeasureX1.sh` drives almost no load while appearing to run).

After installing `gtest-devel` on an existing build tree you must run
`goCompile.sh --clean` — the script skips cmake whenever `build.ninja`
exists, so the `tests/unit` targets are otherwise never generated.

A test account is needed: user `vncuser`, password `pass`, in groups
`video` and `render`. `lmpMisc/common.sh` reaches it by SSH key if one
exists and falls back to the password. Its processes are killed wholesale
between runs, so it must stay a throwaway account.

---

## 4. Where the state is written down

| Document                      | Role                                                               | Freshness                                                              |
| ----------------------------- | ------------------------------------------------------------------ | ---------------------------------------------------------------------- |
| `README.ai-phases-results.md` | what was built and measured, phases A–N, plus the fleet comparison | current — companion of record                                          |
| `README.ai-todo.md`           | what is left: decisions, blocks, unstarted work                    | current as of `43a8871f`                                               |
| `README.ai-implement.md`      | the phase plan being executed                                      | as written                                                             |
| `README.copilot.md`           | the original roadmap                                               | **stale since 2026-06-24** — prefer the phases doc where they disagree |

---

## 5. The fleet

| Machine             | Hardware                                           | Used for                       |
| ------------------- | -------------------------------------------------- | ------------------------------ |
| local (this box)    | Ryzen 5 PRO 2400G, Zen1 4C/8T, AVX2, Vega 11 VAAPI | all phase development          |
| `supercomputer.bba` | 2× Xeon Gold 6146, Skylake-SP, 48T, AVX-512        | Phase I AVX-512 tier           |
| `devbox1.bba`       | i5-12400F (12T) + RX 7600, Navi 33/RDNA3           | fleet measurements, AV1 encode |

Driven by `lmpMisc/goRemoteAvx512.sh` and `lmpMisc/goRemoteVaapi.sh`. Both
need SSH access from wherever the new machine is; neither needs `-devel`
packages or sudo on the remote.

If the new machine has different silicon, the Phase I ISA tiering and the
VAAPI probe both detect at runtime, so nothing needs editing — but the
absolute numbers in the results doc are per-machine and should not be
compared across a hardware change without re-baselining.

---

## 6. Immediate next actions, in order

1. **Push `PhaseM`** (§1). Nothing else matters until this is done.
2. Copy `~/README.speedup.md`, and `~/newtiger/tigervnc` if the §6
   cross-reference should stay live.
3. On the new machine: rebuild (§3), confirm **17 passed / 0 failed**.
4. Decide the branch question recorded in `README.ai-todo.md` §5 — ten phase
   branches, or collapse to one before pushing further.
5. Resume from `README.ai-todo.md`. The open work is Phase J/K/L (NVENC leg,
   HEVC/AV1 rect encodings, GPU JPEG wiring), encode off the event thread,
   and the §7 hybrid encoder whose prerequisites now exist.

---

## 7. Known-open items worth not rediscovering

- **`-GetImageBatch` optimises an unreachable path.** `vncGetScreenImage()`
  is reachable only via `grabRegion()`'s shadow-framebuffer branch, and
  `xvnc.c` always supplies a real framebuffer pointer. Measured: 859 Mpixels
  encoded, zero calls. Still unresolved — see `README.ai-todo.md` §1.1.
- **`useRLE` is always true** (`EncodeManager.cxx`), making `encoderBitmap`
  and `encoderIndexed` dead code. This is **upstream** code, not introduced
  here — `bec6c441` only duplicated it into the worker path. Phase C added a
  real heuristic; the upstream report has not been filed.
- **AV1 payloads need a Temporal Delimiter OBU.** Mesa's `av1_vaapi` emits
  none, so a raw stream fails `av1_frame_merge`. A Phase K requirement.
- **Duplicate parameter registration** (`MaxCutText`, `SecurityTypes`) in
  anything linking both `rfbserver` and `rfbclient`. Benign now, but
  `390a7012` turns ambiguous parameter *use* into an exception.
- **`192.168.2.196` is in the pushed `speedups` branch history.** Scrubbing
  means rewriting `helper tasks` and force-pushing. The current scripts no
  longer contain it.
