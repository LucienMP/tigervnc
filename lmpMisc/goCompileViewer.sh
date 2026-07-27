#!/bin/bash
# goCompileViewer.sh — Build the TigerVNC vncviewer (FLTK client) locally or
# remotely. Same switches as goCompile.sh.
#
# The viewer is a standalone CMake target (tigervnc/vncviewer/). It needs
# FLTK 1.4 + X11 client libs (installed by goPreReq.sh) and does NOT need the
# xorg-server/Xvnc build — so this configures with -DBUILD_VIEWER=ON and builds
# only the `vncviewer` target. A separate build dir keeps it from churning the
# server build (which uses -DBUILD_VIEWER=OFF).
#
# Build logic is identical local vs remote; only the execution wrapper differs.
# The body is piped to `bash -s` (local) or `ssh ... bash -s` (remote); runtime
# config is injected as environment variables so the same literal body runs in
# both places.
#
# Usage:
#   ./goCompileViewer.sh --local                              # build on this host
#   ./goCompileViewer.sh --remote user@host --key ~/.ssh/id   # build over SSH
#   ./goCompileViewer.sh --local --clean                      # wipe + full rebuild
#
# Options:
#   --local                 Build on the current machine.
#   --remote user@host      Build on a remote machine over SSH.
#   --key <path>            SSH private key for --remote (optional; falls back
#                           to ssh-agent / default keys if omitted).
#   --clean                 Wipe the build dir and rebuild from scratch.
#   --src <dir>             TigerVNC source tree   (default: the checkout this
#                           script lives in)
#   --build <dir>           Viewer build root      (default <src>-build-viewer)
#   --cache <dir>           Accepted for parity with goCompile.sh (unused here).
#
# NOTE: --src/--build are paths on the machine that does the build (the remote
#       host when --remote is used).

set -euo pipefail

# ── Defaults ────────────────────────────────────────────────────────────────
# See common.sh — paths derive from this script's location in the source tree.
. "$(dirname "$(readlink -f "$0")")/common.sh"

MODE=""
REMOTE_HOST=""
SSH_KEY=""
CLEAN=0
BUILD_DIR="$VIEWER_BUILD_DIR"   # viewer builds into its own root

usage() { sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; }

# ── Argument parsing (identical switches to goCompile.sh) ───────────────────
while [ $# -gt 0 ]; do
  case "$1" in
    --local)  MODE=local; shift ;;
    --remote) MODE=remote; REMOTE_HOST="${2:?--remote requires user@host}"; shift 2 ;;
    --key)    SSH_KEY="${2:?--key requires a path}"; shift 2 ;;
    --clean)  CLEAN=1; shift ;;
    --src)    SRC_DIR="${2:?--src requires a path}"; shift 2 ;;
    --build)  BUILD_DIR="${2:?--build requires a path}"; shift 2 ;;
    --cache)  CACHE_DIR="${2:?--cache requires a path}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; usage; exit 1 ;;
  esac
done

if [ -z "$MODE" ]; then
  echo "ERROR: choose a mode: --local or --remote user@host" >&2
  usage; exit 1
fi
if [ "$MODE" = "remote" ] && [ -z "$REMOTE_HOST" ]; then
  echo "ERROR: --remote requires user@host" >&2; exit 1
fi
if [ "$MODE" = "remote" ] && [ -n "$SSH_KEY" ] && [ ! -f "$SSH_KEY" ]; then
  echo "ERROR: SSH key not found: $SSH_KEY" >&2; exit 1
fi

# ── The build body (literal — runs unmodified local or remote) ──────────────
# Reads config from the environment: SRC_DIR BUILD_DIR CLEAN.
BODY="$(cat <<'BODY_EOF'
set -euo pipefail

NPROC=$(nproc)
T0=$(date +%s)

step() {
  local elapsed=$(( $(date +%s) - T0 ))
  printf '\n==> [%3ds] %s\n' "$elapsed" "$*"
}

if [ "$CLEAN" = "1" ]; then
  step "Cleaning viewer build directory"
  rm -rf "$BUILD_DIR"
fi
mkdir -p "$BUILD_DIR"

step "CMake configure (vncviewer, BUILD_VIEWER=ON)"
if [ "$CLEAN" = "1" ] || [ ! -f "$BUILD_DIR/build.ninja" ]; then
  # -DOK_FLTK_VERSION=ON pre-seeds the cache var so CMake skips the stale
  # "FLTK must be 1.3" check_cxx_source_compiles test (Fedora 44 ships 1.4.5;
  # the FLTK-1.4 source fixes are committed). See README.copilot.md.
  cmake -G Ninja -S "$SRC_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DBUILD_VIEWER=ON \
    -DOK_FLTK_VERSION=ON \
    -DZLIB_PROVIDER=auto \
    2>&1 | tail -20
else
  echo "    build.ninja exists — skipping configure (use --clean to reconfigure)"
fi

step "Build vncviewer"
cmake --build "$BUILD_DIR" --target vncviewer -- -j"$NPROC" 2>&1 | tail -15

# ── Summary ─────────────────────────────────────────────────────────────────
step "Done"
echo ""
echo "  Binary:"
bin="$BUILD_DIR/vncviewer/vncviewer"
if [ -x "$bin" ]; then
  sz=$(du -sh "$bin" | cut -f1)
  ts=$(date -r "$bin" '+%H:%M:%S')
  printf "    %-55s  %s  %s\n" "$bin" "$sz" "$ts"
else
  printf "    %-55s  MISSING\n" "$bin"
fi
echo ""
elapsed=$(( $(date +%s) - T0 ))
echo "  Total build time: ${elapsed}s"
echo ""
BODY_EOF
)"

# Config injected as environment for the build body (same string both modes).
ENVSTR="SRC_DIR='$SRC_DIR' BUILD_DIR='$BUILD_DIR' CLEAN='$CLEAN'"

# ── Run ─────────────────────────────────────────────────────────────────────
if [ "$MODE" = "local" ]; then
  echo "==> Building vncviewer locally"
  [ "$CLEAN" = "1" ] && echo "    Mode: CLEAN (full rebuild)"
  printf '%s\n' "$BODY" | eval "$ENVSTR bash -s"
else
  echo "==> Building vncviewer on $REMOTE_HOST${SSH_KEY:+ (key: $SSH_KEY)}"
  [ "$CLEAN" = "1" ] && echo "    Mode: CLEAN (full rebuild)"
  ssh_args=()
  [ -n "$SSH_KEY" ] && ssh_args+=(-i "$SSH_KEY")
  printf '%s\n' "$BODY" | ssh "${ssh_args[@]}" "$REMOTE_HOST" "$ENVSTR bash -s"
fi
