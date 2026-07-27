#!/bin/bash
# goLocalTest.sh — fully-local TigerVNC test loop (remote 192.168.2.196 is down).
#
# Runs the freshly-built server stack as the xtest user on localhost:
#   - nested X display :5  (provides pixels: openbox + xterm)
#   - x0vncserver on 5906  (encodes; links the fresh rfb lib with our changes)
# Connect with the fresh viewer:
#   /home/lucienmp/tiger/build-viewer/vncviewer/vncviewer -SecurityTypes None localhost:5906
#
# Binaries:
#   DISPLAY server : /home/lucienmp/tiger/build/unix/xserver/hw/vnc/Xvnc  (display only)
#   x0vncserver    : /home/lucienmp/tiger/build-viewer/unix/x0vncserver/x0vncserver  (FRESH)
set -euo pipefail

KEY=~/.ssh/lmpshared.priv
XVNC=/home/lucienmp/tiger/build/unix/xserver/hw/vnc/Xvnc
X0VNC=/home/lucienmp/tiger/build-viewer/unix/x0vncserver/x0vncserver
DPY=5
PORT=5906

# Let xtest traverse into the build dirs.
chmod o+x /home/lucienmp 2>/dev/null || true

ssh -i "$KEY" -o StrictHostKeyChecking=no xtest@localhost bash -s <<EOF
set -uo pipefail
XVNC=$XVNC
X0VNC=$X0VNC
DPY=$DPY
PORT=$PORT

echo "==> (xtest) tearing down any previous :\$DPY / port \$PORT"
[ -f /tmp/.X\${DPY}-lock ] && kill "\$(cat /tmp/.X\${DPY}-lock)" 2>/dev/null || true
pkill -u xtest -f "x0vncserver.*\$PORT" 2>/dev/null || true
pkill -u xtest -f "openbox" 2>/dev/null || true
sleep 1
rm -f /tmp/.X\${DPY}-lock /tmp/.X11-unix/X\${DPY} 2>/dev/null || true

echo "==> (xtest) starting nested display :\$DPY"
nohup "\$XVNC" :\$DPY -rfbport 0 -SecurityTypes None \
  -geometry 1680x1050 -depth 24 -fp built-ins \
  </dev/null >/tmp/xtest_xvnc\${DPY}.log 2>&1 &
for i in \$(seq 1 20); do [ -S /tmp/.X11-unix/X\${DPY} ] && break; sleep 0.5; done
[ -S /tmp/.X11-unix/X\${DPY} ] || { echo "ERROR: display :\$DPY did not start"; tail -20 /tmp/xtest_xvnc\${DPY}.log; exit 1; }

DISPLAY=:\$DPY nohup openbox </dev/null >/dev/null 2>&1 &
sleep 0.5
DISPLAY=:\$DPY nohup xterm -geometry 200x55 </dev/null >/dev/null 2>&1 &
sleep 0.5

echo "==> (xtest) starting FRESH x0vncserver on \$PORT (capturing :\$DPY)"
nohup "\$X0VNC" -display :\$DPY -rfbport \$PORT -SecurityTypes None \
  -Log '*:stderr:30' </dev/null >/tmp/xtest_x0vnc\${DPY}.log 2>&1 &
sleep 1.5
pgrep -u xtest -f "x0vncserver.*\$PORT" >/dev/null \
  || { echo "ERROR: x0vncserver failed"; cat /tmp/xtest_x0vnc\${DPY}.log; exit 1; }

echo "==> ready: x0vncserver (fresh rfb) on localhost:\$PORT, user=xtest, display :\$DPY"
EOF
