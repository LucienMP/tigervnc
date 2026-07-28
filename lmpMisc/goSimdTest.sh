#!/bin/bash
# goSimdTest.sh — build and run the standalone SIMD correctness/perf harnesses.
#
# These are the direct checks on the accelerated code paths. Each one verifies
# the SIMD implementation is byte-identical to a scalar reference before
# reporting any timings, so a PASS here means the fast path is correct, not
# merely fast.
#
#   encsimd_test    EncodeManager  avx2_checkSolid32 / avx2_runLength32
#   tightpal_test   TightDecoder   AVX2 palette filters
#   analyse_test    EncodeManager  restructured analyseRect
#
# Usage:
#   ./goSimdTest.sh                  # build + run all three
#   ./goSimdTest.sh encsimd_test     # just one
#
# Builds against $BUILD_DIR by default; override BLD= to point elsewhere.
set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

BLD="${BLD:-$BUILD_DIR}"
OUTDIR="${OUTDIR:-$BLD/lmpMisc-tests}"

[ -d "$BLD/common/rfb" ] || {
  echo "ERROR: no rfb build found under $BLD"
  echo "       Build it with: ./goCompile.sh --local"
  exit 1
}

mkdir -p "$OUTDIR"

# Link order matters for static archives: dependents before dependencies.
LIBS=()
for l in rfbclient rfbserver rfb rdr network core; do
  case "$l" in
    rfb|rfbclient|rfbserver) a="$BLD/common/rfb/lib${l}.a" ;;
    *)                       a="$BLD/common/${l}/lib${l}.a" ;;
  esac
  [ -f "$a" ] && LIBS+=("$a")
done

TESTS=("${@:-}")
[ -z "${TESTS[0]:-}" ] && TESTS=(encsimd_test tightpal_test analyse_test roundtrip_test region_test solidregion_test rleheuristic_test tightenc_test h264enc_test capreport_test)

# System libraries the static archives reference. Resolved one module at
# a time so a missing optional module (e.g. libva on a headless builder)
# degrades to "not linked" instead of emptying the whole list.
SYSLIBS=""
for mod in libjpeg zlib libzstd pixman-1 gnutls nettle hogweed gmp libva libva-drm \
           libavcodec libavutil libswscale; do
  SYSLIBS+=" $(pkg-config --libs "$mod" 2>/dev/null || true)"
done
SYSLIBS+=" -lpam"

fails=0
for t in "${TESTS[@]}"; do
  src="$LMPMISC_DIR/${t}.cxx"
  [ -f "$src" ] || { echo "ERROR: no such test: $src"; exit 1; }

  echo "==> building $t"
  g++ -O2 -g -std=gnu++17 -mavx2 \
    -I"$SRC_DIR/common" -I"$BLD" \
    $(pkg-config --cflags pixman-1 libavcodec libavutil libswscale 2>/dev/null || true) \
    -DHAVE_CONFIG_H \
    "$src" "${LIBS[@]}" \
    $SYSLIBS \
    -lpthread \
    -o "$OUTDIR/$t"

  echo "==> running $t"
  if "$OUTDIR/$t"; then
    echo "    $t: PASS"
  else
    echo "    $t: FAIL (exit $?)"
    fails=$((fails + 1))
  fi
  echo ""
done

if [ "$fails" -gt 0 ]; then
  echo "=== $fails test(s) FAILED ==="
  exit 1
fi
echo "=== all SIMD tests passed ==="
