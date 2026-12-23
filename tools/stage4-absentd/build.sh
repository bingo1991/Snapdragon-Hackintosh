#!/usr/bin/env bash
# Build x1e-absentd (arm64e, macOS 15+ ABI) with the local MobileActivation bridge.
# macOS uses clang + ad-hoc codesign; Linux cross-builds as arm64e with cctools ld,
# TAPI link stubs, and a standalone AMFI-compatible ad-hoc signature.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
OUT="$ROOT/build/stage4-absentd"
SRC="$ROOT/tools/stage4-absentd"
mkdir -p "$OUT"

if [[ "$(uname -s)" == "Darwin" ]]; then
  SDK="${MACOS_SDK:-$(xcrun --sdk macosx --show-sdk-path)}"
  CLANG="${CLANG:-/usr/bin/clang}"
  "$CLANG" -target arm64e-apple-macos15.0 -isysroot "$SDK" -Os -Wall -Wextra -Werror     -fblocks -fobjc-arc -fobjc-runtime=macosx-15.0     -framework Foundation -framework CoreFoundation     -o "$OUT/x1e-absentd" "$SRC/absentd.c" "$SRC/mobileactivation_bridge.m"
  codesign --force --sign - --timestamp=none "$OUT/x1e-absentd"
else
  SDK="${MACOS_SDK:-$PROJECT/xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk}"
  CLANG="${CLANG:-/usr/lib/llvm-21/bin/clang}"
  [ -d "$SDK" ] || { echo "missing macOS SDK: $SDK" >&2; exit 1; }
  [ -x "$CLANG" ] || { echo "missing clang: $CLANG" >&2; exit 1; }
  COMMON=(-target arm64e-apple-macos15.0 -isysroot "$SDK"
          -Os -Wall -Wextra -Werror -fblocks -isystem "$SDK/usr/include")
  "$CLANG" "${COMMON[@]}" -c "$SRC/absentd.c" -o "$OUT/absentd.o"
  "$CLANG" "${COMMON[@]}" -fobjc-arc -fobjc-runtime=macosx-15.0     -I "$SDK/System/Library/Frameworks/Foundation.framework/Headers"     -c "$SRC/mobileactivation_bridge.m" -o "$OUT/mobileactivation_bridge.o"
  python3 "$SRC/link-arm64e-linux.py"     --out "$OUT/x1e-absentd"     --work "$OUT/link-stubs"     "$OUT/absentd.o" "$OUT/mobileactivation_bridge.o"
  python3 "$ROOT/tools/macos/sign-macho-linux.py" "$OUT/x1e-absentd"     --identifier com.x1e.MobileActivationBridge
fi
file "$OUT/x1e-absentd"
