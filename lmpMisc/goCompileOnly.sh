#!/bin/bash
# goCompileOnly.sh — Phase A only: CMake/Ninja build, no Xvnc DDX.
#
# Builds the rfb libraries, x0vncserver and utilities. Skips the xorg-server
# fetch/patch/build that goCompile.sh does in its Phase B, so it is the
# fastest way to check that a source change still compiles.
#
# Usage:
#   ./goCompileOnly.sh           # incremental (only changed files)
#   ./goCompileOnly.sh --clean   # wipe build dir and rebuild everything
#
# Override REMOTE=<host> in the environment to build over SSH instead.

set -euo pipefail

# Paths derive from this script's location in the source tree; see common.sh.
. "$(dirname "$(readlink -f "$0")")/common.sh"

REMOTE="${REMOTE:-}"                     # empty = build locally
SSH_KEY="${SSH_KEY:-$HOME/.ssh/lmpshared.priv}"

# xorg-server version must match the patch in unix/xserver21.patch
XSERVER_VER=21.1.23
XSERVER_TAR="xorg-server-${XSERVER_VER}.tar.xz"
XSERVER_URL="https://xorg.freedesktop.org/releases/individual/xserver/${XSERVER_TAR}"

CLEAN=0
for arg in "$@"; do
  case "$arg" in
    --clean) CLEAN=1 ;;
    *) echo "Unknown argument: $arg"; echo "Usage: $0 [--clean]"; exit 1 ;;
  esac
done

echo "==> Connecting to $REMOTE ..."
[ "$CLEAN" = "1" ] && echo "    Mode: CLEAN (full rebuild)"

#ssh -i "$SSH_KEY" "$REMOTE"
#

bash -s << REMOTE_EOF
set -euo pipefail

SRC_DIR=$SRC_DIR
BUILD_DIR=$BUILD_DIR
CACHE_DIR=$CACHE_DIR
XSERVER_VER=$XSERVER_VER
XSERVER_TAR=$XSERVER_TAR
XSERVER_URL=$XSERVER_URL
CLEAN=$CLEAN

NPROC=\$(nproc)
T0=\$(date +%s)

step() {
  local elapsed=\$(( \$(date +%s) - T0 ))
  printf '\n==> [%3ds] %s\n' "\$elapsed" "\$*"
}

die() { echo "ERROR: \$*" >&2; exit 1; }

# ── Phase 0: clean ──────────────────────────────────────────────────────────
if [ "\$CLEAN" = "1" ]; then
  step "Cleaning build directory"
  rm -rf "\$BUILD_DIR"
fi

mkdir -p "\$BUILD_DIR" "\$CACHE_DIR"

# ── Phase A: CMake / Ninja ──────────────────────────────────────────────────
step "Phase A — CMake configure"

if [ "\$CLEAN" = "1" ] || [ ! -f "\$BUILD_DIR/build.ninja" ]; then
  cmake -G Ninja \
    -S "\$SRC_DIR" \
    -B "\$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DENABLE_VAAPI=ON \
    -DZLIB_PROVIDER=auto \
    -DBUILD_VIEWER=OFF \
    2>&1 | tail -20
else
  echo "    build.ninja exists — skipping configure (use --clean to reconfigure)"
fi

step "Phase A — Ninja build"
cmake --build "\$BUILD_DIR" -- -j"\$NPROC" 2>&1 | tail -10

# ── Phase B: Xvnc (xorg-server + TigerVNC DDX) ──────────────────────────────
XSERVER_BUILD="\$BUILD_DIR/unix/xserver"
VNC_BUILD="\$XSERVER_BUILD/hw/vnc"

step "Phase B — Fetch xorg-server \$XSERVER_VER"

if [ ! -f "\$CACHE_DIR/\$XSERVER_TAR" ]; then
  echo "    Downloading \$XSERVER_URL ..."
  curl -fL --progress-bar -o "\$CACHE_DIR/\$XSERVER_TAR" "\$XSERVER_URL"
