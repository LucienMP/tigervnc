#!/bin/bash
# Build and run the standalone H.264 decode perf harness against the local
# librfb.a. Usage: ./goH264Perf.sh [extra g++ flags]
set -euo pipefail
SRC=/home/lucienmp/tiger/tigervnc
BLD=/home/lucienmp/tiger/build-viewer
EXTRA="${*:-}"

g++ -O2 -g -std=gnu++17 $EXTRA \
  -I"$SRC/common" -I"$BLD" \
  -DHAVE_CONFIG_H \
  /home/lucienmp/tiger/h264perf.cxx \
  "$BLD/common/rfb/librfb.a" \
  "$BLD/common/rdr/librdr.a" \
  "$BLD/common/network/libnetwork.a" \
  "$BLD/common/core/libcore.a" \
  $(pkg-config --libs libavcodec libavutil libswscale) \
  $(pkg-config --libs libjpeg zlib) \
  -lpthread \
  -o /home/lucienmp/tiger/h264perf

echo "=== nproc: $(nproc) ==="
/home/lucienmp/tiger/h264perf /tmp/ms.264 1920 1080 40
/home/lucienmp/tiger/h264perf /tmp/ss.264 1920 1080 40
