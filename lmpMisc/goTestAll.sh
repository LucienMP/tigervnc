#!/bin/bash
# goTestAll.sh — run every available TigerVNC test in one pass.
#
# Runs each suite, records PASS / FAIL / SKIP, prints a summary, and exits
# non-zero if anything actually failed. A SKIP is never a failure: suites
# whose prerequisites are missing say so and are counted separately, so the
# run degrades cleanly on a machine that cannot host all of them.
#
#   1. SIMD harnesses   encsimd / tightpal / analyse  (correctness + perf)
#   2. Unit tests       tests/unit via ctest          (needs gtest-devel)
#   3. Perf tools       convperf, decperf, encperf, fbperf
#   4. End-to-end       x0vncserver serving RFB as $VNC_USER
#   5. Benchmarks       goMeasureX1.sh, goH264Perf.sh  (opt-in, --bench)
#
# Usage:
#   ./goTestAll.sh              # suites 1-4
#   ./goTestAll.sh --bench      # also the long benchmarks (suite 5)
#   ./goTestAll.sh --quick      # correctness only: suites 1-2
#   ./goTestAll.sh --list       # show what would run, and why anything skips
#
# Environment: BUILD_DIR, VIEWER_BUILD_DIR, VNC_USER etc. come from common.sh.
#   RFB_CAPTURE=<file.rfb>   session capture for decperf/encperf
#   H264_STREAMS=<dir>       directory holding ms.264 / ss.264

# Deliberately no `set -e`: a failing suite must not abort the run, or the
# later suites and the summary are lost. Failures are captured per test.
set -uo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

WANT_BENCH=0
QUICK=0
LIST_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --bench) WANT_BENCH=1 ;;
    --quick) QUICK=1 ;;
    --list)  LIST_ONLY=1 ;;
    -h|--help) sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "Unknown argument: $arg (try --help)" >&2; exit 1 ;;
  esac
done

LOGDIR="${LOGDIR:-${TMPDIR:-/tmp}/goTestAll.$$}"
mkdir -p "$LOGDIR"

RESULTS=()
NPASS=0; NFAIL=0; NSKIP=0

pass() { RESULTS+=("PASS|$1|${2:-}"); NPASS=$((NPASS+1));
         printf '   \033[32mPASS\033[0m  %s\n' "$1"; }
fail() { RESULTS+=("FAIL|$1|${2:-}"); NFAIL=$((NFAIL+1));
         printf '   \033[31mFAIL\033[0m  %s  (%s)\n' "$1" "${2:-}"; }
skip() { RESULTS+=("SKIP|$1|${2:-}"); NSKIP=$((NSKIP+1));
         printf '   \033[33mSKIP\033[0m  %s  — %s\n' "$1" "${2:-}"; }

section() { printf '\n=== %s %s\n' "$1" \
            "$(printf '%*s' $((60 - ${#1})) '' | tr ' ' '=')"; }

# run_test <name> <logfile> <command...>
# Runs the command with output to the log, then PASS/FAIL on its exit status.
run_test() {
  local name="$1"; shift
  local log="$1"; shift
  if [ "$LIST_ONLY" = "1" ]; then
    printf '   WOULD RUN  %s\n' "$name"; return 0
  fi
  if "$@" > "$log" 2>&1; then
    pass "$name"
  else
    local rc=$?
    fail "$name" "exit $rc, log: $log"
    sed -n '$p' "$log" 2>/dev/null | sed 's/^/          /'
  fi
}

cleanup() {
  # The test account is a throwaway; clearing it is the reliable teardown.
  if [ "${STARTED_SERVERS:-0}" = "1" ]; then
    vnc_kill_all >/dev/null 2>&1 || true
  fi
}
trap cleanup EXIT

echo "===================================================="
echo "  TigerVNC test run"
echo "  source : $SRC_DIR"
echo "  build  : $BUILD_DIR"
echo "  logs   : $LOGDIR"
echo "===================================================="

# ── 1. SIMD harnesses ───────────────────────────────────────────────────────
section "1. SIMD correctness + perf"
if [ ! -d "$BUILD_DIR/common/rfb" ]; then
  skip "simd harnesses" "no build at $BUILD_DIR — run ./goCompile.sh --local"
else
  for t in encsimd_test tightpal_test analyse_test roundtrip_test region_test solidregion_test rleheuristic_test tightenc_test h264enc_test capreport_test; do
    run_test "$t" "$LOGDIR/$t.log" "$LMPMISC_DIR/goSimdTest.sh" "$t"
  done
fi

