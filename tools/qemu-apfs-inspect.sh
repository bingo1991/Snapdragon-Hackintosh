#!/usr/bin/env bash
# Read selected files from an offline APFS container with the installed 7.2
# qcom-x1e kernel and linux-apfs-rw, without mounting it on the host.
#
# Usage:
#   tools/qemu-apfs-inspect.sh --image deps/work/main-cryptex.apfs \
#     --path /private/var/db/com.apple.xpc.launchd/disabled.plist \
#     --path /Library/Preferences/com.apple.powerlogd.plist
#
# Files are printed as base64 between markers so binary plists can be decoded
# on the host without a writable shared filesystem.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
IMAGE=""
APFS_KO="$PROJECT/deps/work/apfs-7.2-build/apfs.ko"
KERNEL="${X1E_QEMU_KERNEL:-$PROJECT/deps/work/Image-7.2.0-18-qcom-x1e}"
VOLUME=1
NO_CONTENT=0
PATHS=()
LIST_PATHS=()
STAT_LIST_PATHS=()

while [ $# -gt 0 ]; do
  case "$1" in
    --image) IMAGE="$2"; shift 2 ;;
    --path) PATHS+=("$2"); shift 2 ;;
    --list) LIST_PATHS+=("$2"); shift 2 ;;
    --list-stat) STAT_LIST_PATHS+=("$2"); shift 2 ;;
    --apfs-module) APFS_KO="$2"; shift 2 ;;
    --kernel) KERNEL="$2"; shift 2 ;;
    --volume) VOLUME="$2"; shift 2 ;;
    --stat) NO_CONTENT=1; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

[ -n "$IMAGE" ] && [ -e "$IMAGE" ] || { echo "missing readable --image" >&2; exit 1; }
[ -f "$APFS_KO" ] || { echo "missing APFS module: $APFS_KO" >&2; exit 1; }
[ -f "$KERNEL" ] || { echo "missing kernel image: $KERNEL" >&2; exit 1; }
case "$VOLUME" in ''|*[!0-9]*) echo "--volume must be a non-negative APFS volume index" >&2; exit 1 ;; esac
[ "${#PATHS[@]}" -gt 0 ] || [ "${#LIST_PATHS[@]}" -gt 0 ] ||
  [ "${#STAT_LIST_PATHS[@]}" -gt 0 ] ||
  { echo "give at least one --path, --list or --list-stat" >&2; exit 1; }
command -v qemu-system-aarch64 >/dev/null || { echo "qemu-system-aarch64 not installed" >&2; exit 1; }
command -v busybox >/dev/null || { echo "busybox not installed" >&2; exit 1; }

TMP="$(mktemp -d /tmp/x1e-apfs-inspect.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/initramfs/bin" "$TMP/initramfs/paths" "$TMP/initramfs/lists"
cp -f "$APFS_KO" "$TMP/initramfs/apfs.ko"
cp -f "$(command -v busybox)" "$TMP/initramfs/bin/busybox"
printf '%s\n' "${PATHS[@]}" > "$TMP/initramfs/paths/list"
printf '%s\n' "${LIST_PATHS[@]}" > "$TMP/initramfs/lists/list"
printf '%s\n' "${STAT_LIST_PATHS[@]}" > "$TMP/initramfs/lists/stat-list"
printf '%s\n' "$VOLUME" > "$TMP/initramfs/volume"
printf '%s\n' "$NO_CONTENT" > "$TMP/initramfs/no-content"

cat > "$TMP/initramfs/init" <<'INIT'
#!/bin/busybox sh
/bin/busybox --install -s /bin

mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
sleep 1

mkdir -p /apfs
insmod /apfs.ko || { echo "X1E_APFS_INSPECT: insmod failed"; poweroff -f; }
volume=$(cat /volume)
mount -t apfs -o "ro,vol=$volume" /dev/vda /apfs ||
  { echo "X1E_APFS_INSPECT: mount failed"; poweroff -f; }

