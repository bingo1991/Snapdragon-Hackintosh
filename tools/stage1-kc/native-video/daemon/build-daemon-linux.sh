#!/usr/bin/env bash
# Build the arm64 x1e-vt-encoderd daemon on Linux without an Apple host.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../../.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
SDK="${X1E_MACOS_SDK:-$PROJECT/xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk}"
LLVM_BIN="${LLVM_BIN:-/usr/lib/llvm-21/bin}"
CLANGXX="${CLANGXX:-$LLVM_BIN/clang++}"
LD64_LLD="${LD64_LLD:-$LLVM_BIN/ld64.lld}"
OUT_DIR="$ROOT/build/stage5-video"
OUT="$OUT_DIR/x1e-vt-encoderd"
OBJ="$(mktemp /tmp/x1e-vt-encoderd.XXXXXX.o)"
TMP="$(mktemp /tmp/x1e-vt-encoderd.XXXXXX.bin)"
trap 'rm -f "$OBJ" "$TMP"' EXIT

for path in "$SDK" "$CLANGXX" "$LD64_LLD" "$HERE/x1e_vt_encoderd.mm"; do
    [ -e "$path" ] || { echo "missing build input: $path" >&2; exit 1; }
done
mkdir -p "$OUT_DIR"

"$CLANGXX" --target=arm64-apple-macos15.0 -isysroot "$SDK" -O2 -std=c++17 \
    -fobjc-arc -Wno-deprecated-declarations -I "$HERE" \
    -c "$HERE/x1e_vt_encoderd.mm" -o "$OBJ"
"$LD64_LLD" -arch arm64 -platform_version macos 15.0 26.1 -syslibroot "$SDK" \
    -pie -adhoc_codesign -o "$TMP" \
    -framework Foundation -framework CoreFoundation -framework IOKit \
    -framework CoreMedia -framework CoreVideo -framework VideoToolbox \
    -lobjc -lc++ -lSystem "$OBJ"
python3 "$ROOT/tools/macos/sign-macho-linux.py" \
    --identifier com.x1e.vt-encoderd "$TMP"
python3 "$ROOT/tools/macos/sign-macho-linux.py" --verify-only "$TMP"
chmod 0755 "$TMP"
install -m 0755 "$TMP" "$OUT"
file "$OUT"
sha256sum "$OUT"
