#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build the Hexagon payload and arm64 target tools without an Apple Silicon Mac.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
project="$(cd "$root/.." && pwd)"
out="$root/build/cdsp-npu"
mkdir -p "$out"

build_arm64_linux() {
  local sdk="${MACOS_SDK:-$project/xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk}"
  local llvm_bin="${LLVM_BIN:-/usr/lib/llvm-21/bin}"
  local cc="${CLANG:-$llvm_bin/clang}"
  local cxx="${CLANGXX:-$llvm_bin/clang++}"
  local signer="$root/tools/macos/sign-macho-linux.py"
  local target=(-target arm64-apple-macos15.0 -isysroot "$sdk" -fuse-ld=lld -O2)

  for path in "$sdk" "$cc" "$cxx" "$llvm_bin/ld64.lld" "$signer"; do
    [ -e "$path" ] || { echo "missing arm64 Linux build input: $path" >&2; exit 1; }
  done
  export PATH="$llvm_bin:$PATH"
  cd "$here"

  "$cc" "${target[@]}" -dynamiclib \
    libcdsprpc.c ../stage1-kc/native-display/X1EFastRpcCore.c \
    -framework CoreFoundation -framework IOKit \
    -install_name /usr/local/lib/libcdsprpc.dylib \
    -o "$out/libcdsprpc.dylib"
  "$cc" "${target[@]}" npud/x1e_npud.c "$out/libcdsprpc.dylib" \
    -o "$out/x1e-npud"
  "$cc" "${target[@]}" ane_bridge/x1e_ane_stat.c \
    -o "$out/x1e-ane-stat"
  "$cxx" "${target[@]}" -std=c++17 -DACCELERATE_NEW_LAPACK -fobjc-arc \
    -Wno-deprecated-declarations ane_system/x1e_aned.mm \
    -framework Foundation -framework IOSurface -framework IOKit \
    -framework CoreFoundation -framework Accelerate \
    -o "$out/x1e-aned"

  python3 "$signer" --identifier org.x1e.libcdsprpc "$out/libcdsprpc.dylib"
  python3 "$signer" --identifier org.x1e.npud "$out/x1e-npud"
  python3 "$signer" --identifier org.x1e.ane-stat "$out/x1e-ane-stat"
  python3 "$signer" --identifier org.x1e.aned "$out/x1e-aned"
  for file in libcdsprpc.dylib x1e-npud x1e-ane-stat x1e-aned; do
    file "$out/$file"
  done
  # x1e-aned additionally needs com.apple.ane.iokit-user-access. The target
  # installer re-signs it in place with ane_system/x1e-aned.entitlements.
}

case "$(uname -s)" in
  Linux)
    hex_clang="${HEXAGON_CLANG:-}"
    if [ -z "$hex_clang" ]; then
      for candidate in \
        "$project/deps/llvm-23.1.9-local/usr/lib/llvm-23/bin/clang" \
        "$project/deps/llvm-23.1.7-local/usr/lib/llvm-23/bin/clang" \
        "$project/deps/llvm-23.1.7/bin/clang"
      do
        if [ -x "$candidate" ]; then
          hex_clang="$candidate"
          break
        fi
      done
    fi
    [ -n "$hex_clang" ] && [ -x "$hex_clang" ] || {
      echo 'Hexagon requires Clang/LLD 23.1.7 or newer; set HEXAGON_CLANG.' >&2
      exit 1
    }

    hex_prefix="$(cd "$(dirname "$hex_clang")/.." && pwd)"
    local_lib="$hex_prefix/lib"
    local_bin="$hex_prefix/bin"
    export LD_LIBRARY_PATH="$local_lib:$hex_prefix/../aarch64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export PATH="$local_bin:$PATH"
    hex_version="$("$hex_clang" -dumpversion)"
    hex_major="${hex_version%%.*}"
    if [ "$hex_major" -lt 23 ]; then
      echo "Clang $hex_version can miscompile Hexagon HVX tails; need Clang/LLD 23.1.7 or newer." >&2
      exit 1
    fi
    resource="$("$hex_clang" -print-resource-dir)"
    [ -f "$resource/include/stdint.h" ] || {
      echo "missing Clang resource headers: $resource/include" >&2
      exit 1
    }

    cd "$here"
    "$hex_clang" --target=hexagon -mv73 -mhvx -mhvx-length=128b -O2 \
      -fPIC -shared -ffreestanding -nostdinc -isystem "$resource/include" \
      -nostdlib -fuse-ld=lld -Wl,--hash-style=sysv -T hexagon_skel.lds \
      -o "$out/libx1e_npu_skel.so" npu_skel.c
    file "$out/libx1e_npu_skel.so"
    build_arm64_linux
    ;;
  Darwin)
    cd "$here"
    clang -arch arm64 -O2 -dynamiclib libcdsprpc.c ../stage1-kc/native-display/X1EFastRpcCore.c \
      -framework CoreFoundation -framework IOKit -install_name /usr/local/lib/libcdsprpc.dylib \
      -o "$out/libcdsprpc.dylib"
    clang -arch arm64 -O2 npud/x1e_npud.c "$out/libcdsprpc.dylib" -o "$out/x1e-npud"
    clang++ -arch arm64 -std=c++17 -O2 -DACCELERATE_NEW_LAPACK -fobjc-arc ane_system/x1e_aned.mm \
      -framework Foundation -framework IOSurface -framework IOKit -framework CoreFoundation \
      -framework Accelerate -o "$out/x1e-aned"
    clang -arch arm64 -O2 ane_bridge/x1e_ane_stat.c -o "$out/x1e-ane-stat"
    xcrun swiftc -swift-version 5 -O -target arm64-apple-macos13.0 tests/live-text.swift -o "$out/live-text"
    for file in libcdsprpc.dylib x1e-npud x1e-ane-stat live-text; do
      codesign --force --sign - "$out/$file"
      codesign --verify --strict "$out/$file"
    done
    codesign --force --sign - --entitlements ane_system/x1e-aned.entitlements "$out/x1e-aned"
    codesign --verify --strict "$out/x1e-aned"
    ;;
  *) echo 'Use Linux or macOS.' >&2; exit 1 ;;
esac