else
  echo "    Cached: \$CACHE_DIR/\$XSERVER_TAR"
fi

if [ "\$CLEAN" = "1" ] || [ ! -f "\$XSERVER_BUILD/configure" ]; then
  step "Phase B — Unpack and merge source trees"

  # 1. Lay down TigerVNC's hw/vnc skeleton first.
  mkdir -p "\$BUILD_DIR/unix"
  cp -R "\$SRC_DIR/unix/xserver" "\$BUILD_DIR/unix/"

  # 2. Overlay the full xorg-server source on top (preserves hw/vnc files).
  tar -xf "\$CACHE_DIR/\$XSERVER_TAR" \
      --strip-components=1 \
      -C "\$XSERVER_BUILD"

  # 3. Apply TigerVNC's xserver patch.
  step "Phase B — Apply xserver21.patch"
  cp "\$XSERVER_BUILD/configure.ac" "\$XSERVER_BUILD/configure.ac.orig"
  patch -d "\$XSERVER_BUILD" -p1 < "\$SRC_DIR/unix/xserver21.patch"

  # 4. Regenerate autotools files.
  step "Phase B — autoreconf"
  ( cd "\$XSERVER_BUILD" && autoreconf -fiv 2>&1 | tail -5 )

  # 5. Configure.
  step "Phase B — ./configure"
  ( cd "\$XSERVER_BUILD" && ./configure \
      --with-pic \
      --without-dtrace \
      --disable-static \
      --disable-dri \
      --disable-xinerama \
      --disable-xvfb \
      --disable-xnest \
      --disable-xorg \
      --disable-dmx \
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

# 6. Fix RandrGlue.h symlink — TIGERVNC_SRCDIR resolves to the CMake build
#    root which has no headers; point directly at the NFS source tree.
if [ ! -L "\$VNC_BUILD/RandrGlue.h" ]; then
  ln -sf "\$SRC_DIR/unix/common/RandrGlue.h" "\$VNC_BUILD/RandrGlue.h"
  echo "    Created RandrGlue.h symlink"
fi

# 7a. Build the xorg-server support libraries Xvnc links against
#     (fb, dix, os, mi, render, randr, ...). A make confined to hw/vnc cannot
#     build ../../fb/libfb.la etc.; those come only from recursing the xserver
#     top. Guarded so incremental rebuilds stay fast.
step "Phase B — make xserver support libs"
if [ ! -f "\$XSERVER_BUILD/fb/libfb.la" ]; then
  ( cd "\$XSERVER_BUILD" && make -j"\$NPROC" \\
      TIGERVNC_SRCDIR="\$SRC_DIR" \\
      CPPFLAGS="-I\$SRC_DIR/common -I\$SRC_DIR/unix/common" \\
      2>&1 | grep -E 'error:|Error' | tail -20 ) || true
fi

# 7. Build Xvnc.
step "Phase B — make Xvnc"
( cd "\$VNC_BUILD" && make -j"\$NPROC" \
    TIGERVNC_SRCDIR="\$SRC_DIR" \
    CPPFLAGS="-I\$SRC_DIR/common -I\$SRC_DIR/unix/common" \
    2>&1 | grep -E 'error:|CXXLD|CC |CXX |Xvnc\b' | tail -20 ) || true

# ── Summary ──────────────────────────────────────────────────────────────────
step "Done"
echo ""
echo "  Binaries:"
for bin in \
    "\$BUILD_DIR/unix/x0vncserver/x0vncserver" \
    "\$VNC_BUILD/Xvnc"; do
  if [ -x "\$bin" ]; then
    sz=\$(du -sh "\$bin" | cut -f1)
    ts=\$(date -r "\$bin" '+%H:%M:%S')
    printf "    %-55s  %s  %s\n" "\$bin" "\$sz" "\$ts"
  else
    printf "    %-55s  MISSING\n" "\$bin"
  fi
done
echo ""
elapsed=\$(( \$(date +%s) - T0 ))
echo "  Total build time: \${elapsed}s"
echo ""
REMOTE_EOF
