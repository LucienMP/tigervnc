#!/bin/bash
# goRemoteVaapi.sh — build + run the video-encode bench on a remote GPU box.
#
# Ships vaapibench.cxx (which replicates the Phase E H264Encoder
# pipeline with libav directly) plus this machine's ffmpeg headers, and
# links against the remote's ffmpeg runtime. That makes the bench
# runnable on a GPU host that has the ffmpeg libraries but no -devel
# packages and no sudo — the usual state of a test box.
#
# The header/runtime ABI must match: the script refuses to run if the
# remote's libavcodec/libavutil/libswscale sonames differ from the
# local headers' package versions.
#
# Usage:
#   ./goRemoteVaapi.sh user@host [codec ...]     # default: h264 hevc av1 x264
#   VAAPI_DEVICE=/dev/dri/renderD129 ./goRemoteVaapi.sh user@host
#   SSH_KEY=~/.ssh/key ./goRemoteVaapi.sh user@host
set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

TARGET="${1:?usage: $0 user@host [codec ...]}"
shift || true
CODECS="$*"

SSH="ssh"; SCP="scp"
if [ -n "${SSHPASS:-}" ]; then SSH="sshpass -e ssh"; SCP="sshpass -e scp"; fi
SSHOPTS="-o StrictHostKeyChecking=accept-new -o ConnectTimeout=15"
if [ -n "${SSH_KEY:-}" ] && [ -f "${SSH_KEY}" ]; then
  SSHOPTS="$SSHOPTS -i $SSH_KEY -o IdentitiesOnly=yes"
fi

FFINC=$(pkg-config --variable=includedir libavcodec 2>/dev/null || echo /usr/include)
[ -d "$FFINC/libavcodec" ] || FFINC=$(dirname "$(find /usr/include -maxdepth 3 -name avcodec.h | head -1)")/..
[ -d "$FFINC/libavcodec" ] || { echo "ERROR: no ffmpeg headers found locally"; exit 1; }

# ABI check: local header version vs remote runtime soname
for mod in libavcodec libavutil libswscale; do
  lv=$(pkg-config --modversion "$mod" 2>/dev/null || echo "?")
  rv=$($SSH $SSHOPTS "$TARGET" "ls /usr/lib64/${mod}.so.*.*.* 2>/dev/null | head -1 | sed 's/.*so\.//'" || true)
  if [ -z "$rv" ]; then
    echo "ERROR: $mod runtime not found on $TARGET"; exit 1
  fi
  if [ "$lv" != "$rv" ]; then
    echo "ERROR: $mod ABI mismatch — local headers $lv, remote runtime $rv"
    echo "       Install matching ffmpeg-devel locally, or build on the target."
    exit 1
  fi
done

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/vaapibench"
cp "$SRC_DIR/lmpMisc/vaapibench.cxx" "$WORK/vaapibench/"
cp -r "$FFINC/libavcodec" "$FFINC/libavutil" "$FFINC/libswscale" \
      "$WORK/vaapibench/" 2>/dev/null || true

cat > "$WORK/vaapibench/build.sh" <<'EOF'
set -e
cd "$(dirname "$0")"
g++ -O2 -std=gnu++17 -I. vaapibench.cxx \
    /usr/lib64/libavcodec.so.* /usr/lib64/libavutil.so.* \
    /usr/lib64/libswscale.so.* \
    -o vaapibench 2>&1 | grep -v "^$" || true
[ -x ./vaapibench ] || { echo "BUILD FAILED"; exit 1; }
EOF
chmod +x "$WORK/vaapibench/build.sh"

tar -C "$WORK" -czf "$WORK/vaapibench.tgz" vaapibench
$SCP $SSHOPTS "$WORK/vaapibench.tgz" "$TARGET:/tmp/" >/dev/null
$SSH $SSHOPTS "$TARGET" \
  "cd /tmp && rm -rf vaapibench && tar xzf vaapibench.tgz && \
   bash vaapibench/build.sh && \
   VAAPI_DEVICE='${VAAPI_DEVICE:-/dev/dri/renderD128}' \
   VB_DUMP='${VB_DUMP:-}' VB_DEBUG='${VB_DEBUG:-}' \
   ./vaapibench/vaapibench $CODECS"
