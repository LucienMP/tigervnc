#!/bin/bash
# goRunViewer.sh — Connect a VNC viewer to the test environment
#
# Usage:
#   ./goRunViewer.sh           connect to custom x0vncserver (port 5905, SIMD/polling)
#   ./goRunViewer.sh 5906      connect to custom Xvnc        (port 5906, vncHooks/DRI3)
#   ./goRunViewer.sh HOST:PORT connect to an explicit address

REMOTE=192.168.2.196
DEFAULT_PORT=5905

# parse argument
if [ $# -eq 0 ]; then
  TARGET="${REMOTE}:${DEFAULT_PORT}"
elif [[ "$1" =~ ^[0-9]+$ ]]; then
  TARGET="${REMOTE}:$1"
else
  TARGET="$1"
fi

# pick viewer
if command -v vncviewer >/dev/null 2>&1; then
  VIEWER=vncviewer
else
  echo "ERROR: vncviewer not found. Install tigervnc or another VNC client."
  exit 1
fi

# label so the window title makes it obvious which server we're hitting
PORT="${TARGET##*:}"
case "$PORT" in
  5905) LABEL="custom x0vncserver (SIMD rfb lib, PollingManager)" ;;
  5906) LABEL="custom Xvnc (vncHooks.c, DRI3)" ;;
  *)    LABEL="$TARGET" ;;
esac

echo "==> Connecting to $TARGET  [ $LABEL ]"
exec $VIEWER \
  -SecurityTypes None \
  -RemoteResize=0 \
  "$TARGET"
