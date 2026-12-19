#!/usr/bin/env bash
# Check an ASUS Vivobook S 15 workspace for the Linux-only build and offline
# deployment workflow. This script is read-only and does not require a Mac.
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
DVM="${DVM_DIR:-}"
if [ -z "$DVM" ]; then
  if [ -d "$PROJECT/xnulinux-dvm/out/k27" ]; then
    DVM="$PROJECT/xnulinux-dvm"
  else
    DVM="$HOME/Documents/Github/xnulinux-dvm"
  fi
fi
LLVM_BIN="${LLVM_BIN:-/usr/lib/llvm-21/bin}"
HOST_ARCH="$(uname -m)"
FAIL=0

ok()   { printf '  OK   %s\n' "$*"; }
warn() { printf '  WARN %s\n' "$*"; }
bad()  { printf '  FAIL %s\n' "$*"; FAIL=1; }
have() { command -v "$1" >/dev/null 2>&1; }
file_is() {
  local file="$1" pattern="$2"
  file -L "$file" 2>/dev/null | grep -q "$pattern"
}

printf '== Host and Linux-only toolchain ==\n'
case "$HOST_ARCH" in
  aarch64) ok "aarch64 ASUS Ubuntu host: native build, offline APFS tools and ESP deployment" ;;
  x86_64)  warn "x86_64 cross-build mode only; run the full build/deploy/validation workflow on the ASUS's aarch64 Ubuntu" ;;
  *)       bad "expected aarch64 or x86_64, got $HOST_ARCH" ;;
esac

for tool in python3 file make patch rsync; do
  have "$tool" && ok "$tool: $(command -v "$tool")" || bad "$tool missing"
done
if [ -x "$LLVM_BIN/clang" ]; then
  ok "LLVM 21 clang: $LLVM_BIN/clang"
else
  bad "clang missing at $LLVM_BIN/clang"
fi
for tool in llvm-ar llvm-nm llvm-objcopy ld64.lld; do
  [ -x "$LLVM_BIN/$tool" ] && ok "$tool" || bad "$tool missing in $LLVM_BIN"
done

if [ "$HOST_ARCH" = aarch64 ]; then
  DARWIN_LD="$DVM/toolchains/linux-aarch64/toolchain/bin/aarch64-apple-darwin-ld"
  GENFW_ARCH='ARM aarch64'
else
  DARWIN_LD="$DVM/toolchains/linux/toolchain/bin/aarch64-apple-darwin-ld"
  GENFW_ARCH='x86-64'
fi
[ -x "$DARWIN_LD" ] && file_is "$DARWIN_LD" 'ARM aarch64' \
  && ok "Darwin ld: $DARWIN_LD" || bad "Darwin ld missing or wrong architecture: $DARWIN_LD"

printf '== DVM, firmware and IPSW inputs ==\n'
for path in \
  "$DVM/out/k27/xnu/Makefile" \
  "$DVM/out/x12377/fakeroot/usr/local/lib/kernel-arm64e/libfirehose_kernel.a" \
  "$DVM/out/kc/kc27.bin" \
  "$DVM/toolchains/sdks/MacOSX26.1.sdk/usr/lib/libSystem.tbd"; do
  [ -e "$path" ] && ok "$path" || bad "missing $path"
done

FWDIR="${X1E_FW_ROOT:-$PROJECT/deps/firmware}"
if [ ! -d "$FWDIR" ]; then
  FWDIR=/lib/firmware
fi
for path in \
  "$FWDIR/qcom/gen70500_gmu.bin" \
  "$FWDIR/qcom/gen70500_sqe.fw" \
  "$FWDIR/qcom/x1e80100/ASUSTeK/vivobook-s15" \
  "$FWDIR/qcom/x1e80100/ASUSTeK/vivobook-s15/qcdxkmsuc8380.mbn" \
  "$FWDIR/ath12k/WCN7850/hw2.0" \
  "$FWDIR/qca"; do
  [ -e "$path" ] && ok "$path" || bad "missing $path"
done

if [ -f "$ROOT/config/machine.env" ]; then
  MACHINE="$(sed -n 's/^X1E_MACHINE=//p' "$ROOT/config/machine.env" | tail -1 | xargs)"
  [ "$MACHINE" = asus-vivobook-s15 ] \
    && ok "config/machine.env selects $MACHINE" \
    || warn "config/machine.env selects ${MACHINE:-an implicit default}, not asus-vivobook-s15"
else
  warn "config/machine.env is not present; copy the example and generate a unique identity"
fi

printf '== Build outputs (informational) ==\n'
for path in \
  "$ROOT/build/efi/UniXNU.efi" \
  "$ROOT/build/efi/DarwinBoot.efi" \
  "$ROOT/build/efi/kc-x1e.macho" \
  "$ROOT/build/efi/kc-x1e.macho.adt" \
  "$ROOT/build/efi/kc-x1e.macho.trustcache" \
  "$ROOT/build/efi/kc-x1e.macho.gpuaddon"; do
  if [ -s "$path" ]; then
    ok "$(basename "$path")"
  else
    warn "not built yet: $path"
  fi
done

EDK2="$ROOT/build/edk2-env"
GENFW="$(find "$EDK2" -path '*/BaseTools/Source/C/bin/GenFw' -type f -print -quit 2>/dev/null || true)"
if [ -n "$GENFW" ] && file_is "$GENFW" "$GENFW_ARCH"; then
  ok "native EDK2 GenFw: $GENFW"
else
  warn "native EDK2 GenFw matching $HOST_ARCH is not built yet"
fi

printf '== Boot media (informational on the ASUS host) ==\n'
if [ -r /boot/efi/EFI/UniXNU/unixnu.toml ]; then
  ok "internal ESP contains EFI/UniXNU"
  if command -v efibootmgr >/dev/null 2>&1; then
    printf '  INFO BootOrder: %s\n' "$(efibootmgr 2>/dev/null | awk '/^BootOrder:/ {print $2}')"
    efibootmgr -v 2>/dev/null | grep -i '\\EFI\\UniXNU\\UniXNU.efi' \
      | sed 's/^/  INFO /' || warn "no UniXNU UEFI entry yet"
  fi
else
  warn "internal ESP is not mounted here or has no EFI/UniXNU (expected on the ASUS Ubuntu working setup after ESP mount)"
fi

echo
if [ "$FAIL" = 0 ]; then
  echo "ASUS_LINUX_ONLY_ENV=OK"
else
  echo "ASUS_LINUX_ONLY_ENV=FAIL"
  exit 1
fi
