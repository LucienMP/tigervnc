#!/bin/bash
# goRunNewServer.sh — Start the TigerVNC test environment (local or remote)
#
# Starts two VNC servers sharing the same virtual X display:
#   Xvnc        (port 5900+N)   — vncHooks DDX, DRI3, EncodeThreads=6
#   x0vncserver (port 5900+N+1) — SIMD rfb library, PollingManager
#
# ── Options ────────────────────────────────────────────────────────────────
#   --remote <host>    SSH to this host to run the servers (default: local)
#   --user <username>  Run servers as this user (default: $VNC_USER, the
#                      unprivileged test account — see common.sh).
#                      When --user differs from $USER, the script SSHes to
#                      localhost (or --remote host) as that user, using an
#                      SSH key if one is configured and $VNC_PASS otherwise.
#   --display :N       X display number to create (default: :5)
#                      Xvnc binds port 5900+N; x0vncserver binds 5900+N+1.
#                      Fails early with a clear error if either port is taken.
#   --plasma           Start KDE Plasma (startplasma-x11) instead of the
#                      default openbox + xterm.
#                      Requires: sudo dnf install -y plasma-workspace
#
# ── Port / display derivation ───────────────────────────────────────────────
#   --display :5  →  Xvnc on 5905,  x0vncserver on 5906
#   --display :7  →  Xvnc on 5907,  x0vncserver on 5908
#
# ── Connection ─────────────────────────────────────────────────────────────
#   Without --remote:  vncviewer localhost:<port>
#   With --remote:     vncviewer <host>:<port>
#
# ── Binary paths ───────────────────────────────────────────────────────────
#   Both servers are taken from the custom build at $XVNC_BIN / $X0VNC_BIN,
#   which default to <checkout>-build (see common.sh).
#   Rebuild with: ./goCompile.sh --local
#
# ── Cross-user access ──────────────────────────────────────────────────────
#   When --user differs from the invoking user, the script adds execute-only
#   permission along the path to the build so the target user can traverse to
#   the binaries without being able to list the intervening directories.
#
# ── Logs (on the target host) ──────────────────────────────────────────────
#   /tmp/xvncN.log          Xvnc output
#   /tmp/x0vncserverN.log   x0vncserver output
#   /tmp/plasmaN.log        KDE Plasma output (--plasma only)
#
# ── Examples ───────────────────────────────────────────────────────────────
#   ./goRunNewServer.sh                          # local, vncuser, :5
#   ./goRunNewServer.sh --display :7             # local, vncuser, :7
#   ./goRunNewServer.sh --user $USER             # local, invoking user, :5
#   ./goRunNewServer.sh --remote host1           # remote, vncuser, :5
#   ./goRunNewServer.sh --remote host1 --display :6 --plasma

set -euo pipefail

# ── Defaults ─────────────────────────────────────────────────────────────────
. "$(dirname "$(readlink -f "$0")")/common.sh"

REMOTE=""
TARGET_USER="$VNC_USER"
DISPLAY_NUM=5
SSH_KEY="${SSH_KEY:-$HOME/.ssh/lmpshared.priv}"
USE_PLASMA=0
CUSTOM_X0VNC="$X0VNC_BIN"
CUSTOM_XVNC="$XVNC_BIN"

