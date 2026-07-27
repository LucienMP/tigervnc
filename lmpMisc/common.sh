#!/bin/bash
# common.sh — shared configuration for the lmpMisc helper scripts.
#
# Sourced, never executed. Every value below can be overridden by exporting
# it before invoking a script, e.g.
#
#   BUILD_DIR=/tmp/mybuild ./goCompile.sh --local
#
# These scripts live inside the TigerVNC source tree (<repo>/lmpMisc), so the
# source directory is derived from this file's own location rather than being
# hardcoded. Nothing here depends on a particular checkout path.

# ── Locations ───────────────────────────────────────────────────────────────
LMPMISC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
: "${SRC_DIR:=$(cd "$LMPMISC_DIR/.." && pwd)}"

# Build roots live alongside the checkout, not inside it, so that builds never
# show up in `git status`.
: "${BUILD_DIR:=${SRC_DIR}-build}"           # server build (CMake + Xvnc)
: "${VIEWER_BUILD_DIR:=${SRC_DIR}-build-viewer}"
: "${CACHE_DIR:=${SRC_DIR}-cache}"           # xorg-server tarball cache

# ── Test account ────────────────────────────────────────────────────────────
# Unprivileged throwaway account the servers run as. Its processes are killed
# wholesale by vnc_kill_all() between test runs.
: "${VNC_USER:=vncuser}"
: "${VNC_PASS:=pass}"
: "${VNC_HOST:=localhost}"

# ── Binaries ────────────────────────────────────────────────────────────────
: "${XVNC_BIN:=$BUILD_DIR/unix/xserver/hw/vnc/Xvnc}"
: "${X0VNC_BIN:=$BUILD_DIR/unix/x0vncserver/x0vncserver}"
: "${VNCVIEWER_BIN:=$VIEWER_BUILD_DIR/vncviewer/vncviewer}"

# ── Helpers ─────────────────────────────────────────────────────────────────

# vnc_ssh [ssh-args...] -- runs a command as $VNC_USER on $VNC_HOST.
# Prefers key auth if it works, otherwise falls back to the password. Reads
# the command from stdin when given no arguments, so heredocs work:
#     vnc_ssh <<'EOF' ... EOF
vnc_ssh() {
  local ssh_opts=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
                  -o LogLevel=ERROR)
  if ssh -o BatchMode=yes "${ssh_opts[@]}" \
         "${VNC_USER}@${VNC_HOST}" true 2>/dev/null; then
    ssh "${ssh_opts[@]}" "${VNC_USER}@${VNC_HOST}" "$@"
  else
    command -v sshpass >/dev/null 2>&1 || {
      echo "ERROR: no SSH key for ${VNC_USER} and sshpass is not installed." >&2
      echo "       Install sshpass, or add a key to ${VNC_USER}'s" \
           "authorized_keys." >&2
      return 1
    }
    sshpass -p "$VNC_PASS" ssh "${ssh_opts[@]}" \
            "${VNC_USER}@${VNC_HOST}" "$@"
  fi
}

# vnc_kill_all -- kill every process owned by the test account.
# Safe by design: $VNC_USER is a dedicated throwaway account that owns nothing
# but these test servers.
vnc_kill_all() {
  echo "==> Killing all processes owned by ${VNC_USER}"
  vnc_ssh 'pkill -u "$(id -un)" -9 -f . 2>/dev/null; exit 0' || true
  sleep 1
}

# vnc_grant_traversal -- make the build tree reachable by the test account.
# Adds execute-only (not read) permission on each parent directory so
# $VNC_USER can traverse to the binaries without being able to list the path.
vnc_grant_traversal() {
  local dir
  for dir in "$@"; do
    [ -n "$dir" ] || continue
    while [ "$dir" != "/" ] && [ -n "$dir" ]; do
      chmod o+x "$dir" 2>/dev/null || true
      dir="$(dirname "$dir")"
    done
  done
  # The build output itself needs to be readable, not just traversable.
  [ -d "$BUILD_DIR" ] && chmod -R o+rX "$BUILD_DIR" 2>/dev/null || true
  return 0
}

# vnc_require_bin <path> <hint> -- fail early with a useful message.
vnc_require_bin() {
  local bin="$1" hint="${2:-./goCompile.sh --local}"
  [ -x "$bin" ] || { echo "ERROR: not found or not executable: $bin"; \
                     echo "       Build it with: $hint"; return 1; }
}
