#!/bin/bash
# goRunViewer.sh — Connect a VNC viewer to the test environment
#
# Usage:
#   ./goRunViewer.sh           connect to custom x0vncserver (port 5905, SIMD/polling)
#   ./goRunViewer.sh 5906      connect to custom Xvnc        (port 5906, vncHooks/DRI3)
#   ./goRunViewer.sh HOST:PORT connect to an explicit address

. "$(dirname "$(readlink -f "$0")")/common.sh"

REMOTE="${REMOTE:-$VNC_HOST}"
DEFAULT_PORT=5905

# parse argument
if [ $# -eq 0 ]; then
  TARGET="${REMOTE}:${DEFAULT_PORT}"
elif [[ "$1" =~ ^[0-9]+$ ]]; then
  TARGET="${REMOTE}:$1"
else
  TARGET="$1"
fi

# pick viewer — prefer the freshly-built one so client-side changes are
# actually exercised, fall back to whatever is on PATH.
if [ -x "$VNCVIEWER_BIN" ]; then
  VIEWER="$VNCVIEWER_BIN"
elif command -v vncviewer >/dev/null 2>&1; then
  VIEWER=vncviewer
  echo "NOTE: using system vncviewer; build a fresh one with" \
       "./goCompileViewer.sh --local"
else
  echo "ERROR: vncviewer not found. Build one with ./goCompileViewer.sh --local"
  echo "       or install tigervnc / another VNC client."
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
