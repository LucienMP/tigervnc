#!/bin/bash
# goPreReq.sh — install everything needed to BUILD, RUN and TEST TigerVNC
# (Xvnc + x0vncserver + vncviewer) on Fedora 44, with the performance paths
# enabled. Re-runnable: dnf install is idempotent.
#
#   sudo ./goPreReq.sh            # everything
#   sudo ./goPreReq.sh --plasma   # also pull KDE Plasma for desktop testing
#
# Performance-relevant choices (why these and not the stock ones):
#   - zlib-ng-devel        accelerated zlib; TigerVNC auto-detects it
#                          (ZLIB_PROVIDER=auto) for faster Tight/ZRLE.
#   - libjpeg-turbo-devel  SIMD JPEG encode/decode.
#   - libavcodec-freeworld RPM Fusion build of libavcodec that actually has an
#                          H.264 ENCODER (libx264/openh264). Fedora's stock
#                          libavcodec-free has the decoder but NO H.264 encoder,
#                          so the server-side H.264 encoder needs this.
#   - libva / GBM / DRI3   GPU VA-API + zero-copy buffer paths (Xvnc DRI3,
#                          future AV1 GPU encode).
#   - AVX2/SSE4.1 SIMD in the rfb library needs no package — it is compiled by
#                          gcc with per-file flags and runtime-guarded.

set -euo pipefail

# Re-exec as root if needed.
if [ "${EUID:-$(id -u)}" -ne 0 ]; then
  echo "==> Re-running with sudo..."
  exec sudo -- "$0" "$@"
fi

WANT_PLASMA=0
for arg in "$@"; do
  case "$arg" in
    --plasma) WANT_PLASMA=1 ;;
    *) echo "Unknown argument: $arg"; echo "Usage: sudo $0 [--plasma]"; exit 1 ;;
  esac
done

FEDORA=$(rpm -E %fedora)
if [ "$FEDORA" != "44" ]; then
  echo "WARNING: this script is tuned for Fedora 44; you are on Fedora $FEDORA."
fi

# ── 1. RPM Fusion (free + nonfree) ──────────────────────────────────────────
# Needed for libavcodec-freeworld (H.264 x264 encoder) and the freeworld VA-API
# drivers. Idempotent — no-op if already installed.
echo "==> Enabling RPM Fusion (free + nonfree)..."
dnf install -y \
  "https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-${FEDORA}.noarch.rpm" \
  "https://mirrors.rpmfusion.org/nonfree/fedora/rpmfusion-nonfree-release-${FEDORA}.noarch.rpm" \
  || echo "    (RPM Fusion already present or offline — continuing)"

# ── 2. The 'dnf builddep' command (for the xorg-server build deps) ──────────
echo "==> Ensuring 'dnf builddep' is available..."
dnf install -y "dnf-command(builddep)"

# ── 3. The full package set (one transaction) ──────────────────────────────
PKGS=(
  # build toolchain
  gcc gcc-c++ cmake ninja-build make automake autoconf libtool patch
  pkgconf-pkg-config git gettext

  # TigerVNC core + PERFORMANCE compression/codec libs
  zlib-ng-devel            # accelerated zlib (auto-detected)        [perf]
  libjpeg-turbo-devel      # SIMD JPEG                               [perf]
  pixman-devel
  gnutls-devel nettle-devel

  # viewer (FLTK 1.4) + X11 client/server libraries
  fltk-devel
  libXtst-devel libX11-devel libXext-devel libXdamage-devel
  libXfixes-devel libXrandr-devel libXi-devel libXcursor-devel
  libXrender-devel libXft-devel libxkbfile-devel

  # H.264 decode + encode via libav  (V1 decode, Phase 3 encode)    [perf]
  ffmpeg-free-devel libavcodec-free-devel libavutil-free-devel
  libswscale-free-devel
  libavcodec-freeworld     # provides the x264/openh264 ENCODER     [perf]

  # GPU: VA-API + GBM/DRI3 (Xvnc DRI3 path, GPU encode)             [perf]
  libva-devel libva-utils libdrm-devel mesa-libgbm-devel libepoxy-devel
  mesa-dri-drivers mesa-va-drivers-freeworld

  # autotools macros for the xorg-server 21.1.23 build.
  # NOT covered by `dnf builddep xorg-x11-server` below: Fedora's xorg-server
  # builds with meson now, so its BuildRequires dropped the autotools-era
  # macro packages. We still build 21.1.23 the autotools way (autoreconf +
  # ./configure), so these are needed explicitly or autoreconf dies with
  # "must install xorg-macros/font-util ... before running autoconf".
  xorg-x11-util-macros     # xorg-macros.m4
  xorg-x11-font-utils      # fontutil.m4  (configure.ac: font-util >= 1.1)
  xtrans-devel             # xtrans.m4 + X transport headers

  # runtime needed to start / test Xvnc
  xkeyboard-config xkbcomp xorg-x11-fonts-misc

  # local test desktop + GPU/DRI3 test client
  openbox xterm glx-utils
)

if [ "$WANT_PLASMA" = "1" ]; then
  PKGS+=(plasma-workspace)
fi

echo "==> Installing ${#PKGS[@]} TigerVNC build/runtime packages..."
dnf install -y "${PKGS[@]}"

# ── 4. xorg-server build dependencies (for compiling Xvnc) ──────────────────
# Xvnc is built by patching and compiling xorg-server itself, so it needs the
# full xorg-server build dependency set. Pulling them via builddep avoids
# enumerating ~40 -devel packages by hand.
#
# Note this does NOT cover the autotools macro packages (see section 3) —
# Fedora's xorg-server is a meson build, so builddep gives the library deps
# but not the m4 macros our autotools build of 21.1.23 needs.
echo "==> Installing xorg-x11-server build dependencies (for Xvnc)..."
dnf builddep -y xorg-x11-server

echo ""
echo "===================================================="
echo "  Prerequisites installed."
echo "  Performance paths enabled: zlib-ng, libjpeg-turbo,"
echo "  ffmpeg+x264 (H.264 encode), VA-API + GBM/DRI3."
echo ""
echo "  Sanity checks:"
echo "    pkg-config --modversion zlib            # expect zlib-ng compat"
echo "    pkg-config --modversion fltk            # expect 1.4.x"
echo "    ffmpeg -hide_banner -encoders | grep -E 'libx264|libopenh264'"
echo "    vainfo                                  # GPU VA-API entrypoints"
echo ""
echo "  Next: build with ./goCompileTest.sh (remote) or the local"
echo "  build-viewer + Xvnc relink (see tigervnc/README.copilot.md)."
echo "===================================================="
