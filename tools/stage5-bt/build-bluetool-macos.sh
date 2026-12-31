#!/usr/bin/env bash
# Build or cross-compile x1e-bluetool (arm64, macOS 15+ ABI) -> build/stage5-bt/x1e-bluetool
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/build/stage5-bt"
DVM="${DVM_DIR:-}"
if [ -z "$DVM" ]; then
  if [ -d "$ROOT/../xnulinux-dvm/toolchains/sdks" ]; then
    DVM="$(cd "$ROOT/../xnulinux-dvm" && pwd)"
  else
    DVM="$HOME/Documents/Github/xnulinux-dvm"
  fi
fi
mkdir -p "$OUT"

if [[ "$(uname -s)" == "Darwin" ]]; then
  SDK="${MACOS_SDK:-$(xcrun --sdk macosx --show-sdk-path)}"
  CLANG="${CLANG:-/usr/bin/clang}"
  "$CLANG" -target arm64-apple-macos15.0 -isysroot "$SDK" -Os -Wall -Wextra -Werror -fblocks \
    -o "$OUT/x1e-bluetool" "$ROOT/tools/stage5-bt/x1e-bluetool.c"
  codesign --force --sign - --timestamp=none "$OUT/x1e-bluetool"
else
  LLVM_BIN="${LLVM_BIN:-/usr/lib/llvm-21/bin}"
  CLANG="${CLANG:-$LLVM_BIN/clang}"
  SDK="${MACOS_SDK:-$DVM/toolchains/sdks/MacOSX26.1.sdk}"
  export PATH="$LLVM_BIN:$PATH"
  "$CLANG" -target arm64-apple-macos15.0 -isysroot "$SDK" -fuse-ld=lld -Os -Wall -Wextra -Werror -fblocks \
    -o "$OUT/x1e-bluetool" "$ROOT/tools/stage5-bt/x1e-bluetool.c"
  python3 "$ROOT/tools/macos/sign-macho-linux.py" "$OUT/x1e-bluetool" \
    --identifier org.x1e.bluetool
  python3 "$ROOT/tools/macos/sign-macho-linux.py" "$OUT/x1e-bluetool" --verify-only
fi
file "$OUT/x1e-bluetool" | grep -q "Mach-O 64-bit arm64 executable"
