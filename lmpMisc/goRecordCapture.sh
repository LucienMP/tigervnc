#!/bin/bash
# goRecordCapture.sh — record an RFB session for decperf / encperf.
#
# The upstream perf tools replay a recorded session; the TigerVNC tree ships
# no such file and the viewer has no record option, so decperf and encperf sit
# permanently skipped. This drives a real session through a recording proxy and
# produces both cuts of the stream that the two tools need.
#
# Brings up x0vncserver against a nested display as $VNC_USER, puts
# rfbrecord.py between it and a viewer, drives a workload, and writes:
#
#   <out>.rfb         from ServerInit      — for decperf
#   <out>-normal.rfb  after ServerInit     — for encperf (with -width/-height)
#
# Usage:
#   ./goRecordCapture.sh                    # -> $BUILD_DIR/capture{,-normal}.rfb
#   ./goRecordCapture.sh --secs 20          # longer session, bigger capture
#   ./goRecordCapture.sh --out /tmp/mycap   # choose the basename
#
# Then:
#   RFB_CAPTURE=<out>.rfb ./goTestAll.sh
set -uo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

SECS=10
OUT="$BUILD_DIR/capture"
DPY="${DPY:-11}"

while [ $# -gt 0 ]; do
  case "$1" in
    --secs) SECS="${2:?--secs needs a number}"; shift 2 ;;
    --out)  OUT="${2:?--out needs a path}"; shift 2 ;;
    --display) DPY="${2#:}"; shift 2 ;;
    -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; exit 1 ;;
  esac
done

SRV_PORT=$((5900 + DPY))

DISPLAY_SRV="$XVNC_BIN"
[ -x "$DISPLAY_SRV" ] || DISPLAY_SRV="$(command -v Xvnc 2>/dev/null || true)"
[ -n "$DISPLAY_SRV" ] || { echo "ERROR: no Xvnc to host the display"; exit 1; }
vnc_require_bin "$X0VNC_BIN" || exit 1

# rfbrecord.py is its own RFB client, so no viewer and no local DISPLAY are
# needed — a capture can be recorded headless.

cleanup() {
  kill "${CHURN_PID:-}" 2>/dev/null
  vnc_kill_all >/dev/null 2>&1
}
trap cleanup EXIT

echo "==> Starting display :$DPY and x0vncserver on $SRV_PORT as $VNC_USER"
vnc_grant_traversal "$X0VNC_BIN" >/dev/null 2>&1
vnc_ssh bash -s >/tmp/record_servers.log 2>&1 <<EOF
set -uo pipefail
pkill -u "\$(id -un)" -f "X.*:$DPY\b" 2>/dev/null
sleep 1
rm -f /tmp/.X${DPY}-lock /tmp/.X11-unix/X${DPY} 2>/dev/null
nohup "$DISPLAY_SRV" :$DPY -rfbport $((SRV_PORT + 200)) -SecurityTypes None \
  -geometry 1280x1024 -depth 24 -fp built-ins </dev/null >/tmp/rec_xvnc.log 2>&1 &
for i in \$(seq 1 20); do [ -S /tmp/.X11-unix/X${DPY} ] && break; sleep 0.5; done
[ -S /tmp/.X11-unix/X${DPY} ] || { echo "display failed"; tail -5 /tmp/rec_xvnc.log; exit 1; }
DISPLAY=:$DPY nohup openbox </dev/null >/dev/null 2>&1 &
sleep 0.5
DISPLAY=:$DPY nohup xterm -geometry 140x45 </dev/null >/dev/null 2>&1 &
sleep 0.5
nohup "$X0VNC_BIN" -display :$DPY -rfbport $SRV_PORT -SecurityTypes None \
  </dev/null >/tmp/rec_x0vnc.log 2>&1 &
sleep 2
pgrep -u "\$(id -un)" -f "x0vncserver.*$SRV_PORT" >/dev/null || {
  echo "x0vncserver failed"; tail -5 /tmp/rec_x0vnc.log; exit 1; }
echo ok
EOF
[ $? -eq 0 ] || { echo "ERROR: server bring-up failed:"; cat /tmp/record_servers.log; exit 1; }

# Churn the captured display in the background so the stream carries real
# framebuffer updates across a mix of encodings, not just the initial screen.
echo "==> Driving a workload on :$DPY for ${SECS}s"
vnc_ssh bash -s >/dev/null 2>&1 <<EOF &
export DISPLAY=:$DPY
END=\$(( \$(date +%s) + $SECS ))
i=0
while [ \$(date +%s) -lt \$END ]; do
  if [ \$(( i % 2 )) -eq 0 ]; then xsetroot -solid '#204060' 2>/dev/null
  else                             xsetroot -solid '#603020' 2>/dev/null; fi
  xterm -geometry 80x24+\$(( (i*37) % 400 ))+\$(( (i*23) % 300 )) \
    -e "seq 1 4000" </dev/null >/dev/null 2>&1 &
  i=\$(( i + 1 ))
  sleep 1
done
wait 2>/dev/null || true
EOF
CHURN_PID=$!

echo "==> Recording from $SRV_PORT"
python3 "$LMPMISC_DIR/rfbrecord.py" \
  --port "$SRV_PORT" --secs "$SECS" \
  --out "${OUT}.rfb" --out-normal "${OUT}-normal.rfb"
REC_RC=$?

wait "$CHURN_PID" 2>/dev/null
CHURN_PID=""

if [ "$REC_RC" -ne 0 ]; then
  echo "ERROR: recorder failed (exit $REC_RC)"
  exit 1
fi

echo ""
for f in "${OUT}.rfb" "${OUT}-normal.rfb"; do
  if [ -s "$f" ]; then
    printf "  %-40s %s\n" "$f" "$(du -h "$f" | cut -f1)"
  else
    echo "  WARNING: $f is empty"
  fi
done
echo ""
echo "Use with:"
echo "  RFB_CAPTURE=${OUT}.rfb ./goTestAll.sh"
