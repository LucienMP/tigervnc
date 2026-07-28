#!/bin/bash
# goRemoteAvx512.sh — build + run the SIMD kernel bench on a remote box.
#
# Ships only the three SIMD TUs + headers + simdbench.cxx (no TigerVNC
# libraries), compiles each TU with its own ISA flags remotely, and runs
# the bench. Made for measuring the AVX-512 tier on hardware that has it
# (this checkout's local machine is AVX2-only).
#
# Usage:
#   ./goRemoteAvx512.sh user@host                # key auth
#   SSHPASS=secret ./goRemoteAvx512.sh user@host # sshpass auth
set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

TARGET="${1:?usage: $0 user@host}"
SSH="ssh"
SCP="scp"
if [ -n "${SSHPASS:-}" ]; then
  SSH="sshpass -e ssh"
  SCP="sshpass -e scp"
fi
SSHOPTS="-o StrictHostKeyChecking=accept-new -o ConnectTimeout=15"
# SSH_KEY follows the same convention as common.sh; unset means "use
# whatever the agent/ssh_config provides".
if [ -n "${SSH_KEY:-}" ] && [ -f "${SSH_KEY}" ]; then
  SSHOPTS="$SSHOPTS -i $SSH_KEY -o IdentitiesOnly=yes"
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$WORK/simdbench/common/rfb" "$WORK/simdbench/lmpMisc"
cp "$SRC_DIR"/common/rfb/EncodeManagerSIMD.{h,cxx} \
   "$SRC_DIR"/common/rfb/EncodeManagerAVX512.{h,cxx} \
   "$SRC_DIR"/common/rfb/TightEncoderSIMD.{h,cxx} \
   "$WORK/simdbench/common/rfb/"
cp "$SRC_DIR/lmpMisc/simdbench.cxx" "$WORK/simdbench/lmpMisc/"

cat > "$WORK/simdbench/build.sh" <<'EOF'
set -e
cd "$(dirname "$0")"
g++ -O2 -std=gnu++17 -Icommon -mavx2 -c common/rfb/EncodeManagerSIMD.cxx -o ems.o
g++ -O2 -std=gnu++17 -Icommon -mavx2 -c common/rfb/TightEncoderSIMD.cxx -o tes.o
g++ -O2 -std=gnu++17 -Icommon -mavx512f -mavx512bw -c common/rfb/EncodeManagerAVX512.cxx -o e512.o
g++ -O2 -std=gnu++17 -Icommon lmpMisc/simdbench.cxx ems.o tes.o e512.o -o simdbench
./simdbench
EOF
chmod +x "$WORK/simdbench/build.sh"

tar -C "$WORK" -czf "$WORK/simdbench.tgz" simdbench
$SCP $SSHOPTS "$WORK/simdbench.tgz" "$TARGET:/tmp/" >/dev/null
$SSH $SSHOPTS "$TARGET" \
  'cd /tmp && rm -rf simdbench && tar xzf simdbench.tgz && bash simdbench/build.sh'
