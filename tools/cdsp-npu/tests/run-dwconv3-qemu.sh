#!/usr/bin/env bash
# Offline numerics check of the CDSP DWConv3x3 kernels under qemu-hexagon-static (no lab needed).
# Usage: tools/cdsp-npu/tests/run-dwconv3-qemu.sh
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
project="$(cd "$root/.." && pwd)"
cd "$here"

hex_clang="${HEXAGON_CLANG:-}"
if [ -z "$hex_clang" ]; then
  if command -v clang >/dev/null 2>&1; then
    hex_clang="$(command -v clang)"
  fi
  for candidate in \
    "$project/deps/llvm-23.1.9-local/usr/lib/llvm-23/bin/clang" \
    "$project/deps/llvm-23.1.7-local/usr/lib/llvm-23/bin/clang"
  do
    if [ -x "$candidate" ]; then
      hex_clang="$candidate"
      break
    fi
  done
fi
[ -n "$hex_clang" ] && [ -x "$hex_clang" ] ||
  { echo 'missing Hexagon Clang 23.1.7 or newer; set HEXAGON_CLANG.' >&2; exit 1; }
if [[ "$hex_clang" == *"/lib/llvm-23/bin/clang" ]]; then
  llvm_root="$(cd "$(dirname "$hex_clang")/.." && pwd)"
  export LD_LIBRARY_PATH="$llvm_root/lib:$llvm_root/../aarch64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
  export PATH="$llvm_root/bin:$PATH"
fi
hex_version="$("$hex_clang" -dumpversion)"
[ "${hex_version%%.*}" -ge 23 ] ||
  { echo "Clang $hex_version can miscompile Hexagon HVX tails; need 23.1.7 or newer." >&2; exit 1; }

OUT=$(mktemp "${TMPDIR:-/tmp}/x1e-dwconv3.XXXXXXXX")
trap 'rm -f "$OUT"' EXIT
if [ -n "${QEMU_HEXAGON:-}" ]; then
  qemu="$QEMU_HEXAGON"
elif command -v qemu-hexagon-static >/dev/null 2>&1; then
  qemu=qemu-hexagon-static
elif command -v qemu-hexagon >/dev/null 2>&1; then
  qemu=qemu-hexagon
else
  echo 'missing qemu-hexagon/qemu-hexagon-static' >&2
  exit 1
fi
# No CRT here to resolve R_HEX_RELATIVE in static buffer descriptors.
"$hex_clang" --target=hexagon-unknown-linux-musl -mv73 -mhvx -mhvx-length=128b -O2 \
  -ffreestanding -fno-stack-protector -nostdlib -static -fPIC -Wl,-no-pie \
  -ffunction-sections -fdata-sections -fuse-ld=lld -Wl,--gc-sections -Wl,-e,_start \
  -I.. -o "$OUT" dwconv3_qemu.c
"$qemu" -cpu v73 "$OUT"