echo "X1E_APFS_INSPECT: top-level"
ls -la /apfs | sed 's/^/X1E_APFS_INSPECT: /'
echo "X1E_APFS_INSPECT: launchd"
ls -la /apfs/private/var/db/com.apple.xpc.launchd 2>&1 |
  sed 's/^/X1E_APFS_INSPECT: /'
echo "X1E_APFS_INSPECT: preferences"
ls -la /apfs/Library/Preferences 2>&1 | sed 's/^/X1E_APFS_INSPECT: /'
echo "X1E_APFS_INSPECT: managed"
ls -la "/apfs/Library/Managed Preferences" 2>&1 | sed 's/^/X1E_APFS_INSPECT: /'

while IFS= read -r path; do
  [ -n "$path" ] || continue
  echo "X1E_APFS_INSPECT: list $path"
  ls -la "/apfs$path" 2>&1 | sed 's/^/X1E_APFS_INSPECT: /'
done < /lists/list

while IFS= read -r path; do
  [ -n "$path" ] || continue
  echo "X1E_APFS_INSPECT: stat-list $path"
  for item in "/apfs$path"/* "/apfs$path"/.[!.]*; do
    [ -f "$item" ] || continue
    stat -c 'X1E_APFS_INSPECT: mtime %y size=%s %n' "$item" 2>&1
  done
done < /lists/stat-list

while IFS= read -r path; do
  [ -n "$path" ] || continue
  echo "X1E_APFS_INSPECT: path $path"
  if [ ! -e "/apfs$path" ]; then
    echo "X1E_APFS_INSPECT: missing $path"
    continue
  fi
  echo "X1E_APFS_INSPECT: xattr-begin $path"
  getfattr -h -d "/apfs$path" 2>&1 | sed 's/^/X1E_APFS_INSPECT: xattr /'
  echo "X1E_APFS_INSPECT: xattr-end $path"
  if [ -d "/apfs$path" ]; then
    echo "X1E_APFS_INSPECT: directory $path"
    continue
  fi
  size=$(stat -c '%s' "/apfs$path")
  mtime=$(stat -c '%y' "/apfs$path")
  sha=$(sha256sum "/apfs$path" | cut -d' ' -f1)
  echo "X1E_APFS_INSPECT: file $path size=$size mtime=$mtime sha256=$sha"
  if [ "$(cat /no-content)" = 1 ]; then
    continue
  fi
  echo "X1E_APFS_INSPECT: base64-begin $path"
  base64 "/apfs$path" | sed 's/^/X1E_APFS_INSPECT: b64 /'
  echo "X1E_APFS_INSPECT: base64-end $path"
done < /paths/list

umount /apfs
echo "X1E_APFS_INSPECT: DONE"
poweroff -f
INIT
chmod 755 "$TMP/initramfs/init"

(
  cd "$TMP/initramfs"
  find . -print0 | cpio --null -o --format=newc 2>/dev/null | gzip -9
) > "$TMP/initramfs.cpio.gz"

LOG="$TMP/qemu.log"
set +e
timeout 180 qemu-system-aarch64 \
  -M virt,gic-version=3 -cpu max -m 1536 \
  -display none -serial "file:$LOG" -monitor none -no-reboot \
  -kernel "$KERNEL" -initrd "$TMP/initramfs.cpio.gz" \
  -append "console=ttyAMA0 rdinit=/init panic=-1" \
  -drive "if=virtio,format=raw,file=$IMAGE,cache=none,readonly=on" \
  </dev/null >>"$LOG" 2>&1
rc=$?
set -e

grep 'X1E_APFS_INSPECT:' "$LOG" || true
if [ "$rc" != 0 ] || ! grep -q 'X1E_APFS_INSPECT: DONE' "$LOG"; then
  echo "X1E_APFS_INSPECT: QEMU failed (rc=$rc)" >&2
  tail -100 "$LOG" >&2
  exit 1
fi
