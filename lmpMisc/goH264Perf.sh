#!/bin/bash
# Build and run the standalone H.264 decode perf harness against the local
# rfb libraries. Usage: ./goH264Perf.sh [extra g++ flags]
#
# Links librfbclient/librfbserver/librfb separately: upstream split the old
# single librfb.a into common/client/server halves, and the H.264 decoder
# lives in the client half.
set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

BLD="${BLD:-$VIEWER_BUILD_DIR}"
EXTRA="${*:-}"
OUT="${OUT:-$BLD/h264perf}"

[ -d "$BLD" ] || { echo "ERROR: build dir not found: $BLD"; \
                   echo "       Build it with: ./goCompileViewer.sh --local"; exit 1; }

# Link order matters for static archives: dependents before dependencies.
LIBS=()
for l in rfbclient rfbserver rfb rdr network core; do
  # the three rfb archives all live under common/rfb/
  case "$l" in
    rfb|rfbclient|rfbserver) a="$BLD/common/rfb/lib${l}.a" ;;
    *)                       a="$BLD/common/${l}/lib${l}.a" ;;
  esac
  [ -f "$a" ] && LIBS+=("$a")
done
[ ${#LIBS[@]} -gt 0 ] || { echo "ERROR: no rfb archives found under $BLD"; exit 1; }

g++ -O2 -g -std=gnu++17 $EXTRA \
  -I"$SRC_DIR/common" -I"$BLD" \
  -DHAVE_CONFIG_H \
  "$LMPMISC_DIR/h264perf.cxx" \
  "${LIBS[@]}" \
  $(pkg-config --libs libavcodec libavutil libswscale) \
  $(pkg-config --libs libjpeg zlib) \
  -lpthread \
  -o "$OUT"

echo "=== nproc: $(nproc) ==="
for stream in /tmp/ms.264 /tmp/ss.264; do
  if [ -f "$stream" ]; then
    "$OUT" "$stream" 1920 1080 40
  else
    echo "SKIP: $stream not present (capture one first)"
  fi
done
