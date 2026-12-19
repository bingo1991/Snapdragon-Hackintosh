#!/usr/bin/env bash
# Copy one file out of an offline APFS volume through QEMU without mounting it
# on the host.  The guest reads the APFS file and writes it as a raw byte
# stream to a second virtio disk; the host then truncates that file to the
# exact source size.  Intended for read-only analysis of large system files
# such as dyld shared-cache subcaches.
#
# Usage:
#   sudo tools/qemu-apfs-extract.sh \
#     --image /dev/nvme0n1p19 --volume 0 \
#     --path /System/Library/dyld/dyld_shared_cache_arm64e.03 \
#     --out /path/to/dyld_shared_cache_arm64e.03
#
# Pass --tar to archive a guest directory (stored as a tar at --out).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
IMAGE=""
GUEST_PATH=""
OUT=""
VOLUME=1
APFS_KO="$PROJECT/deps/work/apfs-7.2-build/apfs.ko"
KERNEL="${X1E_QEMU_KERNEL:-$PROJECT/deps/work/Image-7.2.0-18-qcom-x1e}"
MAX_BYTES="${X1E_APFS_EXTRACT_BYTES:-2G}"
TAR_MODE=0

while [ $# -gt 0 ]; do
  case "$1" in
    --image) IMAGE="$2"; shift 2 ;;
    --path) GUEST_PATH="$2"; shift 2 ;;
    --out) OUT="$2"; shift 2 ;;
    --volume) VOLUME="$2"; shift 2 ;;
    --apfs-module) APFS_KO="$2"; shift 2 ;;
    --kernel) KERNEL="$2"; shift 2 ;;
    --max-bytes) MAX_BYTES="$2"; shift 2 ;;
    --tar) TAR_MODE=1; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

[ -n "$IMAGE" ] && [ -e "$IMAGE" ] || { echo "missing --image" >&2; exit 1; }
[ -n "$GUEST_PATH" ] && [[ "$GUEST_PATH" == /* ]] || { echo "missing absolute --path" >&2; exit 1; }
[ -n "$OUT" ] || { echo "missing --out" >&2; exit 1; }
[ -f "$APFS_KO" ] || { echo "missing APFS module: $APFS_KO" >&2; exit 1; }
[ -f "$KERNEL" ] || { echo "missing kernel image: $KERNEL" >&2; exit 1; }
command -v qemu-system-aarch64 >/dev/null || { echo "qemu-system-aarch64 not installed" >&2; exit 1; }
command -v busybox >/dev/null || { echo "busybox not installed" >&2; exit 1; }

OUT_DIR="$(dirname "$OUT")"
mkdir -p "$OUT_DIR"
[ ! -e "$OUT" ] || { echo "refusing to overwrite existing output: $OUT" >&2; exit 1; }

TMP="$(mktemp -d /tmp/x1e-apfs-extract.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
truncate -s "$MAX_BYTES" "$OUT"
mkdir -p "$TMP/initramfs/bin"
cp -f "$APFS_KO" "$TMP/initramfs/apfs.ko"
cp -f "$(command -v busybox)" "$TMP/initramfs/bin/busybox"
printf '%s\n' "$GUEST_PATH" > "$TMP/initramfs/source-path"
printf '%s\n' "$VOLUME" > "$TMP/initramfs/volume"
printf '%s\n' "$TAR_MODE" > "$TMP/initramfs/tar-mode"

cat > "$TMP/initramfs/init" <<'INIT'
#!/bin/busybox sh
/bin/busybox --install -s /bin

mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
sleep 1

mkdir -p /apfs
insmod /apfs.ko || { echo "X1E_APFS_EXTRACT: insmod failed"; poweroff -f; }
volume=$(cat /volume)
mount -t apfs -o "ro,vol=$volume" /dev/vda /apfs ||
  { echo "X1E_APFS_EXTRACT: mount failed"; poweroff -f; }

path=$(cat /source-path)
src="/apfs$path"
if [ "$(cat /tar-mode)" = 1 ]; then
  [ -d "$src" ] || { echo "X1E_APFS_EXTRACT: not a directory: $path"; poweroff -f; }
  tar -cf /export.tar -C "$src" . || {
    echo "X1E_APFS_EXTRACT: tar failed for $path"
    poweroff -f
  }
  src=/export.tar
else
  [ -f "$src" ] || { echo "X1E_APFS_EXTRACT: not a file: $path"; poweroff -f; }
fi
size=$(stat -c '%s' "$src")
capacity=$(( $(blockdev --getsize64 /dev/vdb) ))
if [ "$size" -gt "$capacity" ]; then
  echo "X1E_APFS_EXTRACT: output too small: size=$size capacity=$capacity"
  poweroff -f
fi
echo "X1E_APFS_EXTRACT: size=$size -> /dev/vdb"
dd if="$src" of=/dev/vdb bs=1M conv=fsync || {
  echo "X1E_APFS_EXTRACT: dd failed"
  poweroff -f
}
sync
echo "X1E_APFS_EXTRACT: DONE"
poweroff -f
INIT
chmod 755 "$TMP/initramfs/init"

(
  cd "$TMP/initramfs"
  find . -print0 | cpio --null -o --format=newc 2>/dev/null | gzip -9
) > "$TMP/initramfs.cpio.gz"

LOG="$TMP/qemu.log"
set +e
timeout 600 qemu-system-aarch64 \
  -M virt,gic-version=3 -cpu max -m 2048 \
  -display none -serial "file:$LOG" -monitor none -no-reboot \
  -kernel "$KERNEL" -initrd "$TMP/initramfs.cpio.gz" \
  -append "console=ttyAMA0 rdinit=/init panic=-1" \
  -drive "if=virtio,format=raw,file=$IMAGE,cache=none,readonly=on" \
  -drive "if=virtio,format=raw,file=$OUT,cache=writeback" \
  </dev/null >>"$LOG" 2>&1
rc=$?
set -e

size="$(sed -n 's/^X1E_APFS_EXTRACT: size=\([0-9][0-9]*\) .*/\1/p' "$LOG" | tail -1)"
if [ "$rc" != 0 ] || ! grep -q 'X1E_APFS_EXTRACT: DONE' "$LOG" || [ -z "$size" ]; then
  echo "X1E_APFS_EXTRACT: failed (rc=$rc)" >&2
  tail -100 "$LOG" >&2
  exit 1
fi
truncate -s "$size" "$OUT"
sha="$(sha256sum "$OUT" | cut -d' ' -f1)"
echo "X1E_APFS_EXTRACT=OK size=$size sha256=$sha out=$OUT"