# ── 2. Unit tests ───────────────────────────────────────────────────────────
section "2. Unit tests (tests/unit)"
if [ ! -d "$BUILD_DIR/tests/unit" ]; then
  if ! rpm -q gtest-devel >/dev/null 2>&1 && ! pkg-config --exists gtest 2>/dev/null; then
    skip "tests/unit" "gtest-devel not installed — see ./goPreReq.sh"
  else
    skip "tests/unit" "gtest present but targets not generated — goCompile.sh --clean"
  fi
elif ! command -v ctest >/dev/null 2>&1; then
  skip "tests/unit" "ctest not found"
else
  run_test "tests/unit (ctest)" "$LOGDIR/ctest.log" \
           ctest --test-dir "$BUILD_DIR/tests/unit" --output-on-failure
fi

if [ "$QUICK" = "1" ]; then
  echo ""
  echo "(--quick: stopping after correctness suites)"
else

# ── 3. Perf tools ───────────────────────────────────────────────────────────
section "3. Perf tools (tests/perf)"
PERF="$BUILD_DIR/tests/perf"

if [ -x "$PERF/convperf" ]; then
  run_test "convperf" "$LOGDIR/convperf.log" "$PERF/convperf"
else
  skip "convperf" "not built"
fi

# decperf/encperf replay a recorded RFB session. ./goRecordCapture.sh makes
# one; RFB_CAPTURE overrides the search.
CAPTURE="${RFB_CAPTURE:-}"
if [ -z "$CAPTURE" ]; then
  for c in "$BUILD_DIR"/capture.rfb "$PERF/results"/*.rfb "$SRC_DIR"/*.rfb; do
    [ -f "$c" ] && { CAPTURE="$c"; break; }
  done
fi

if [ ! -x "$PERF/decperf" ]; then
  skip "decperf" "not built"
elif [ -z "$CAPTURE" ]; then
  skip "decperf" "no RFB capture — run ./goRecordCapture.sh"
else
  run_test "decperf" "$LOGDIR/decperf.log" "$PERF/decperf" "$CAPTURE"
fi

# encperf resumes at RFBSTATE_NORMAL, so it needs the cut taken *after*
# ServerInit and the geometry passed explicitly — that message is the only
# place it appears, and encperf never reads it.
ENC_CAPTURE="${CAPTURE%.rfb}-normal.rfb"
ENC_ARGS_FILE="${CAPTURE}.encargs"
if [ ! -x "$PERF/encperf" ]; then
  skip "encperf" "not built"
elif [ -z "$CAPTURE" ] || [ ! -f "$ENC_CAPTURE" ]; then
  skip "encperf" "no post-ServerInit capture — run ./goRecordCapture.sh"
elif [ ! -f "$ENC_ARGS_FILE" ]; then
  skip "encperf" "no geometry sidecar beside $CAPTURE — re-run ./goRecordCapture.sh"
else
  # shellcheck disable=SC2046  # word splitting is intended: these are flags
  run_test "encperf" "$LOGDIR/encperf.log" \
           "$PERF/encperf" $(cat "$ENC_ARGS_FILE") "$ENC_CAPTURE"
fi

# fbperf needs FLTK, so it only exists in a BUILD_VIEWER=ON tree — usually
# the separate viewer build, not the server one.
FBPERF=""
for cand in "$PERF/fbperf" "$VIEWER_BUILD_DIR/tests/perf/fbperf"; do
  [ -x "$cand" ] && { FBPERF="$cand"; break; }
done
if [ -z "$FBPERF" ]; then
  skip "fbperf" "not built — ./goCompileViewer.sh --local, then build the fbperf target"
elif [ -z "${DISPLAY:-}" ]; then
  # It opens a real window, so it needs a display to draw into.
  skip "fbperf" "no DISPLAY set"
else
  run_test "fbperf" "$LOGDIR/fbperf.log" "$FBPERF"
fi

# ── 4. End-to-end ───────────────────────────────────────────────────────────
section "4. End-to-end (x0vncserver as $VNC_USER)"

# Any X server will do for the pixels; the binary under test is x0vncserver.
DISPLAY_SRV="$XVNC_BIN"
[ -x "$DISPLAY_SRV" ] || DISPLAY_SRV="$(command -v Xvnc 2>/dev/null || true)"

if [ "$LIST_ONLY" = "1" ]; then
  printf '   WOULD RUN  end-to-end RFB handshake\n'
elif [ ! -x "$X0VNC_BIN" ]; then
  skip "end-to-end" "x0vncserver not built"
elif [ -z "$DISPLAY_SRV" ]; then
  skip "end-to-end" "no Xvnc available to host the test display"
else
  E2E_DPY="${E2E_DPY:-9}"
  E2E_PORT=$((5900 + E2E_DPY + 1))
  vnc_grant_traversal "$X0VNC_BIN" >/dev/null 2>&1
  STARTED_SERVERS=1

  if vnc_ssh bash -s > "$LOGDIR/e2e.log" 2>&1 <<EOF
set -uo pipefail
pkill -u "\$(id -un)" -f "X.*:$E2E_DPY\b" 2>/dev/null
sleep 1
rm -f /tmp/.X${E2E_DPY}-lock /tmp/.X11-unix/X${E2E_DPY} 2>/dev/null
nohup "$DISPLAY_SRV" :$E2E_DPY -rfbport $((E2E_PORT + 100)) -SecurityTypes None \
  -geometry 1024x768 -depth 24 -fp built-ins </dev/null >/tmp/e2e_xvnc.log 2>&1 &
for i in \$(seq 1 20); do [ -S /tmp/.X11-unix/X${E2E_DPY} ] && break; sleep 0.5; done
[ -S /tmp/.X11-unix/X${E2E_DPY} ] || { echo "display did not start"; tail -5 /tmp/e2e_xvnc.log; exit 1; }
nohup "$X0VNC_BIN" -display :$E2E_DPY -rfbport $E2E_PORT -SecurityTypes None \
  </dev/null >/tmp/e2e_x0vnc.log 2>&1 &
sleep 2
pgrep -u "\$(id -un)" -f "x0vncserver.*$E2E_PORT" >/dev/null || {
  echo "x0vncserver did not start"; tail -5 /tmp/e2e_x0vnc.log; exit 1; }
echo "servers up on :$E2E_DPY / port $E2E_PORT"
EOF
  then
    pass "server bring-up (:$E2E_DPY, port $E2E_PORT)"

    # Prove it actually speaks RFB rather than merely holding the port open.
    greeting="$(timeout 10 bash -c "
        exec 3<>/dev/tcp/127.0.0.1/$E2E_PORT || exit 1
        head -c 12 <&3" 2>/dev/null)"
    if [[ "$greeting" == RFB\ * ]]; then
      pass "RFB handshake"
      printf '          server greeting: %s\n' "${greeting//$'\n'/}"
    else
      fail "RFB handshake" "expected 'RFB xxx.xxx', got '${greeting:-<nothing>}'"
    fi
  else
    fail "server bring-up" "log: $LOGDIR/e2e.log"
    sed -n '$p' "$LOGDIR/e2e.log" 2>/dev/null | sed 's/^/          /'
  fi
  vnc_kill_all >/dev/null 2>&1 || true
  STARTED_SERVERS=0
fi

# ── 5. Benchmarks (opt-in) ──────────────────────────────────────────────────
section "5. Benchmarks (--bench)"
if [ "$WANT_BENCH" != "1" ]; then
  skip "benchmarks" "not requested — pass --bench to include"
else
  if [ ! -x "$XVNC_BIN" ]; then
    skip "goMeasureX1" "Xvnc not built"
  elif [ -z "${DISPLAY:-}" ]; then
    skip "goMeasureX1" "needs a local DISPLAY for its viewer"
  else
    # goMeasureX1.sh exits 2 when it obtained no measurement at all. That is
    # neither a pass nor a regression, so report it as a skip with the reason
    # rather than letting a benchmark that measured nothing count as success.
    "$LMPMISC_DIR/goMeasureX1.sh" > "$LOGDIR/measurex1.log" 2>&1
    case $? in
      0) pass "goMeasureX1" ;;
      2) skip "goMeasureX1" \
              "ran, but measured nothing — vncGetScreenImage() is not reached by a stock Xvnc" ;;
      *) fail "goMeasureX1" "log: $LOGDIR/measurex1.log" ;;
    esac
  fi

  H264DIR="${H264_STREAMS:-/tmp}"
  if [ -f "$H264DIR/ms.264" ] || [ -f "$H264DIR/ss.264" ]; then
    run_test "goH264Perf" "$LOGDIR/h264perf.log" "$LMPMISC_DIR/goH264Perf.sh"
  else
    skip "goH264Perf" "no ms.264/ss.264 in $H264DIR — set H264_STREAMS=<dir>"
  fi
fi

fi  # end --quick guard

# ── Summary ─────────────────────────────────────────────────────────────────
if [ "$LIST_ONLY" = "1" ]; then
  echo ""
  echo "(--list: nothing was executed)"
  exit 0
fi

echo ""
echo "===================================================="
echo "  Summary"
echo "===================================================="
for r in "${RESULTS[@]}"; do
  IFS='|' read -r status name detail <<< "$r"
  printf '  %-5s %-34s %s\n' "$status" "$name" "$detail"
done
echo "===================================================="
printf '  %d passed, %d failed, %d skipped\n' "$NPASS" "$NFAIL" "$NSKIP"
echo "  logs: $LOGDIR"
echo "===================================================="

# Skips are not failures — only a real failure fails the run.
[ "$NFAIL" -eq 0 ] || exit 1
exit 0
