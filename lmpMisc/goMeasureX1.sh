#!/bin/bash
# goMeasureX1.sh — Benchmark vncGetScreenImage batch vs per-scanline GetImage
#
# Drives continuous full-screen updates through the Xvnc capture path and
# reads server-side timing stats from the Xvnc log.
#
# Usage:
#   ./goMeasureX1.sh            run both modes, print comparison
#   ./goMeasureX1.sh batch      run batch mode only
#   ./goMeasureX1.sh serial     run serial mode only
#
# Requires: a built Xvnc (see goCompile.sh); local DISPLAY for vncviewer.
# Runs against $REMOTE, which defaults to this machine.

set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

REMOTE="${REMOTE:-$VNC_HOST}"
SSH_KEY="${SSH_KEY:-$HOME/.ssh/lmpshared.priv}"
CUSTOM_XVNC="$XVNC_BIN"
WORKLOAD_SECS="${WORKLOAD_SECS:-20}"
# Must match VNC_GETIMAGE_STAT_INTERVAL in unix/xserver/hw/vnc/vncHooks.c —
# the server only logs a stats line every that many captures.
STAT_INTERVAL=500
VNC_PORT=5906

MODE="${1:-both}"
LOCAL_DISPLAY="${DISPLAY:-:1}"

# Run the measurement commands as the test account, so the servers under test
# never run as the invoking user.
ssh_cmd() {
  VNC_HOST="$REMOTE" vnc_ssh "$@"
}

# ---------------------------------------------------------------------------
# Run one measurement pass with the given GetImageBatch setting (0 or 1)

run_pass() {
  local batch="$1"
  local label="$2"

  echo ""
  echo "==> Pass: $label (GetImageBatch=$batch, ${WORKLOAD_SECS}s workload)"

  # Kill any existing Xvnc on :5 (use lock file to avoid pkill self-kill bug)
  ssh_cmd '[ -f /tmp/.X5-lock ] && kill "$(cat /tmp/.X5-lock)" 2>/dev/null; true
           sleep 0.4
           rm -f /tmp/.X5-lock /tmp/.X11-unix/X5 2>/dev/null; true'

  # Start fresh Xvnc
  ssh_cmd "bash -s" <<REMOTE
set -euo pipefail
nohup $CUSTOM_XVNC :5 \
  -rfbport $VNC_PORT \
  -SecurityTypes None \
  -geometry 1680x1050 -depth 24 \
  -fp built-ins \
  -GetImageBatch=$batch \
  -Log '*:stderr:30' \
  </dev/null >/tmp/xvnc.log 2>&1 &

for i in \$(seq 1 20); do
  [ -S /tmp/.X11-unix/X5 ] && break
  sleep 0.3
done
[ -S /tmp/.X11-unix/X5 ] || { echo "ERROR: Xvnc did not start"; cat /tmp/xvnc.log; exit 1; }

# Start a minimal desktop for the viewer to see
DISPLAY=:5 nohup openbox </dev/null >/dev/null 2>&1 &
sleep 0.2
DISPLAY=:5 nohup xterm -e 'yes XXXXXXXXXXXXXXXXXXXX | head -10000000' </dev/null >/dev/null 2>&1 &
sleep 0.5
echo "Xvnc :5 ready"
REMOTE

  # Connect local vncviewer so the server actually encodes and captures
  echo "    Connecting local vncviewer on $LOCAL_DISPLAY..."
  DISPLAY="$LOCAL_DISPLAY" vncviewer \
    -SecurityTypes None \
    -FullColour \
    -ViewOnly \
    -geometry 800x600+0+0 \
    "$REMOTE::$VNC_PORT" \
    >/dev/null 2>&1 &
  local viewer_pid=$!
  sleep 1

  echo "    Driving updates for ${WORKLOAD_SECS}s..."

  # Drive updates: flood xrefresh + rapidly scrolling xterm generates
  # large dirty regions every frame through the entire capture path.
  ssh_cmd "bash -s" <<REMOTE &
export DISPLAY=:5
END=\$(( \$(date +%s) + $WORKLOAD_SECS ))
# xrefresh forces a full-screen expose, which is the cleanest way to dirty
# the whole framebuffer. It ships in its own package and is often absent, so
# fall back to repainting the root window, which dirties the same area.
if command -v xrefresh >/dev/null 2>&1; then
  while [ \$(date +%s) -lt \$END ]; do
    xrefresh 2>/dev/null
    sleep 0.05
  done
elif command -v xsetroot >/dev/null 2>&1; then
  i=0
  while [ \$(date +%s) -lt \$END ]; do
    # alternate so every pass is a real change, not a no-op repaint
    if [ \$(( i % 2 )) -eq 0 ]; then xsetroot -solid '#102030' 2>/dev/null
    else                             xsetroot -solid '#304050' 2>/dev/null; fi
    i=\$(( i + 1 ))
    sleep 0.05
  done
else
  echo "WARNING: neither xrefresh nor xsetroot found — workload is xterm only"
  sleep $WORKLOAD_SECS
fi
REMOTE
  local flood_pid=$!

  wait $flood_pid 2>/dev/null || true

  # Stop the local viewer
  kill $viewer_pid 2>/dev/null || true
  wait $viewer_pid 2>/dev/null || true

  sleep 1

  # Extract last stats line
  local stats
  stats=$(ssh_cmd 'grep "vncGetScreenImage:" /tmp/xvnc.log | tail -1' 2>/dev/null || true)

  if [ -z "$stats" ]; then
    echo "    WARNING: no stats in log (fewer than $STAT_INTERVAL calls made)"
    echo "    Increase WORKLOAD_SECS or reduce STAT_INTERVAL in vncHooks.c"
    echo "    Log tail:"
    ssh_cmd 'tail -10 /tmp/xvnc.log' 2>/dev/null || true
    echo ""
  else
    echo "    $stats"
  fi

  echo "$stats"
}

# ---------------------------------------------------------------------------

echo "============================================"
echo " vncGetScreenImage batch vs serial benchmark"
echo " workload: ${WORKLOAD_SECS}s xrefresh flood + xterm scroll"
echo " stats logged every $STAT_INTERVAL captures"
echo " local display: $LOCAL_DISPLAY"
echo "============================================"

case "$MODE" in
  batch)
    run_pass 1 "BATCH (new code)"
    ;;
  serial)
    run_pass 0 "SERIAL (old code)"
    ;;
  both)
    serial_stats=$(run_pass 0 "SERIAL (old code, GetImageBatch=0)")
    batch_stats=$(run_pass 1 "BATCH (new code, GetImageBatch=1)")

    echo ""
    echo "============================================"
    echo " Summary"
    echo "============================================"
    echo "  SERIAL: $serial_stats"
    echo "  BATCH:  $batch_stats"

    serial_us=$(echo "$serial_stats" | grep -oP '[\d.]+(?= us/call)' || echo "?")
    batch_us=$(echo "$batch_stats"  | grep -oP '[\d.]+(?= us/call)' || echo "?")
    if [[ "$serial_us" =~ ^[0-9] && "$batch_us" =~ ^[0-9] ]]; then
      ratio=$(awk "BEGIN { printf \"%.2f\", $serial_us / $batch_us }")
      echo ""
      echo "  us/call: serial=${serial_us}  batch=${batch_us}  speedup=${ratio}x"
    fi
    ;;
  *)
    echo "Usage: $0 [batch|serial|both]"
    exit 1
    ;;
esac

echo ""
echo "Full log: ssh -i $SSH_KEY $REMOTE 'grep vncGetScreenImage /tmp/xvnc.log'"
