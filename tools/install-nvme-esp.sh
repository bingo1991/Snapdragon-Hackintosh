#!/usr/bin/env bash
# Install the UniXNU macOS bootloader onto the internal NVMe ESP, create/reuse
# its UEFI boot entry while preserving the existing Ubuntu/Windows entries and
# BootOrder.  Repository policy is to use one-shot BootNext; changing BootOrder
# is an explicit opt-in with --bootorder-first.
#
# Usage: sudo tools/install-nvme-esp.sh [--esp /boot/efi] [--bootorder-first]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
EFI_OUT="$ROOT/build/efi"
ESP="/boot/efi"
BOOTORDER_FIRST=0
while [ $# -gt 0 ]; do
  case "$1" in
    --esp) ESP="$2"; shift 2 ;;
    --bootorder-first) BOOTORDER_FIRST=1; shift ;;
    --no-bootorder-first) BOOTORDER_FIRST=0; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
mountpoint -q "$ESP" || { echo "ESP is not mounted: $ESP" >&2; exit 1; }
[ "$(findmnt -no FSTYPE "$ESP")" = vfat ] || { echo "not a FAT ESP: $ESP" >&2; exit 1; }
SRC_DEV="$(findmnt -no SOURCE "$ESP")"
case "$SRC_DEV" in
  /dev/nvme*) ;;
  *) echo "refusing non-NVMe ESP: $SRC_DEV" >&2; exit 1 ;;
esac

CONFIG="$ROOT/config/unixnu-asus-vivobook-s15-nvme.toml"
python3 "$ROOT/tools/check-unixnu-cmdline.py" "$CONFIG"
if [[ -n "${X1E_PRIMARY_ENV:-}" || -n "${X1E_VERIFICATION_ENV:-}" ]]; then
  [[ -n "${X1E_PRIMARY_ENV:-}" && -n "${X1E_VERIFICATION_ENV:-}" ]] || {
    echo "set both X1E_PRIMARY_ENV and X1E_VERIFICATION_ENV for the dual-target check" >&2
    exit 1
  }
  python3 "$ROOT/tools/check-asus-dual-target.py" \
    --config "$CONFIG" \
    --primary-env "$X1E_PRIMARY_ENV" \
    --verification-env "$X1E_VERIFICATION_ENV" \
    --primary-adt "$EFI_OUT/kc-x1e.macho.adt" \
    --verification-adt "$EFI_OUT/kc-x1e.macho.adt.2"
fi
PAYLOADS=(
  kc-x1e.macho
  kc-x1e.macho.adt
  kc-x1e.macho.adt.2
  kc-x1e.macho.trustcache
  kc-x1e.macho.gpuaddon
)
FILES=(
  "$EFI_OUT/UniXNU.efi"
  "$EFI_OUT/DarwinBoot.efi"
  "$CONFIG"
)
for f in "${PAYLOADS[@]}"; do FILES+=("$EFI_OUT/$f"); done
for f in "${FILES[@]}"; do
  [ -s "$f" ] || { echo "missing or empty: $f" >&2; exit 1; }
done

DST="$ESP/EFI/UniXNU"
BACKUP="$ROOT/build/esp-backup/internal-nvme-$(date +%Y%m%d-%H%M%S)"
if [ -d "$DST" ]; then
  mkdir -p "$BACKUP"
  cp -a "$DST/." "$BACKUP/"
  echo "backed up existing $DST -> $BACKUP"
fi

TOTAL=$(du -cb "${FILES[@]}" | tail -1 | cut -f1)
FREE=$(( $(stat -f -c '%a*%S' "$ESP") ))
EXISTING=0
if [ -d "$DST" ]; then
  EXISTING=$(du -sb "$DST" | cut -f1)
fi
NEED=$((TOTAL > EXISTING ? TOTAL - EXISTING : 0))
echo "internal ESP $ESP ($SRC_DEV): new $((TOTAL / 1048576)) MiB, existing $((EXISTING / 1048576)) MiB, net need $((NEED / 1048576)) MiB, free $((FREE / 1048576)) MiB"
[ "$FREE" -gt $((NEED + 8 * 1048576)) ] || {
  echo "not enough free space on internal ESP" >&2
  exit 1
}

mkdir -p "$DST/Drivers" "$DST/Payloads"
install -m 644 "$EFI_OUT/UniXNU.efi" "$DST/UniXNU.efi"
install -m 644 "$EFI_OUT/DarwinBoot.efi" "$DST/Drivers/DarwinBoot.efi"
for f in "${PAYLOADS[@]}"; do
  install -m 644 "$EFI_OUT/$f" "$DST/Payloads/$f"
done
install -m 644 "$CONFIG" "$DST/unixnu.toml"
sync

sha_check() {
  local a="$1" b="$2"
  [ "$(sha256sum < "$a")" = "$(sha256sum < "$b")" ] ||
    { echo "SHA-256 mismatch: $b" >&2; exit 1; }
}
sha_check "$EFI_OUT/UniXNU.efi" "$DST/UniXNU.efi"
sha_check "$EFI_OUT/DarwinBoot.efi" "$DST/Drivers/DarwinBoot.efi"
for f in "${PAYLOADS[@]}"; do sha_check "$EFI_OUT/$f" "$DST/Payloads/$f"; done
sha_check "$CONFIG" "$DST/unixnu.toml"
echo "SHA-256 verified"

command -v efibootmgr >/dev/null || { echo "efibootmgr not installed" >&2; exit 1; }
DISK="/dev/$(lsblk -no PKNAME "$SRC_DEV")"
PART="$(cat "/sys/class/block/$(basename "$SRC_DEV")/partition")"
NUM="$(efibootmgr -v | awk 'tolower($0) ~ /\\efi\\unixnu\\unixnu.efi/ {sub(/^Boot/, "", $1); sub(/\*.*/, "", $1); print $1; exit}')"
if [ -z "$NUM" ]; then
  efibootmgr --create-only --disk "$DISK" --part "$PART" \
    --label "UniXNU (NVMe macOS)" --loader '\EFI\UniXNU\UniXNU.efi' >/dev/null
  NUM="$(efibootmgr -v | awk 'tolower($0) ~ /\\efi\\unixnu\\unixnu.efi/ {sub(/^Boot/, "", $1); sub(/\*.*/, "", $1); print $1; exit}')"
fi
[ -n "$NUM" ] || { echo "failed to create/read UniXNU UEFI entry" >&2; exit 1; }

echo "UEFI entry Boot$NUM points to EFI/UniXNU/UniXNU.efi on $SRC_DEV"
if [ "$BOOTORDER_FIRST" = 1 ]; then
  OLD_ORDER="$(efibootmgr | awk '/^BootOrder:/ {print $2}')"
  NEW_ORDER="$NUM"
  if [ -n "$OLD_ORDER" ]; then
    IFS=',' read -r -a ORDER_PARTS <<< "$OLD_ORDER"
    for id in "${ORDER_PARTS[@]}"; do
      [ -n "$id" ] || continue
      [ "$id" = "$NUM" ] && continue
      NEW_ORDER="$NEW_ORDER,$id"
    done
  fi
  efibootmgr --bootorder "$NEW_ORDER" >/dev/null
  echo "BootOrder: $OLD_ORDER -> $NEW_ORDER (UniXNU first, existing entries preserved)"
else
  echo "BootOrder left unchanged: $(efibootmgr | awk '/^BootOrder/ {print $2}')"
fi
echo "Existing Ubuntu and Windows entries and files were not modified."
