#!/bin/bash
# goCompile.sh — Build TigerVNC (rfb + x0vncserver + Xvnc) locally or remotely.
#
#   Phase A: CMake/Ninja — rfb library, x0vncserver, w0vncserver, utilities
#   Phase B: Xvnc        — fetch xorg-server, patch, configure, build the DDX
#
# The build logic is identical local vs remote; only the execution wrapper
# differs. The body is piped to `bash -s` (local) or `ssh ... bash -s`
# (remote); runtime config is injected as environment variables so the same
# literal body runs in both places.
#
# Usage:
#   ./goCompile.sh --local                                  # build on this host
#   ./goCompile.sh --remote user@host --key ~/.ssh/id       # build over SSH
#   ./goCompile.sh --local --clean                          # wipe + full rebuild
#
# Options:
#   --local                 Build on the current machine.
#   --remote user@host      Build on a remote machine over SSH.
#   --key <path>            SSH private key for --remote (optional; falls back
#                           to ssh-agent / default keys if omitted).
#   --clean                 Wipe the build dir and rebuild from scratch.
#   --src <dir>             TigerVNC source tree    (default: the checkout
#                           this script lives in)
#   --build <dir>           Out-of-tree build root  (default <src>-build)
#   --cache <dir>           Tarball cache           (default <src>-cache)
#
# NOTE: --src/--build/--cache are paths on the machine that does the build
#       (the remote host when --remote is used). For --remote the source tree
#       must already exist there (e.g. NFS-mounted or rsync'd).

set -euo pipefail

# ── Defaults ────────────────────────────────────────────────────────────────
# SRC_DIR/BUILD_DIR/CACHE_DIR default to values derived from this script's
# location inside the source tree; see common.sh.
. "$(dirname "$(readlink -f "$0")")/common.sh"

MODE=""
REMOTE_HOST=""
SSH_KEY=""
CLEAN=0

# xorg-server version must match the patch in unix/xserver21.patch
XSERVER_VER=21.1.23
XSERVER_TAR="xorg-server-${XSERVER_VER}.tar.xz"
XSERVER_URL="https://xorg.freedesktop.org/releases/individual/xserver/${XSERVER_TAR}"

usage() { sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; }

# ── Argument parsing ────────────────────────────────────────────────────────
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
# Reads config from the environment: SRC_DIR BUILD_DIR CACHE_DIR XSERVER_VER
# XSERVER_TAR XSERVER_URL CLEAN.
BODY="$(cat <<'BODY_EOF'
set -euo pipefail

NPROC=$(nproc)
T0=$(date +%s)

step() {
  local elapsed=$(( $(date +%s) - T0 ))
  printf '\n==> [%3ds] %s\n' "$elapsed" "$*"
}
die() { echo "ERROR: $*" >&2; exit 1; }

# ── Phase 0: clean ──────────────────────────────────────────────────────────
if [ "$CLEAN" = "1" ]; then
  step "Cleaning build directory"
  rm -rf "$BUILD_DIR"
fi
mkdir -p "$BUILD_DIR" "$CACHE_DIR"

# ── Phase A: CMake / Ninja ──────────────────────────────────────────────────
step "Phase A — CMake configure"
if [ "$CLEAN" = "1" ] || [ ! -f "$BUILD_DIR/build.ninja" ]; then
  cmake -G Ninja -S "$SRC_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DENABLE_VAAPI=ON \
    -DZLIB_PROVIDER=auto \
    -DBUILD_VIEWER=OFF \
    2>&1 | tail -20
else
  echo "    build.ninja exists — skipping configure (use --clean to reconfigure)"
fi

step "Phase A — Ninja build"
cmake --build "$BUILD_DIR" -- -j"$NPROC" 2>&1 | tail -10

# ── Phase B: Xvnc (xorg-server + TigerVNC DDX) ──────────────────────────────
XSERVER_BUILD="$BUILD_DIR/unix/xserver"
VNC_BUILD="$XSERVER_BUILD/hw/vnc"

step "Phase B — Fetch xorg-server $XSERVER_VER"
if [ ! -f "$CACHE_DIR/$XSERVER_TAR" ]; then
  echo "    Downloading $XSERVER_URL ..."
  curl -fL --progress-bar -o "$CACHE_DIR/$XSERVER_TAR" "$XSERVER_URL"
else
  echo "    Cached: $CACHE_DIR/$XSERVER_TAR"
fi

