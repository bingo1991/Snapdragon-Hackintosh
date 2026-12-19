#!/usr/bin/env bash
# On the ASUS Vivobook (Linux), find the macOS USB disk (the one carrying the iSC partition),
# add (once) a UEFI boot entry pointing at its ESP's \EFI\UniXNU\UniXNU.efi, and arm a one-shot
# BootNext.  BootOrder is never changed; the disk is never written.  The USB must be plugged in.
#
#   sudo tools/usb-bootnext.sh            # create entry if missing, set BootNext
#   sudo tools/usb-bootnext.sh --remove   # remove the entry afterwards
set -euo pipefail

[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
command -v efibootmgr >/dev/null || { echo "install efibootmgr first" >&2; exit 1; }

find_usb_disk() {
  # The iSC partition has PARTLABEL "iSC"; its parent disk is our USB.
  lsblk -nro NAME,PARTLABEL | awk '$2 == "iSC" { print $1; exit }'
}

iSC_DEV="$(find_usb_disk || true)"
if [ -z "$iSC_DEV" ]; then echo "no disk with an iSC partition found - is the USB plugged in?" >&2; exit 1; fi
DISK_NAME="$(lsblk -no PKNAME "/dev/$iSC_DEV" | head -1)"
DISK="/dev/$DISK_NAME"
ESP_PART="$(lsblk -nro NAME,PARTLABEL "$DISK" | awk '$2 == "EFI" { print $1; exit }')"
[ -n "$ESP_PART" ] || { echo "no EFI partition on $DISK" >&2; exit 1; }
ESP_NUM="${ESP_PART#"$DISK_NAME"}"; ESP_NUM="${ESP_NUM#p}"

if [ "${1:-}" = "--remove" ]; then
  for n in $(efibootmgr | awk '/^Boot[0-9A-F]{4}/ && /UniXNU \(USB macOS\)/ { sub(/^Boot/, "", $1); sub(/\*/, "", $1); print $1 }'); do
    efibootmgr -b "$n" -B >/dev/null && echo "removed Boot$n"
  done
  exit 0
fi

# Confirm the ESP really carries our loader (mount read-only on a temp dir).
TDIR="$(mktemp -d)"; trap 'umount "$TDIR" 2>/dev/null || true; rmdir "$TDIR" 2>/dev/null || true' EXIT
mount -o ro "/dev/$ESP_PART" "$TDIR"
[ -f "$TDIR/EFI/UniXNU/UniXNU.efi" ] || { echo "/dev/$ESP_PART has no EFI/UniXNU/UniXNU.efi" >&2; exit 1; }
echo "USB: $DISK, ESP /dev/$ESP_PART (partition $ESP_NUM), loader \\EFI\\UniXNU\\UniXNU.efi present"

NUM="$(efibootmgr | awk '/^Boot[0-9A-F]{4}/ && /UniXNU \(USB macOS\)/ { sub(/^Boot/, "", $1); sub(/\*/, "", $1); print $1; exit }')"
if [ -z "$NUM" ]; then
  efibootmgr --create-only --disk "$DISK" --part "$ESP_NUM" --label "UniXNU (USB macOS)" --loader '\EFI\UniXNU\UniXNU.efi' >/dev/null
  NUM="$(efibootmgr | awk '/^Boot[0-9A-F]{4}/ && /UniXNU \(USB macOS\)/ { sub(/^Boot/, "", $1); sub(/\*/, "", $1); print $1; exit }')"
fi
efibootmgr --bootnext "$NUM" >/dev/null
echo "BootNext=$NUM armed (one shot). BootOrder unchanged: $(efibootmgr | awk '/^BootOrder/ {print $2}')"
echo "Reboot now to start UniXNU; the next boot after that goes back to Ubuntu/Windows as before."
