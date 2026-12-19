#!/usr/bin/env bash
# Seed the macOS Data volume with the two settings PerfPowerServices expects.
# Without SMCMonitorCadence=0, PerfPowerServices can spend an entire core in
# its SMC monitoring loop on an X1E machine that has no real SMC.
#
# Run as root against an unmounted raw APFS partition or container image:
#   sudo tools/qemu-apfs-seed-perfpower.sh --image /dev/nvme0n1p19
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
APFS_KO="$PROJECT/deps/work/apfs-7.2-build/apfs.ko"
KERNEL="${X1E_QEMU_KERNEL:-$PROJECT/deps/work/Image-7.2.0-18-qcom-x1e}"
IMAGE=""
PREF_PLIST="$ROOT/tools/macos/com.apple.powerlogd.plist"

while [ $# -gt 0 ]; do
  case "$1" in
    --image) IMAGE="$2"; shift 2 ;;
    --apfs-module) APFS_KO="$2"; shift 2 ;;
    --kernel) KERNEL="$2"; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

[ -n "$IMAGE" ] && [ -e "$IMAGE" ] || { echo "missing --image" >&2; exit 1; }
[ -f "$APFS_KO" ] || { echo "missing APFS module: $APFS_KO" >&2; exit 1; }
[ -f "$KERNEL" ] || { echo "missing kernel image: $KERNEL" >&2; exit 1; }
[ -f "$PREF_PLIST" ] || { echo "missing preference template: $PREF_PLIST" >&2; exit 1; }
command -v qemu-system-aarch64 >/dev/null || { echo "qemu-system-aarch64 not installed" >&2; exit 1; }
command -v busybox >/dev/null || { echo "busybox not installed" >&2; exit 1; }

if [ -b "$IMAGE" ] && [ "$(blkid -o value -s TYPE "$IMAGE" 2>/dev/null || true)" != "apfs" ]; then
  echo "refusing to write: $IMAGE is not an APFS block device" >&2
  exit 1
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

TMP="$(mktemp -d /tmp/x1e-seed-perfpower.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

# Read the current preference so an existing PowerLog database's identity and
# bookkeeping keys are preserved; only SMCMonitorCadence is changed.
INSPECT_LOG="$TMP/inspect.log"
"$ROOT/tools/qemu-apfs-inspect.sh" \
  --image "$IMAGE" \
  --apfs-module "$APFS_KO" \
  --kernel "$KERNEL" \
  --path /Library/Preferences/com.apple.powerlogd.plist > "$INSPECT_LOG" 2>&1

PREF_REL=/Library/Preferences/com.apple.powerlogd.plist
if tr -d '\r' < "$INSPECT_LOG" | grep -q "X1E_APFS_INSPECT: missing $PREF_REL$"; then
  cp -f "$PREF_PLIST" "$TMP/com.apple.powerlogd.plist"
  echo "existing preference: absent; creating from template"
else
  if ! tr -d '\r' < "$INSPECT_LOG" | grep -q "X1E_APFS_INSPECT: file $PREF_REL size="; then
    cat "$INSPECT_LOG" >&2
    echo "cannot determine existing preference state" >&2
    exit 1
  fi
  awk '/X1E_APFS_INSPECT: base64-begin/{f=1;next}/X1E_APFS_INSPECT: base64-end/{f=0}f' "$INSPECT_LOG" |
    tr -d '\r' | sed 's/^X1E_APFS_INSPECT: b64 //' | base64 -d > "$TMP/existing.plist"
  # Binary plist merging needs a plist parser; preserve every existing key.
  python3 - "$TMP/existing.plist" "$TMP/com.apple.powerlogd.plist" <<'PY'
import plistlib
import sys

src, dst = sys.argv[1:]
with open(src, "rb") as f:
    data = plistlib.load(f)
if not isinstance(data, dict):
    raise SystemExit("existing PowerLog preference is not a dictionary")
