#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Deploy the ASUS 26C91 SoC KC/menu and stage NPU/CDSP runtime on the target.
# This writes only EFI/UniXNU and the APFS Data volume. It never changes GPT,
# BootOrder, Windows, Ubuntu, firmware partitions, or arms BootNext.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT="$(cd "$ROOT/.." && pwd)"
ESP="${X1E_ESP:-/boot/efi}"
DATA_DEV="${X1E_DATA_DEV:-}"
STAGE="${X1E_SOC_STAGE:-}"
KC_DIR="${X1E_KC_DIR:-$ROOT/build/xnu-x1e/26C91/efi}"
CONFIG="${X1E_UNIXNU_TOML:-$ROOT/config/unixnu-asus-vivobook-s15-nvme.toml}"
APFS_BACKUP="${X1E_APFS_BACKUP_ROOT:-$ROOT/build/efi/apfs-backups}"

[ "$EUID" -eq 0 ] || { echo "run with sudo" >&2; exit 1; }
[ -n "$DATA_DEV" ] && [ -b "$DATA_DEV" ] ||
  { echo "set X1E_DATA_DEV to the APFS container block device" >&2; exit 1; }
[ -n "$STAGE" ] && [ -d "$STAGE" ] ||
  { echo "set X1E_SOC_STAGE to the prepared runtime stage tree" >&2; exit 1; }
if findmnt -rn -S "$DATA_DEV" 2>/dev/null | grep -q .; then
  echo "target APFS container is mounted: $DATA_DEV" >&2
  exit 1
fi

for path in \
  "$KC_DIR/kc-x1e.macho" \
  "$KC_DIR/kc-x1e.macho.adt" \
  "$KC_DIR/kc-x1e.macho.adt.2" \
  "$KC_DIR/kc-x1e.macho.trustcache" \
  "$KC_DIR/kc-x1e.macho.gpuaddon" \
  "$CONFIG" \
  "$STAGE/usr/local/bin/x1e-npud" \
  "$STAGE/usr/local/bin/x1e-ane-stat" \
  "$STAGE/usr/local/lib/libcdsprpc.dylib" \
  "$STAGE/usr/local/lib/dsp/libx1e_npu_skel.so" \
  "$STAGE/private/var/firmware/qcom/x1e80100/ASUSTeK/vivobook-s15/qccdsp8380.mbn" \
  "$STAGE/private/var/firmware/qcom/x1e80100/ASUSTeK/vivobook-s15/cdsp_dtbs.elf" \
  "$STAGE/private/var/firmware/qcom/x1e80100/ASUSTeK/vivobook-s15/dsp/fastrpc_shell_unsigned_3"
do
  [ -s "$path" ] || { echo "missing SoC deploy input: $path" >&2; exit 1; }
done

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
    --primary-adt "$KC_DIR/kc-x1e.macho.adt" \
    --verification-adt "$KC_DIR/kc-x1e.macho.adt.2"
fi

stamp="$(date -u +%Y%m%d-%H%M%S)"
esp_backup="$PROJECT/x1e-27.3.1-26C91/backups/UniXNU-pre-soc-deploy-$stamp"
mkdir -p "$esp_backup"
tar -C "$ESP" -czf "$esp_backup/EFI-UniXNU.tar.gz" EFI/UniXNU
echo "ESP backup: $esp_backup/EFI-UniXNU.tar.gz"

dst="$ESP/EFI/UniXNU"
install -d -m 0755 "$dst/Payloads"
install -m 0644 "$KC_DIR/kc-x1e.macho" "$dst/Payloads/kc-x1e.macho"
install -m 0644 "$KC_DIR/kc-x1e.macho.adt" "$dst/Payloads/kc-x1e.macho.adt"
install -m 0644 "$KC_DIR/kc-x1e.macho.adt.2" "$dst/Payloads/kc-x1e.macho.adt.2"
install -m 0644 "$KC_DIR/kc-x1e.macho.trustcache" "$dst/Payloads/kc-x1e.macho.trustcache"
install -m 0644 "$KC_DIR/kc-x1e.macho.gpuaddon" "$dst/Payloads/kc-x1e.macho.gpuaddon"
install -m 0644 "$CONFIG" "$dst/unixnu.toml"

hash_file() { sha256sum "$1" | awk '{print $1}'; }
cmp_hash() {
  local source="$1" target="$2"
  [ "$(hash_file "$source")" = "$(hash_file "$target")" ] ||
    { echo "SHA-256 mismatch after ESP install: $target" >&2; exit 1; }
}
cmp_hash "$KC_DIR/kc-x1e.macho" "$dst/Payloads/kc-x1e.macho"
cmp_hash "$KC_DIR/kc-x1e.macho.adt" "$dst/Payloads/kc-x1e.macho.adt"
cmp_hash "$KC_DIR/kc-x1e.macho.adt.2" "$dst/Payloads/kc-x1e.macho.adt.2"
cmp_hash "$KC_DIR/kc-x1e.macho.trustcache" "$dst/Payloads/kc-x1e.macho.trustcache"
cmp_hash "$KC_DIR/kc-x1e.macho.gpuaddon" "$dst/Payloads/kc-x1e.macho.gpuaddon"
cmp_hash "$CONFIG" "$dst/unixnu.toml"
echo "ESP files installed and SHA-256 verified (BootOrder/BootNext untouched)"

install_args=(--image "$DATA_DEV" --no-target-backup)
verify_args=(--image "$DATA_DEV" --volume 1 --stat)
while IFS= read -r -d '' host; do
  rel="${host#"$STAGE/"}"
  mode=0644
  uid=0
  gid=0
  case "$rel" in
    *.entitlements|*.md|*.txt|*.plist)
      mode=0644 ;;
    usr/local/bin/*|usr/local/lib/*|usr/local/libexec/*)
      mode=0755 ;;
    Users/user/Desktop/*.command|Users/user/Desktop/*.sh)
      mode=0755
      uid=501
      gid=20 ;;
  esac
  install_args+=(--file "$host=/$rel:$mode:$uid:$gid")
  verify_args+=(--path "/$rel")
done < <(find "$STAGE" -type f -print0 | sort -z)

[ "${#install_args[@]}" -gt 2 ] || { echo "empty SoC stage tree" >&2; exit 1; }
python3 "$ROOT/tools/qemu-apfs-install-files.py" "${install_args[@]}"

python3 "$ROOT/tools/apfs-repair-cloneinfo.py" "$DATA_DEV" --repair \
  --backup-root "$APFS_BACKUP"
repair_out="$(python3 "$ROOT/tools/apfs-repair-cloneinfo.py" "$DATA_DEV")"
printf '%s\n' "$repair_out"
printf '%s\n' "$repair_out" | grep -q 'CLONEINFO_OK' ||
  { echo "APFS cloneinfo verification failed" >&2; exit 1; }

inspect_out="$(bash "$ROOT/tools/qemu-apfs-inspect.sh" "${verify_args[@]}")"
printf '%s\n' "$inspect_out"
while IFS= read -r -d '' host; do
  rel="${host#"$STAGE/"}"
  want="$(hash_file "$host")"
  printf '%s\n' "$inspect_out" |
    grep -F "file /$rel " | grep -q "sha256=$want" ||
    { echo "APFS read-back SHA-256 mismatch: /$rel" >&2; exit 1; }
done < <(find "$STAGE" -type f -print0 | sort -z)
echo "SOC_RUNTIME_INSTALL_OK files=$(find "$STAGE" -type f | wc -l)"
