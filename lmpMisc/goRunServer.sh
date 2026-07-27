#!/bin/bash
# goRunServer.sh — Start the TigerVNC test environment on a remote host
#
# Starts two VNC servers on the remote exercising different code paths:
#   port 5905 → our custom x0vncserver  (SIMD rfb library, PollingManager)
#   port 5906 → our custom Xvnc         (vncHooks.c, DRI3, server integration)
# Both serve the same virtual X display (:5).
#
# Prefer goRunNewServer.sh, which supersedes this script and handles both
# local and remote targets. Set REMOTE=<host> for anything but localhost.
#
# Usage:
#   ./goRunServer.sh            # openbox + xterm (fast, minimal)
#   ./goRunServer.sh --plasma   # KDE Plasma (full desktop, needs plasma-workspace)

set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

REMOTE="${REMOTE:-$VNC_HOST}"
SSH_KEY="${SSH_KEY:-$HOME/.ssh/lmpshared.priv}"
CUSTOM_X0VNC="$X0VNC_BIN"
CUSTOM_XVNC="$XVNC_BIN"

USE_PLASMA=0
for arg in "$@"; do
  case "$arg" in
    --plasma) USE_PLASMA=1 ;;
    *) echo "Unknown argument: $arg"; echo "Usage: $0 [--plasma]"; exit 1 ;;
  esac
done

echo "==> Connecting to $REMOTE ..."

ssh -i "$SSH_KEY" "$REMOTE" 'bash -s' << REMOTE_EOF
set -euo pipefail

CUSTOM_X0VNC=$CUSTOM_X0VNC
CUSTOM_XVNC=$CUSTOM_XVNC
USE_PLASMA=$USE_PLASMA

# ---- prerequisite check -----------------------------------------------
missing=()
command -v xterm >/dev/null 2>&1 || missing+=(xterm)
if [ "\$USE_PLASMA" = "1" ]; then
  command -v startplasma-x11 >/dev/null 2>&1 || missing+=(plasma-workspace)
else
  command -v openbox >/dev/null 2>&1 || missing+=(openbox)
fi

if [ \${#missing[@]} -gt 0 ]; then
  echo "ERROR: missing packages: \${missing[*]}"
  echo "       sudo dnf install -y \${missing[*]}"
  exit 1
fi

if [ ! -x "\$CUSTOM_X0VNC" ]; then
  echo "ERROR: custom x0vncserver not found at \$CUSTOM_X0VNC"
  echo "       Run: cd ~/tiger/build && ninja"
  exit 1
fi

if [ ! -x "\$CUSTOM_XVNC" ]; then
  echo "ERROR: custom Xvnc not found at \$CUSTOM_XVNC"
  echo "       Run the Xvnc autotools build in ~/build-tigervnc/unix/xserver"
  exit 1
fi

# ---- tear down any existing session ------------------------------------
echo "==> Stopping any existing VNC sessions ..."
pkill -f "tiger/build.*Xvnc" 2>/dev/null || true
pkill -f "x0vncserver"       2>/dev/null || true
pkill -f "openbox"           2>/dev/null || true
pkill -f "plasmashell"       2>/dev/null || true
pkill -f "kwin_x11"          2>/dev/null || true
sleep 1
# remove stale X lock/socket so Xvnc can restart cleanly
rm -f /tmp/.X5-lock /tmp/.X11-unix/X5 2>/dev/null || true

# ---- start our custom Xvnc as the virtual X display + VNC on 5906 -----
echo "==> Starting custom Xvnc :5 (port 5906, vncHooks/DRI3 path) ..."
nohup \$CUSTOM_XVNC :5 \
  -rfbport 5906 \
  -SecurityTypes None \
  -geometry 1680x1050 -depth 24 \
  -fp built-ins \
  -EncodeThreads 6 \
  </dev/null >/tmp/xvnc.log 2>&1 &

# wait for the display to be ready (check Unix socket, no xdpyinfo needed)
for i in \$(seq 1 20); do
  [ -S /tmp/.X11-unix/X5 ] && break
  sleep 0.5
done
[ -S /tmp/.X11-unix/X5 ] || { echo "ERROR: Xvnc :5 did not start"; cat /tmp/xvnc.log; exit 1; }
echo "    Xvnc :5 ready (PID \$(pgrep -n Xvnc))"

# ---- start desktop on :5 ----------------------------------------------
if [ "\$USE_PLASMA" = "1" ]; then
  echo "==> Starting KDE Plasma on :5 ..."
  DISPLAY=:5 nohup startplasma-x11 </dev/null >/tmp/plasma.log 2>&1 &
  # Plasma takes several seconds to initialise kwin + plasmashell
  echo -n "    Waiting for kwin_x11 ..."
  for i in \$(seq 1 30); do
    pgrep -u "\$USER" kwin_x11 >/dev/null 2>&1 && break
    sleep 1
    echo -n "."
  done
  echo ""
  pgrep -u "\$USER" kwin_x11 >/dev/null 2>&1 \
    || { echo "ERROR: kwin_x11 did not start"; tail -20 /tmp/plasma.log; exit 1; }
  echo "    KDE Plasma ready"
else
  echo "==> Starting openbox + xterm on :5 ..."
  DISPLAY=:5 nohup openbox </dev/null >/dev/null 2>&1 &
  sleep 0.5
  DISPLAY=:5 nohup xterm   </dev/null >/dev/null 2>&1 &
  sleep 0.3
fi

# ---- start our custom x0vncserver on port 5905 ------------------------
echo "==> Starting custom x0vncserver (port 5905, SIMD/polling path) ..."
nohup \$CUSTOM_X0VNC \
  -display :5 \
  -rfbport 5905 \
  -SecurityTypes None \
  -Log *:stderr:30 \
  </dev/null >/tmp/x0vncserver.log 2>&1 &
sleep 1

pgrep -a x0vncserver >/dev/null || { echo "ERROR: x0vncserver failed to start"; cat /tmp/x0vncserver.log; exit 1; }

if [ "\$USE_PLASMA" = "1" ]; then
  DESKTOP_LABEL="KDE Plasma"
else
  DESKTOP_LABEL="openbox + xterm"
fi

echo ""
echo "===================================================="
echo " TigerVNC test environment ready on $REMOTE"
echo " Desktop: \$DESKTOP_LABEL"
echo "===================================================="
echo ""
echo "  port 5905  →  custom x0vncserver  (SIMD rfb lib, PollingManager)"
echo "  port 5906  →  custom Xvnc         (vncHooks.c, DRI3, EncodeThreads=6)"
echo ""
echo "  Logs:"
echo "    tail -f /tmp/x0vncserver.log   (x0vncserver)"
echo "    tail -f /tmp/xvnc.log          (Xvnc)"
if [ "\$USE_PLASMA" = "1" ]; then
echo "    tail -f /tmp/plasma.log        (KDE Plasma)"
fi
echo "===================================================="
REMOTE_EOF

echo ""
echo "Run ./goRunViewer.sh to connect (defaults to port 5905)"
echo "Run ./goRunViewer.sh 5906 to connect to the Xvnc server"