# ── Argument parsing ──────────────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
  case "$1" in
    --remote)
      [[ $# -ge 2 ]] || { echo "ERROR: --remote requires a host argument"; exit 1; }
      REMOTE="$2"; shift 2 ;;
    --user)
      [[ $# -ge 2 ]] || { echo "ERROR: --user requires a username argument"; exit 1; }
      TARGET_USER="$2"; shift 2 ;;
    --display)
      [[ $# -ge 2 ]] || { echo "ERROR: --display requires :N argument"; exit 1; }
      DISPLAY_NUM="${2#:}"   # strip leading colon if present
      [[ "$DISPLAY_NUM" =~ ^[0-9]+$ ]] || { echo "ERROR: --display must be :N (number)"; exit 1; }
      shift 2 ;;
    --plasma)
      USE_PLASMA=1; shift ;;
    *)
      echo "Unknown argument: $1"
      echo "Usage: $0 [--remote <host>] [--user <name>] [--display :N] [--plasma]"
      exit 1 ;;
  esac
done

# ── Derived values ────────────────────────────────────────────────────────────
XVNC_PORT=$((5900 + DISPLAY_NUM))
X0VNC_PORT=$((5900 + DISPLAY_NUM + 1))
DISPLAY_STR=":${DISPLAY_NUM}"

# ── Determine how to run commands on the target ───────────────────────────────
# Use SSH when: a remote host is given, OR a different user is requested.
# For same-user local runs, skip SSH entirely.
#
# For the unprivileged test account we go through vnc_ssh(), which picks key
# auth when available and falls back to $VNC_PASS. Any other user still uses
# the explicit key, which must already be configured.
SSH_OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
          -o LogLevel=ERROR)
USE_VNC_SSH=0
if [[ -n "$REMOTE" ]]; then
  TARGET_HOST="$REMOTE"
  if [[ "$TARGET_USER" == "$VNC_USER" ]]; then
    USE_VNC_SSH=1; VNC_HOST="$REMOTE"
  else
    RUN_PREFIX="ssh -i $SSH_KEY ${SSH_OPTS[*]} ${TARGET_USER}@${REMOTE}"
  fi
elif [[ "$TARGET_USER" != "$USER" ]]; then
  TARGET_HOST="localhost"
  if [[ "$TARGET_USER" == "$VNC_USER" ]]; then
    USE_VNC_SSH=1; VNC_HOST="localhost"
  else
    RUN_PREFIX="ssh -i $SSH_KEY ${SSH_OPTS[*]} ${TARGET_USER}@localhost"
  fi
else
  TARGET_HOST="local"
  RUN_PREFIX=""
fi
RUN_PREFIX="${RUN_PREFIX:-}"

echo "==> Target: ${TARGET_USER}@${TARGET_HOST}  display ${DISPLAY_STR}  \
Xvnc:${XVNC_PORT}  x0vnc:${X0VNC_PORT}"

# Check for port conflicts before connecting
for port in $XVNC_PORT $X0VNC_PORT; do
  if ss -tln | grep -q ":${port} "; then
    holder=$(ss -tlnp | grep ":${port} " | grep -oP 'users:\(\("\K[^"]+' || echo "unknown")
    echo "ERROR: port ${port} is already in use by '${holder}'"
    echo "       Kill it first, or use a different --display :N"
    exit 1
  fi
done

# ── Ensure binary paths are traversable for cross-user local runs ─────────────
# For the target user to reach the build output, every directory on the way
# needs at least +x for others, and the build itself needs +r.
if [[ -z "$REMOTE" && "$TARGET_USER" != "$USER" ]]; then
  vnc_grant_traversal "$CUSTOM_XVNC" "$CUSTOM_X0VNC"
fi

# ── Remote payload ────────────────────────────────────────────────────────────
run_payload() {
  if [[ "$USE_VNC_SSH" == "1" ]]; then
    vnc_ssh bash -s
  else
    ${RUN_PREFIX:+$RUN_PREFIX} bash -s
  fi << REMOTE_EOF
set -euo pipefail

CUSTOM_X0VNC=$CUSTOM_X0VNC
CUSTOM_XVNC=$CUSTOM_XVNC
USE_PLASMA=$USE_PLASMA
DISPLAY_NUM=$DISPLAY_NUM
DISPLAY_STR=$DISPLAY_STR
XVNC_PORT=$XVNC_PORT
X0VNC_PORT=$X0VNC_PORT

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

if [ ! -x "\$CUSTOM_XVNC" ]; then
  echo "ERROR: Xvnc not found at \$CUSTOM_XVNC"
  echo "       Run: ./goCompileTest.sh"
  exit 1
fi
if [ ! -x "\$CUSTOM_X0VNC" ]; then
  echo "ERROR: x0vncserver not found at \$CUSTOM_X0VNC"
  echo "       Run: ./goCompileTest.sh"
  exit 1
fi

# ---- tear down any existing session on this display -------------------
echo "==> Stopping any existing session on \$DISPLAY_STR ..."
[ -f /tmp/.\$DISPLAY_NUM-lock ] && kill "\$(cat /tmp/.X\${DISPLAY_NUM}-lock)" 2>/dev/null || true
pkill -u "\$USER" -f "x0vncserver.*rfbport \$X0VNC_PORT" 2>/dev/null || true
pkill -u "\$USER" -f "openbox"    2>/dev/null || true
pkill -u "\$USER" -f "plasmashell" 2>/dev/null || true
pkill -u "\$USER" -f "kwin_x11"   2>/dev/null || true
sleep 1
rm -f /tmp/.X\${DISPLAY_NUM}-lock /tmp/.X11-unix/X\${DISPLAY_NUM} 2>/dev/null || true

# ---- start Xvnc -------------------------------------------------------
echo "==> Starting Xvnc \$DISPLAY_STR on port \$XVNC_PORT ..."
nohup \$CUSTOM_XVNC \$DISPLAY_STR \
  -rfbport \$XVNC_PORT \
  -SecurityTypes None \
  -geometry 1680x1050 -depth 24 \
  -fp built-ins \
  -EncodeThreads 6 \
  </dev/null >/tmp/xvnc\${DISPLAY_NUM}.log 2>&1 &

# wait for X socket
for i in \$(seq 1 20); do
  [ -S /tmp/.X11-unix/X\${DISPLAY_NUM} ] && break
  sleep 0.5
done
[ -S /tmp/.X11-unix/X\${DISPLAY_NUM} ] || {
  echo "ERROR: Xvnc \$DISPLAY_STR did not start"
  cat /tmp/xvnc\${DISPLAY_NUM}.log
  exit 1
}
echo "    Xvnc \$DISPLAY_STR ready (PID \$(pgrep -u \$USER -n Xvnc 2>/dev/null || echo '?'))"

# ---- start desktop ----------------------------------------------------
if [ "\$USE_PLASMA" = "1" ]; then
  echo "==> Starting KDE Plasma on \$DISPLAY_STR ..."
  DISPLAY=\$DISPLAY_STR nohup startplasma-x11 </dev/null >/tmp/plasma\${DISPLAY_NUM}.log 2>&1 &
  echo -n "    Waiting for kwin_x11 ..."
  for i in \$(seq 1 30); do
    pgrep -u "\$USER" kwin_x11 >/dev/null 2>&1 && break
    sleep 1; echo -n "."
  done
  echo ""
  pgrep -u "\$USER" kwin_x11 >/dev/null 2>&1 \
    || { echo "ERROR: kwin_x11 did not start"; tail -20 /tmp/plasma\${DISPLAY_NUM}.log; exit 1; }
  DESKTOP_LABEL="KDE Plasma"
else
  echo "==> Starting openbox + xterm on \$DISPLAY_STR ..."
  DISPLAY=\$DISPLAY_STR nohup openbox </dev/null >/dev/null 2>&1 &
  sleep 0.5
  DISPLAY=\$DISPLAY_STR nohup xterm   </dev/null >/dev/null 2>&1 &
  sleep 0.3
  DESKTOP_LABEL="openbox + xterm"
fi

# ---- start x0vncserver ------------------------------------------------
echo "==> Starting x0vncserver on port \$X0VNC_PORT ..."
nohup \$CUSTOM_X0VNC \
  -display \$DISPLAY_STR \
  -rfbport \$X0VNC_PORT \
  -SecurityTypes None \
  -Log '*:stderr:30' \
  </dev/null >/tmp/x0vncserver\${DISPLAY_NUM}.log 2>&1 &
sleep 1
pgrep -u "\$USER" -f "x0vncserver.*\$X0VNC_PORT" >/dev/null \
  || { echo "ERROR: x0vncserver failed to start"; cat /tmp/x0vncserver\${DISPLAY_NUM}.log; exit 1; }

# ---- summary ----------------------------------------------------------
echo ""
echo "===================================================="
echo "  TigerVNC ready"
echo "  User:    \$USER"
echo "  Display: \$DISPLAY_STR"
echo "  Desktop: \$DESKTOP_LABEL"
echo "===================================================="
echo "  port \$XVNC_PORT   → Xvnc         (vncHooks, EncodeThreads=6)"
echo "  port \$X0VNC_PORT   → x0vncserver  (SIMD rfb, PollingManager)"
echo ""
echo "  Logs:"
echo "    /tmp/xvnc\${DISPLAY_NUM}.log"
echo "    /tmp/x0vncserver\${DISPLAY_NUM}.log"
if [ "\$USE_PLASMA" = "1" ]; then
  echo "    /tmp/plasma\${DISPLAY_NUM}.log"
fi
echo "===================================================="
REMOTE_EOF
}

run_payload

echo ""
echo "Connect with:"
if [[ -n "$REMOTE" ]]; then
  echo "  vncviewer -SecurityTypes None ${REMOTE}:${XVNC_PORT}   # Xvnc"
  echo "  vncviewer -SecurityTypes None ${REMOTE}:${X0VNC_PORT}   # x0vncserver"
else
  echo "  vncviewer -SecurityTypes None localhost:${XVNC_PORT}   # Xvnc"
  echo "  vncviewer -SecurityTypes None localhost:${X0VNC_PORT}   # x0vncserver"
fi
