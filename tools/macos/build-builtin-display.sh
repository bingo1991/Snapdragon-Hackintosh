#!/usr/bin/env bash
# Cross-compile the ASUS built-in display mode helper on Linux.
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
"$CLANG" -target arm64-apple-macos15.0 -isysroot "$SDK" -fuse-ld=lld \
  -O2 -Wall -Wextra -Werror -fobjc-arc \
  -framework Foundation -framework CoreGraphics \
  -o "$OUT/x1e-builtin-display" "$ROOT/tools/macos/x1e-builtin-display.m"
file "$OUT/x1e-builtin-display"
