#!/usr/bin/env bash
# Install a GPU plugin bundle into the Data volume of an offline APFS container
# image without rebooting the host.  It boots the installed 7.2 qcom-x1e kernel
# in QEMU with a minimal initramfs and the linux-apfs-rw module built for 7.2.
#
# Usage:
#   tools/qemu-apfs-gpu-install.sh \
#     --image deps/work/main-cryptex.apfs \
#     --bundle deps/gpu/XnuCpuMetal.bundle \
#     --apfs-module deps/work/apfs-7.2-build/apfs.ko
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
IMAGE=""
BUNDLE=""
APFS_KO="${PROJECT}/deps/work/apfs-7.2-build/apfs.ko"
KERNEL="${X1E_QEMU_KERNEL:-$PROJECT/deps/work/Image-7.2.0-18-qcom-x1e}"

while [ $# -gt 0 ]; do
  case "$1" in
    --image) IMAGE="$2"; shift 2 ;;
    --bundle) BUNDLE="$2"; shift 2 ;;
    --apfs-module) APFS_KO="$2"; shift 2 ;;
    --kernel) KERNEL="$2"; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

[ -n "$IMAGE" ] && [ -e "$IMAGE" ] || { echo "missing --image" >&2; exit 1; }
[ -n "$BUNDLE" ] && [ -d "$BUNDLE" ] || { echo "missing --bundle directory" >&2; exit 1; }
[ -s "$BUNDLE/Contents/_CodeSignature/CodeResources" ] || {
  echo "refusing to install bundle without Contents/_CodeSignature/CodeResources: $BUNDLE" >&2
  exit 1
}
[ -n "$APFS_KO" ] && [ -f "$APFS_KO" ] || { echo "missing --apfs-module" >&2; exit 1; }
[ -f "$KERNEL" ] || { echo "missing kernel image: $KERNEL" >&2; exit 1; }
command -v qemu-system-aarch64 >/dev/null || { echo "qemu-system-aarch64 not installed" >&2; exit 1; }
command -v busybox >/dev/null || { echo "busybox not installed" >&2; exit 1; }
command -v mkfs.ext4 >/dev/null || { echo "mkfs.ext4 not installed" >&2; exit 1; }
BUNDLE_NAME="$(basename "$BUNDLE")"
case "$BUNDLE_NAME" in
  ''|'.'|'..'|*/*) echo "invalid bundle name: $BUNDLE_NAME" >&2; exit 1 ;;
esac
if [ -b "$IMAGE" ]; then
  IMAGE_FSTYPE="$(blkid -o value -s TYPE "$IMAGE" 2>/dev/null || true)"
  # blkid installations often lack APFS detection even though the container is
  # valid.  Fall back to the on-disk NXSB signature at offset 0x20.
  IMAGE_MAGIC="$(od -An -tx1 -j 32 -N 4 "$IMAGE" 2>/dev/null | tr -d ' \n')"
  if [ "$IMAGE_FSTYPE" != "apfs" ] && [ "$IMAGE_MAGIC" != "4e585342" ]; then
    echo "refusing to write: $IMAGE has neither blkid type 'apfs' nor an APFS NXSB header" >&2
    exit 1
  fi
fi
if findmnt -rn -S "$IMAGE" -o TARGET | grep -q .; then
  echo "refusing to write: $IMAGE is mounted" >&2
  exit 1
fi
echo "target image: $IMAGE"
if [ -b "$IMAGE" ]; then
  echo "target block: $IMAGE UUID=$(blkid -o value -s UUID "$IMAGE" 2>/dev/null || echo unknown)"
else
  ls -lh "$IMAGE"
fi

TMP="$(mktemp -d /tmp/x1e-gpu-apfs.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

KERNEL_RAW="$KERNEL"
if file -b "$KERNEL" | grep -q 'PE32'; then
  EXTRACT_VMLINUX="/usr/src/linux-headers-7.2.0-18-qcom-x1e/scripts/extract-vmlinux"
  [ -x "$EXTRACT_VMLINUX" ] || { echo "missing $EXTRACT_VMLINUX" >&2; exit 1; }
  KERNEL_RAW="$TMP/Image"
  "$EXTRACT_VMLINUX" "$KERNEL" > "$KERNEL_RAW"
fi

mkdir -p "$TMP/payload" "$TMP/initramfs/bin"
cp -a "$BUNDLE" "$TMP/payload/"
printf '%s\n' "$BUNDLE_NAME" > "$TMP/initramfs/bundle-name"
cp -f "$APFS_KO" "$TMP/initramfs/apfs.ko"
cp -f "$(command -v busybox)" "$TMP/initramfs/bin/busybox"

cat > "$TMP/initramfs/init" <<'INIT'
#!/bin/busybox sh
/bin/busybox --install -s /bin

mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
sleep 2

echo "X1E_GPU_INSTALL: block devices"
ls -l /dev/vd* 2>/dev/null || true
mkdir -p /payload /apfs

if ! mount -t ext4 /dev/vda /payload; then
  echo "X1E_GPU_INSTALL: cannot mount payload disk /dev/vda" >&2
  poweroff -f
fi

insmod /apfs.ko || { echo "X1E_GPU_INSTALL: insmod apfs.ko failed" >&2; poweroff -f; }
if ! mount -t apfs -o readwrite,vol=1 /dev/vdb /apfs; then
  echo "X1E_GPU_INSTALL: cannot mount APFS Data volume" >&2
  poweroff -f
fi

DEST=/apfs/Library/GPUBundles
mkdir -p "$DEST"
bundle=$(cat /bundle-name)
rm -rf "$DEST/$bundle"
cp -a "/payload/$bundle" "$DEST/"
chown -R 0:0 "$DEST/$bundle"
chmod -R go-w,a+rX "$DEST/$bundle"
if [ "$bundle" = "NativeAdrenoMetalV2.bundle" ]; then
  : > "$DEST/NativeAdrenoMetal.publish"
  chown 0:0 "$DEST/NativeAdrenoMetal.publish"
  chmod 0644 "$DEST/NativeAdrenoMetal.publish"
fi
sync

echo "X1E_GPU_INSTALL: installed:"
ls -ld "$DEST" "$DEST/$bundle"
ls -lh "$DEST/$bundle/Contents/MacOS/"
umount /apfs
sync
echo "X1E_GPU_INSTALL: PATCH_DONE"
poweroff -f
INIT
chmod 755 "$TMP/initramfs/init"

# Payload disk: static ext4 image, mounted read-only by the guest.
truncate -s 768M "$TMP/payload.ext4"
mkfs.ext4 -q -F -L GPUPAY -E root_owner=0:0 -d "$TMP/payload" "$TMP/payload.ext4"

(
  cd "$TMP/initramfs"
  find . -print0 | cpio --null -o --format=newc 2>/dev/null | gzip -9
) > "$TMP/initramfs.cpio.gz"

LOG="$TMP/qemu.log"
set +e
timeout 600 qemu-system-aarch64 \
  -M virt,gic-version=3 -cpu max -m 2048 \
  -display none -serial "file:$LOG" -monitor none -no-reboot \
  -kernel "$KERNEL_RAW" -initrd "$TMP/initramfs.cpio.gz" \
  -append "console=ttyAMA0 earlycon=pl011,0x09000000 rdinit=/init panic=-1" \
  -drive "if=virtio,format=raw,file=$TMP/payload.ext4,cache=writeback,readonly=on" \
  -drive "if=virtio,format=raw,file=$IMAGE,cache=writeback" \
  </dev/null >> "$LOG" 2>&1
rc=$?
set -e
tail -120 "$LOG"
sync
if [ "$rc" != 0 ] || ! grep -q 'X1E_GPU_INSTALL: PATCH_DONE' "$LOG"; then
  echo "ERROR: offline APFS install failed (qemu rc=$rc)" >&2
  exit 1
fi
echo "OFFLINE_APFS_GPU_INSTALL=OK"
