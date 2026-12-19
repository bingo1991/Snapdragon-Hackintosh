#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the Hexagon payload on Linux or the host components on an arm64 Mac.
set -euo pipefail
cd "$(dirname "$0")"
out="$PWD/../../build/cdsp-npu"
mkdir -p "$out"
case "$(uname -s)" in
  Linux)
    clang --target=hexagon -mv73 -mhvx -mhvx-length=128b -O2 -fPIC -shared -nostdlib -fuse-ld=lld \
      -Wl,--hash-style=sysv -T hexagon_skel.lds -o "$out/libx1e_npu_skel.so" npu_skel.c
    ;;
  Darwin)
    clang -arch arm64 -O2 -dynamiclib libcdsprpc.c ../stage1-kc/native-display/X1EFastRpcCore.c \
      -framework CoreFoundation -framework IOKit -install_name /usr/local/lib/libcdsprpc.dylib \
      -o "$out/libcdsprpc.dylib"
    clang -arch arm64 -O2 npud/x1e_npud.c "$out/libcdsprpc.dylib" -o "$out/x1e-npud"
    clang++ -arch arm64 -std=c++17 -O2 -DACCELERATE_NEW_LAPACK -fobjc-arc ane_system/x1e_aned.mm \
      -framework Foundation -framework IOSurface -framework IOKit -framework CoreFoundation \
      -framework Accelerate -o "$out/x1e-aned"
    ;;
  *) echo 'Use Linux for Hexagon or macOS for arm64.' >&2; exit 1 ;;
esac
