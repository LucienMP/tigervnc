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
  xorg-x11-xtrans-devel    # xtrans.m4 + X transport headers

  # runtime needed to start / test Xvnc
  xkeyboard-config xkbcomp xorg-x11-fonts-misc

  # local test desktop + GPU/DRI3 test client
  openbox xterm glx-utils

  # ── test suites ───────────────────────────────────────────────────────────
  # gtest-devel gates tests/unit ENTIRELY. Without it CMake reports
  # "Could NOT find GTest" and skips the whole directory in silence — no
  # error, no target, and `ninja` still exits 0, so it is easy to believe
  # the tests pass when they were never built. That directory holds the
  # upstream correctness tests for code the SIMD work rewrites, including
  # tests/unit/pixelformat.cxx and tests/unit/conv.cxx covering the
  # PixelFormatAVX2 / PixelFormatSSSE3 paths. Only gtest_main is used; gmock
  # is not needed.
  #
  # Installing this is not sufficient on an existing build tree: goCompile.sh
  # skips the cmake step whenever build.ninja is already present, so the
  # tests/unit targets never get generated. Run goCompile.sh --clean (or
  # cmake by hand) once after installing.
  gtest-devel

  # xrefresh forces a full-screen expose. goMeasureX1.sh uses it to dirty the
  # whole framebuffer on every pass, which is what generates the capture load
  # it measures. It ships in its own package and is NOT installed by default,
  # and its absence is silent: the flood loop redirects to /dev/null, so the
  # benchmark appears to run normally while driving almost no load. Install
  # standalone with:
  #
  #     sudo dnf install -y xrefresh
  #
  # The script falls back to repainting the root window with xsetroot when
  # xrefresh is missing, which dirties the same area; xrefresh is simply the
  # more direct workload.
  #
  # Caveat worth knowing before reading its numbers: goMeasureX1.sh measures
  # vncGetScreenImage(), which a normal Xvnc never calls. Its only caller is
  # XserverDesktop::grabRegion(), which returns early unless shadowFramebuffer
  # is set, and that is allocated only when setFramebuffer() gets a null
  # pointer. xvnc.c always supplies a real framebuffer, so the batch/serial
  # comparison exercises nothing on a stock Xvnc regardless of the workload.
  xrefresh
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
echo "    pkg-config --modversion gtest           # expect 1.17.x (tests/unit)"
echo "    ffmpeg -hide_banner -encoders | grep -E 'libx264|libopenh264'"
echo "    vainfo                                  # GPU VA-API entrypoints"
echo ""
echo "  Tests — what each needs:"
echo "    ./goSimdTest.sh          SIMD harnesses; needs only a server build"
echo "    ctest --test-dir <build> tests/unit; needs gtest-devel AND a"
echo "                             RECONFIGURE. goCompile.sh skips cmake when"
echo "                             build.ninja already exists, so after"
echo "                             installing gtest run goCompile.sh --clean"
echo "                             (or cmake by hand) or the dir stays skipped"
echo "    ./goMeasureX1.sh         GetImageBatch bench; needs a built Xvnc"
echo "                             and xrefresh for a real workload:"
echo "                               sudo dnf install -y xrefresh"
echo "                             (see the note in section 3 — the code path"
echo "                             it measures is not reached by a stock Xvnc)"
echo "    ./goH264Perf.sh          H.264 decode perf; needs /tmp/ms.264 and"
echo "                             /tmp/ss.264 capture files to exist"
echo ""
echo "  Not covered by any package: tests/perf/fbperf needs the viewer, i.e."
echo "  a build with -DBUILD_VIEWER=ON (goCompile.sh sets it OFF). Build it"
echo "  via ./goCompileViewer.sh --local."
echo ""
echo "  Next: build with ./goCompile.sh --local (server + Xvnc), and"
echo "  ./goCompileViewer.sh --local for the viewer."
echo "===================================================="
