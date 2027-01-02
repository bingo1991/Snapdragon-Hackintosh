#!/usr/bin/env bash
# Cross-compile the CPU and VideoToolbox capability probes on Linux.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
DVM="${DVM_DIR:-}"
if [ -z "$DVM" ]; then
  if [ -d "$PROJECT/xnulinux-dvm/toolchains/sdks" ]; then
    DVM="$PROJECT/xnulinux-dvm"
  else
    DVM="$HOME/Documents/Github/xnulinux-dvm"
  fi
fi
SDK="${MACOS_SDK:-$DVM/toolchains/sdks/MacOSX26.1.sdk}"
LLVM_BIN="${LLVM_BIN:-/usr/lib/llvm-21/bin}"
if [ -x "$LLVM_BIN/clang" ]; then
  CLANG="${CLANG:-$LLVM_BIN/clang}"
else
  CLANG="${CLANG:-$(command -v clang)}"
fi
export PATH="$LLVM_BIN:$PATH"
[ -f "$SDK/usr/lib/libSystem.tbd" ] || { echo "missing macOS SDK: $SDK" >&2; exit 1; }
[ -x "$CLANG" ] || { echo "missing clang: $CLANG" >&2; exit 1; }

OUT="$ROOT/build/stage-macos"
mkdir -p "$OUT"
COMMON=(-target arm64-apple-macos15.0 -isysroot "$SDK" -fuse-ld=lld
        -O2 -Wall -Wextra -Werror)
"$CLANG" "${COMMON[@]}" -o "$OUT/x1e-cpu-probe" \
  "$ROOT/tools/macos/x1e-cpu-probe.c"
"$CLANG" "${COMMON[@]}" -framework CoreMedia -framework VideoToolbox \
  -o "$OUT/x1e-vt-probe" "$ROOT/tools/macos/x1e-vt-probe.c"
file "$OUT/x1e-cpu-probe" "$OUT/x1e-vt-probe"
