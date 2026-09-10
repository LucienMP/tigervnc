# NEWPROMPT — session 01 (resume after machine transfer)

Paste the block below as the first message of a fresh Claude Code session in
the new checkout. Everything above the rule is context for you, not for it.

Before pasting, confirm on the new machine:

- `git log --oneline -1` shows `43a8871f` or later on branch `PhaseM`
- `~/README.speedup.md` was copied across, if §6 of the todo doc matters
- the `vncuser` test account exists (password `pass`, groups `video`,
  `render`)

---

I'm resuming TigerVNC encoding-acceleration work after moving machines. The
repo is at <PATH>, on branch `PhaseM`.

Read these first, in order — they carry all the state and are current:

- `TODO.md` — the handoff record from the previous machine. Start here.
- `README.ai-phases-results.md` — what was built and measured across phases
  A–N, plus the cross-fleet comparison. This is the companion of record.
- `README.ai-todo.md` — what is left: decisions pending, hardware blocks,
  unstarted work, and the §7 hybrid-encoder design.
- `README.ai-implement.md` — the phase plan being executed.

Do NOT trust `README.copilot.md`; it has been stale since 2026-06-24 and its
environment section is wrong. Where it disagrees with the phases doc, the
phases doc wins.

First, establish that the new machine reproduces the previous state:

1. Work through `TODO.md` §3 — prerequisites, server build, viewer build,
   the `fbperf` target, and a fresh RFB capture.
2. Run `./lmpMisc/goTestAll.sh`. It should report **17 passed, 0 failed**.
   Anything less is an environment problem on this machine, not a
   regression in the branch — diagnose it before touching any source.
3. Tell me the hardware you find (CPU ISA tiers, GPUs, VAAPI entrypoints).
   `lmpMisc/goGetGPUinfo.sh` and `lmpMisc/simdbench.cxx` cover it. The
   absolute figures in the results doc are per-machine, so if the silicon
   differs we need a re-baseline before comparing anything to them.

Then stop and confirm with me before starting new work.

When we do continue, the open items are in `README.ai-todo.md`: Phase J/K/L
(NVENC leg, HEVC/AV1 rect encodings, GPU JPEG wiring), moving encode off the
event thread, and the §7 adaptive hybrid encoder whose prerequisites now
exist. Phase K in particular must carry the AV1 Temporal-Delimiter finding
into its payload format — Mesa's `av1_vaapi` emits no TD OBUs and the raw
stream is not decodable without one.

Ground rules that earned their place over the previous sessions:

- Measure, don't assume. Several "optimisations" here turned out to target
  code that never executes — `-GetImageBatch` is the standing example. If a
  benchmark reports no measurement, that is a result to investigate, not a
  pass to record.
- Never let a test report success when it measured nothing. `goMeasureX1.sh`
  exits 2 for exactly this reason and `goTestAll.sh` maps that to a skip.
- Verify line numbers and package names before asserting them. Both have
  bitten this work before.
- Prefer the `lmpMisc/` scripts over ad-hoc commands; they derive their paths
  from the checkout and run servers as `vncuser`, whose processes are cleared
  between runs.