old = data.get("SMCMonitorCadence", "unset")
data["SMCMonitorCadence"] = 0
with open(dst, "wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_BINARY, sort_keys=True)
print(f"existing preference: SMCMonitorCadence {old!r} -> 0; preserved {len(data) - 1} keys")
PY
fi

mkdir -p "$TMP/initramfs/bin" "$TMP/initramfs/payload"
cp -f "$APFS_KO" "$TMP/initramfs/apfs.ko"
cp -f "$(command -v busybox)" "$TMP/initramfs/bin/busybox"
cp -f "$TMP/com.apple.powerlogd.plist" "$TMP/initramfs/payload/com.apple.powerlogd.plist"
EXPECTED_SHA256="$(sha256sum "$TMP/com.apple.powerlogd.plist" | cut -d' ' -f1)"

cat > "$TMP/initramfs/init" <<'INIT'
#!/bin/busybox sh
/bin/busybox --install -s /bin

mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
sleep 1

mkdir -p /payload /apfs
if ! mount -t ext4 /dev/vda /payload; then
  echo "X1E_PERFPOWER_SEED: cannot mount payload disk"
  poweroff -f
fi
insmod /apfs.ko || { echo "X1E_PERFPOWER_SEED: insmod failed"; poweroff -f; }

if ! mount -t apfs -o readwrite,vol=1 /dev/vdb /apfs; then
  echo "X1E_PERFPOWER_SEED: cannot mount APFS Data volume"
  poweroff -f
fi

mkdir -p /apfs/Library/Preferences "/apfs/Library/Managed Preferences/mobile"
chown 0:0 /apfs/Library /apfs/Library/Preferences \
  "/apfs/Library/Managed Preferences" "/apfs/Library/Managed Preferences/mobile"
chmod 755 /apfs/Library /apfs/Library/Preferences \
  "/apfs/Library/Managed Preferences" "/apfs/Library/Managed Preferences/mobile"

PREF=/apfs/Library/Preferences/com.apple.powerlogd.plist
if [ -e "$PREF" ] && [ ! -e "$PREF.before-perfpower-seed" ]; then
  cp -p "$PREF" "$PREF.before-perfpower-seed"
fi
cp -f /payload/com.apple.powerlogd.plist "$PREF"
chown 0:0 "$PREF" "$PREF.before-perfpower-seed" 2>/dev/null || true
chmod 644 "$PREF"

sync
echo "X1E_PERFPOWER_SEED: result"
ls -ld /apfs/Library "/apfs/Library/Preferences" \
  "/apfs/Library/Managed Preferences/mobile" |
  sed 's/^/X1E_PERFPOWER_SEED: /'
ls -l "$PREF" | sed 's/^/X1E_PERFPOWER_SEED: /'
sha256sum "$PREF" | sed 's/^/X1E_PERFPOWER_SEED: sha256 /'

umount /apfs
sync
echo "X1E_PERFPOWER_SEED: PATCH_DONE"
poweroff -f
INIT
chmod 755 "$TMP/initramfs/init"

truncate -s 16M "$TMP/payload.ext4"
mkfs.ext4 -q -F -L PERFPOW -E root_owner=0:0 -d "$TMP/initramfs/payload" "$TMP/payload.ext4"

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
  -drive "if=virtio,format=raw,file=$TMP/payload.ext4,cache=writeback,readonly=on" \
  -drive "if=virtio,format=raw,file=$IMAGE,cache=writeback" \
  </dev/null >>"$LOG" 2>&1
rc=$?
set -e

grep 'X1E_PERFPOWER_SEED:' "$LOG" || true
if [ "$rc" != 0 ] || ! grep -q 'X1E_PERFPOWER_SEED: PATCH_DONE' "$LOG"; then
  echo "X1E_PERFPOWER_SEED: QEMU failed (rc=$rc)" >&2
  tail -120 "$LOG" >&2
  exit 1
fi
ACTUAL_SHA256="$(tr -d '\r' < "$LOG" | sed -n 's#^X1E_PERFPOWER_SEED: sha256 \([0-9a-f]*\) .*#\1#p' | tail -1)"
if [ "$ACTUAL_SHA256" != "$EXPECTED_SHA256" ]; then
  echo "X1E_PERFPOWER_SEED: written plist hash mismatch: expected $EXPECTED_SHA256, got ${ACTUAL_SHA256:-none}" >&2
  exit 1
fi
echo "X1E_PERFPOWER_SEED=OK"