if [ "$CLEAN" = "1" ] || [ ! -f "$XSERVER_BUILD/configure" ]; then
  step "Phase B — Unpack and merge source trees"
  # 1. Lay down TigerVNC's hw/vnc skeleton first.
  mkdir -p "$BUILD_DIR/unix"
  cp -R "$SRC_DIR/unix/xserver" "$BUILD_DIR/unix/"
  # 2. Overlay the full xorg-server source on top (preserves hw/vnc files).
  tar -xf "$CACHE_DIR/$XSERVER_TAR" --strip-components=1 -C "$XSERVER_BUILD"

  step "Phase B — Apply xserver21.patch"
  cp "$XSERVER_BUILD/configure.ac" "$XSERVER_BUILD/configure.ac.orig"
  patch -d "$XSERVER_BUILD" -p1 < "$SRC_DIR/unix/xserver21.patch"

  step "Phase B — autoreconf"
  ( cd "$XSERVER_BUILD" && autoreconf -fiv 2>&1 | tail -5 )

  step "Phase B — ./configure"
  ( cd "$XSERVER_BUILD" && ./configure \
      --with-pic \
      --without-dtrace \
      --disable-static \
      --disable-dri \
      --disable-xinerama \
      --disable-xvfb \
      --disable-xnest \
      --disable-xorg \
      --disable-xwin \
      --disable-xephyr \
      --disable-kdrive \
      --disable-config-hal \
      --disable-config-udev \
      --disable-dri2 \
      --enable-glx \
      --with-default-font-path="catalogue:/etc/X11/fontpath.d,built-ins" \
      --with-xkb-path=/usr/share/X11/xkb \
      --with-xkb-output=/var/lib/xkb \
      --with-xkb-bin-directory=/usr/bin \
      --with-serverconfig-path=/usr/lib64/xorg \
      2>&1 | tail -10 )
else
  echo "    xserver configure exists — skipping setup (use --clean to redo)"
fi

# Fix RandrGlue.h symlink — TIGERVNC_SRCDIR resolves to the CMake build root
# which has no headers; point directly at the source tree.
if [ ! -L "$VNC_BUILD/RandrGlue.h" ]; then
  ln -sf "$SRC_DIR/unix/common/RandrGlue.h" "$VNC_BUILD/RandrGlue.h"
  echo "    Created RandrGlue.h symlink"
fi

# Build the xorg-server support libraries Xvnc links against (fb, dix, os, mi,
# render, randr, ...). A make confined to hw/vnc cannot build ../../fb/libfb.la
# etc.; those come only from recursing the xserver top. Guarded so incremental
# rebuilds skip straight to the fast hw/vnc make.
# NB: the `|| true` guards against grep exiting 1 on a clean (no-match) build,
# which under `set -e -o pipefail` would otherwise abort before "Done".
step "Phase B — make xserver support libs"
if [ "$CLEAN" = "1" ] || [ ! -f "$XSERVER_BUILD/fb/libfb.la" ]; then
  ( cd "$XSERVER_BUILD" && make -j"$NPROC" \
      TIGERVNC_SRCDIR="$SRC_DIR" \
      CPPFLAGS="-I$SRC_DIR/common -I$SRC_DIR/unix/common" \
      2>&1 | grep -E 'error:|Error' | tail -20 ) || true
fi

step "Phase B — make Xvnc"
( cd "$VNC_BUILD" && make -j"$NPROC" \
    TIGERVNC_SRCDIR="$SRC_DIR" \
    CPPFLAGS="-I$SRC_DIR/common -I$SRC_DIR/unix/common" \
    2>&1 | grep -E 'error:|CXXLD|CC |CXX |Xvnc\b' | tail -20 ) || true

# ── Summary ─────────────────────────────────────────────────────────────────
step "Done"
echo ""
echo "  Binaries:"
for bin in \
    "$BUILD_DIR/unix/x0vncserver/x0vncserver" \
    "$VNC_BUILD/Xvnc"; do
  if [ -x "$bin" ]; then
    sz=$(du -sh "$bin" | cut -f1)
    ts=$(date -r "$bin" '+%H:%M:%S')
    printf "    %-55s  %s  %s\n" "$bin" "$sz" "$ts"
  else
    printf "    %-55s  MISSING\n" "$bin"
  fi
done
echo ""
elapsed=$(( $(date +%s) - T0 ))
echo "  Total build time: ${elapsed}s"
echo ""
BODY_EOF
)"

# Config injected as environment for the build body (same string both modes).
ENVSTR="SRC_DIR='$SRC_DIR' BUILD_DIR='$BUILD_DIR' CACHE_DIR='$CACHE_DIR' \
XSERVER_VER='$XSERVER_VER' XSERVER_TAR='$XSERVER_TAR' XSERVER_URL='$XSERVER_URL' \
CLEAN='$CLEAN'"

# ── Run ─────────────────────────────────────────────────────────────────────
if [ "$MODE" = "local" ]; then
  echo "==> Building locally"
  [ "$CLEAN" = "1" ] && echo "    Mode: CLEAN (full rebuild)"
  printf '%s\n' "$BODY" | eval "$ENVSTR bash -s"
else
  echo "==> Building on $REMOTE_HOST${SSH_KEY:+ (key: $SSH_KEY)}"
  [ "$CLEAN" = "1" ] && echo "    Mode: CLEAN (full rebuild)"
  ssh_args=()
  [ -n "$SSH_KEY" ] && ssh_args+=(-i "$SSH_KEY")
  printf '%s\n' "$BODY" | ssh "${ssh_args[@]}" "$REMOTE_HOST" "$ENVSTR bash -s"
fi
