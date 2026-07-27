#!/bin/bash
# goMeasureLatency.sh — damage-to-first-byte latency of x0vncserver.
#
# Brings up our Xvnc as a headless X display, points an x0vncserver at
# it, and runs rfblatency.py: per trial the frame clock is allowed to go
# idle, xsetroot flips the root colour, and the time until the first
# FramebufferUpdate byte is measured. Medians across trials isolate the
# server's fixed scheduling latency (Phase F's cold-damage fast path).
#
# Usage:
#   ./goMeasureLatency.sh                          # binary from $BUILD_DIR
#   ./goMeasureLatency.sh /path/to/x0vncserver     # explicit binary (A/B)
#   TRIALS=50 ./goMeasureLatency.sh ...
set -uo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

X0VNC="${1:-$X0VNC_BIN}"
MODE="${2:-}"
TRIALS="${TRIALS:-30}"
DPY="${DPY:-:7}"
DPYNUM="${DPY#:}"
PORT=$((5900 + DPYNUM + 10))   # keep clear of the display's own 59xx

[ -x "$X0VNC" ] || { echo "ERROR: no x0vncserver at $X0VNC"; exit 1; }
[ -x "$XVNC_BIN" ] || { echo "ERROR: no Xvnc at $XVNC_BIN"; exit 1; }

cleanup() {
  [ -n "${X0PID:-}" ] && kill "$X0PID" 2>/dev/null
  [ -n "${XPID:-}" ] && kill "$XPID" 2>/dev/null
  wait 2>/dev/null
  rm -f /tmp/.X${DPYNUM}-lock /tmp/.X11-unix/X${DPYNUM} 2>/dev/null
  true
}
trap cleanup EXIT

# Fresh display
pkill -f "Xvnc.*${DPY}\b" 2>/dev/null; sleep 0.5
rm -f /tmp/.X${DPYNUM}-lock /tmp/.X11-unix/X${DPYNUM} 2>/dev/null

"$XVNC_BIN" "$DPY" -geometry 1280x1024 -depth 24 -rfbport $((PORT + 100)) \
    -SecurityTypes None > /tmp/latency-xvnc.log 2>&1 &
XPID=$!
sleep 1
DISPLAY="$DPY" xsetroot -solid grey || { echo "ERROR: Xvnc not up"; exit 1; }

"$X0VNC" -display "$DPY" -rfbport "$PORT" -SecurityTypes None \
    > /tmp/latency-x0vnc.log 2>&1 &
X0PID=$!
sleep 1
kill -0 "$X0PID" 2>/dev/null || { echo "ERROR: x0vncserver died"; \
                                  tail -5 /tmp/latency-x0vnc.log; exit 1; }

# Small-damage mode needs the persistent trigger helper
case "${MODE:-}" in
  small|mid)
    export XDAMAGETRIGGER=/tmp/xdamagetrigger.$$
    gcc -O2 -o "$XDAMAGETRIGGER" "$LMPMISC_DIR/xdamagetrigger.c" -lX11 || exit 1
    # mid: just under the historical 1/4-screen SHM threshold, so the
    # old code path hauls ~1.3 MB through the X socket per update.
    [ "$MODE" = "mid" ] && export XDAMAGE_GEOM="100 100 800 400"
    ;;
esac

echo "binary: $X0VNC"
python3 "$LMPMISC_DIR/rfblatency.py" "$PORT" "$DPY" "$TRIALS" $MODE
