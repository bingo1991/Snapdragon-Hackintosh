#!/bin/bash
# Run from the working internal macOS 27.2 system. By default this script only
# inspects the APFS container and prints the resize limits. Pass --apply to
# shrink the dedicated Hackintosh physical store to 200 GB and create a 52 GB
# APFS partition immediately after it for the complete 26C91 image.
set -Eeuo pipefail

PATH=/usr/bin:/bin:/usr/sbin:/sbin
EXPECTED_STORE_UUID=19B003E3-2BA4-40F8-8979-66445D662575
NEW_NAME=X1E26C91
LOG=/Users/user/Desktop/internal-26c91-prepare.log

if [ "$(id -u)" -ne 0 ]; then
    exec sudo "$0" "$@"
fi

touch "$LOG"
chown 501:20 "$LOG" 2>/dev/null || true
chmod 0644 "$LOG"
exec > >(tee -a "$LOG") 2>&1
printf '\n=== x1e internal 26C91 partition helper %s ===\n' "$(date)"
trap 'rc=$?; if [ "$rc" -ne 0 ]; then echo "ERROR: helper failed at line $LINENO (rc=$rc)"; fi' ERR

plist_value() {
    local keypath="$1"
    /usr/bin/plutil -extract "$keypath" raw -o - - 2>/dev/null || true
}

store=""

# Locate the physical partition directly by its immutable GPT UUID. This custom
# 27.2 root does not always expose APFSContainerReference for /System/Volumes/Data,
# so asking diskutil to resolve that synthetic mount is deliberately avoided.
echo "Locating dedicated Hackintosh p19 by GPT partition UUID..."
while IFS= read -r dev; do
    [ -b "$dev" ] || continue
    candidate_uuid="$({ diskutil info -plist "$dev" 2>/dev/null |
        plist_value DiskUUID | tr '[:lower:]' '[:upper:]'; } || true)"
    if [ "$candidate_uuid" = "$EXPECTED_STORE_UUID" ]; then
        store="${dev#/dev/}"
        break
    fi
done < <(find /dev -maxdepth 1 -name 'disk[0-9]*s[0-9]*' -print | sort)

if [ -z "$store" ] || [ ! -e "/dev/$store" ]; then
    echo "ERROR: cannot find the APFS physical store with UUID $EXPECTED_STORE_UUID" >&2
    exit 1
fi

actual_uuid="$(diskutil info -plist "$store" |
    plist_value DiskUUID | tr '[:lower:]' '[:upper:]')"
if [ "$actual_uuid" != "$EXPECTED_STORE_UUID" ]; then
    echo "ERROR: refusing wrong physical store $store ($actual_uuid)" >&2
    echo "Expected dedicated Hackintosh p19 UUID $EXPECTED_STORE_UUID" >&2
    exit 1
fi

if diskutil list internal | grep -q "[[:space:]]$NEW_NAME[[:space:]]"; then
    echo "$NEW_NAME already exists; no partition change made."
    diskutil list internal
    exit 0
fi

echo "Dedicated Hackintosh physical store: $store"
echo "Verified partition UUID: $actual_uuid"
echo
echo "Current resize constraints:"
diskutil apfs resizeContainer "$store" limits
echo
echo "Planned layout:"
echo "  resize $store (27.2 + p20 iSC) to 200G"
echo "  create APFS partition $NEW_NAME of 52G immediately after it"
echo "  26C91 raw image is 48 GiB and will fit in $NEW_NAME"
echo "  Windows and Ubuntu partitions are not modified"
echo "  log: $LOG"

if [ "${1:-}" != "--apply" ]; then
    echo
    echo "PLAN ONLY. Re-run with --apply after reviewing the limits."
    exit 0
fi

echo
echo "Applying APFS resize and creating $NEW_NAME..."
diskutil apfs resizeContainer "$store" 200G APFS "$NEW_NAME" 52G

diskutil list internal
diskutil apfs list
if ! diskutil list internal | grep -q "[[:space:]]$NEW_NAME[[:space:]]"; then
    echo "ERROR: resize completed but $NEW_NAME was not found" >&2
    exit 1
fi
if ! diskutil list internal | grep -q 'Apple_APFS_ISC'; then
    echo "ERROR: p20 iSC container is no longer visible" >&2
    exit 1
fi

report="/Users/user/Desktop/internal-26c91-layout.txt"
{
    echo "created=$(date)"
    echo "selection_method=direct-gpt-partition-uuid"
    echo "physical_store=$store"
    echo "physical_store_uuid=$actual_uuid"
    echo "new_partition=$NEW_NAME"
    echo "new_partition_size=52G"
    echo
    diskutil list internal
    echo
    diskutil apfs list
} > "$report"
chown 501:20 "$report" 2>/dev/null || true
chmod 0644 "$report"
echo "INTERNAL_26C91_PARTITION_READY: report=$report"
