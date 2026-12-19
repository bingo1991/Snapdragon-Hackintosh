#!/usr/bin/env bash
# Cross-build the CoreAudio HAL bundle directly on the ASUS Ubuntu host.
#
# The local lld cannot link arm64e authenticated relocations, so this produces an
# arm64 MH_BUNDLE (ad-hoc signed by lld). If coreaudiod requires an arm64e slice
# on the target, the next Linux-side step is to link that slice with cctools and
# link-only system stubs, as link-bundle-linux.py already does for the GPU
# plugin. The plug-in resolves CoreAudio/CoreFoundation/IOKit symbols from the
# host process via -undefined dynamic_lookup.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../../.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
DVM="${DVM_DIR:-$PROJECT/xnulinux-dvm}"
SDK="${MACOS_SDK:-$DVM/toolchains/sdks/MacOSX26.1.sdk}"
LLVM_BIN="${LLVM_BIN:-/usr/lib/llvm-21/bin}"
CLANG="${CLANG:-$LLVM_BIN/clang}"
LLD="${LD64_LLD:-$LLVM_BIN/ld64.lld}"
OUT="$ROOT/build/stage5-audio"
DRIVER="$OUT/X1EAudio.driver"

[ -f "$SDK/usr/lib/libSystem.tbd" ] || { echo "missing macOS SDK: $SDK" >&2; exit 1; }
[ -x "$CLANG" ] || { echo "missing clang: $CLANG" >&2; exit 1; }
[ -x "$LLD" ] || { echo "missing ld64.lld: $LLD" >&2; exit 1; }

mkdir -p "$DRIVER/Contents/MacOS"
"$CLANG" --target=arm64-apple-macos15.0 -isysroot "$SDK" -O2 -Wall -Wextra -Werror \
  -c "$ROOT/tools/stage1-kc/native-audio/hal/X1EAudioPlugIn.c" \
  -o "$OUT/X1EAudioPlugIn.arm64.o"
"$LLD" -arch arm64 -platform_version macos 15.0 26.1 -bundle -undefined dynamic_lookup \
  -o "$DRIVER/Contents/MacOS/X1EAudio" "$OUT/X1EAudioPlugIn.arm64.o"
cp -f "$ROOT/tools/stage1-kc/native-audio/hal/Info.plist" "$DRIVER/Contents/Info.plist"
chmod 0755 "$DRIVER/Contents/MacOS/X1EAudio"

file "$DRIVER/Contents/MacOS/X1EAudio"
"$LLVM_BIN/llvm-objdump" --macho --private-headers "$DRIVER/Contents/MacOS/X1EAudio" |
  grep -E "MH_BUNDLE|LC_BUILD_VERSION|LC_CODE_SIGNATURE" | head -n 8
echo "Built: $DRIVER"
