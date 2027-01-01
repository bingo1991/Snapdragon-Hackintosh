#!/usr/bin/env bash
# Install the verified WCN7850 BlueTool replacement and its boot-time launchd
# setup into an offline macOS Data volume. Does not modify the ESP or boot args.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
IMAGE=""
while [ "$#" -gt 0 ]; do
  case "$1" in
    --image) IMAGE="${2:-}"; shift 2 ;;
    *) echo "usage: $0 --image /dev/nvme0n1p19" >&2; exit 2 ;;
  esac
done
[ -n "$IMAGE" ] || { echo "missing --image" >&2; exit 2; }
[ "$(id -u)" = 0 ] || { echo "run as root: sudo $0 --image $IMAGE" >&2; exit 1; }
[ -b "$IMAGE" ] || { echo "not a block device: $IMAGE" >&2; exit 1; }
[ -e "$ROOT/../deps/work/apfs-7.2-build/apfs.ko" ] ||
  { echo "missing linux-apfs-rw module" >&2; exit 1; }

bash "$ROOT/tools/stage5-bt/build-bluetool-macos.sh"

python3 "$ROOT/tools/qemu-apfs-install-files.py" \
  --image "$IMAGE" \
  --move-optional "/Library/LaunchDaemons/org.x1e.bluetool.plist=/Library/LaunchDaemons/org.x1e.bluetool.plist.disabled-20270101" \
  --move-optional "/usr/local/etc/x1e-bluetool.plist=/usr/local/etc/x1e-bluetool.plist.disabled-20270101" \
  --file "$ROOT/build/stage5-bt/x1e-bluetool=/usr/local/libexec/x1e-bluetool:0755" \
  --file "$ROOT/tools/stage5-bt/org.x1e.bluetool.plist=/usr/local/libexec/org.x1e.bluetool.plist:0644" \
  --file "$ROOT/tools/stage5-bt/x1e-bluetooth-boot.sh=/usr/local/libexec/x1e-bluetooth-boot.sh:0755" \
  --file "$ROOT/tools/stage5-bt/org.x1e.bluetooth-boot.plist=/Library/LaunchDaemons/org.x1e.bluetooth-boot.plist:0644" \
  --file "$ROOT/tools/stage5-bt/com.apple.MobileBluetooth.debug.plist=/Library/Preferences/com.apple.MobileBluetooth.debug.plist:0644"

python3 "$ROOT/tools/apfs-repair-cloneinfo.py" "$IMAGE" --repair
python3 "$ROOT/tools/apfs-repair-cloneinfo.py" "$IMAGE"
