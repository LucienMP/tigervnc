#!/bin/bash
# goLocalTest.sh — fully-local TigerVNC test loop.
#
# Runs the freshly-built server stack as the unprivileged test account on
# localhost:
#   - nested X display :5  (provides pixels: openbox + xterm)
#   - x0vncserver on 5906  (encodes; links the fresh rfb libs with our changes)
#
# Connect with the fresh viewer:
#   "$VNCVIEWER_BIN" -SecurityTypes None localhost:5906
#
# Binaries (see common.sh for how these are derived):
#   DISPLAY server : $XVNC_BIN    (display only)
#   x0vncserver    : $X0VNC_BIN   (FRESH — the build under test)
set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

DPY="${DPY:-5}"
PORT="${PORT:-$((5900 + DPY + 1))}"

vnc_require_bin "$XVNC_BIN"
vnc_require_bin "$X0VNC_BIN"

# Let the test account traverse into the build dirs.
vnc_grant_traversal "$XVNC_BIN" "$X0VNC_BIN"

vnc_ssh bash -s <<EOF
set -uo pipefail
XVNC=$XVNC_BIN
X0VNC=$X0VNC_BIN
DPY=$DPY
PORT=$PORT
ME="\$(id -un)"

echo "==> (\$ME) tearing down any previous :\$DPY / port \$PORT"
[ -f /tmp/.X\${DPY}-lock ] && kill "\$(cat /tmp/.X\${DPY}-lock)" 2>/dev/null || true
pkill -u "\$ME" -f "x0vncserver.*\$PORT" 2>/dev/null || true
pkill -u "\$ME" -f "openbox" 2>/dev/null || true
sleep 1
rm -f /tmp/.X\${DPY}-lock /tmp/.X11-unix/X\${DPY} 2>/dev/null || true

echo "==> (\$ME) starting nested display :\$DPY"
nohup "\$XVNC" :\$DPY -rfbport 0 -SecurityTypes None \
  -geometry 1680x1050 -depth 24 -fp built-ins \
  </dev/null >/tmp/\${ME}_xvnc\${DPY}.log 2>&1 &
for i in \$(seq 1 20); do [ -S /tmp/.X11-unix/X\${DPY} ] && break; sleep 0.5; done
[ -S /tmp/.X11-unix/X\${DPY} ] || { echo "ERROR: display :\$DPY did not start"; tail -20 /tmp/\${ME}_xvnc\${DPY}.log; exit 1; }

DISPLAY=:\$DPY nohup openbox </dev/null >/dev/null 2>&1 &
sleep 0.5
DISPLAY=:\$DPY nohup xterm -geometry 200x55 </dev/null >/dev/null 2>&1 &
sleep 0.5

echo "==> (\$ME) starting FRESH x0vncserver on \$PORT (capturing :\$DPY)"
nohup "\$X0VNC" -display :\$DPY -rfbport \$PORT -SecurityTypes None \
  -Log '*:stderr:30' </dev/null >/tmp/\${ME}_x0vnc\${DPY}.log 2>&1 &
sleep 1.5
pgrep -u "\$ME" -f "x0vncserver.*\$PORT" >/dev/null \
  || { echo "ERROR: x0vncserver failed"; cat /tmp/\${ME}_x0vnc\${DPY}.log; exit 1; }

echo "==> ready: x0vncserver (fresh rfb) on localhost:\$PORT, user=\$ME, display :\$DPY"
EOF
