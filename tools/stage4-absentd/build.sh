#!/usr/bin/env bash
# 交叉编译 x1e-absentd（arm64，macOS 15+ ABI），产物 build/stage4-absentd/x1e-absentd；签名在靶机上用 codesign -s - 完成。
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SDK="${MACOS_SDK:-$HOME/Documents/Github/xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk}"
OUT="$ROOT/build/stage4-absentd"
mkdir -p "$OUT"
/usr/bin/clang -target arm64-apple-macos15.0 -isysroot "$SDK" -fuse-ld=lld -Os -Wall -Wextra -Werror -fblocks \
  -framework CoreFoundation -o "$OUT/x1e-absentd" "$ROOT/tools/stage4-absentd/absentd.c"
file "$OUT/x1e-absentd"
