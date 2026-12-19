#!/usr/bin/env bash
# Install NativeAdrenoMetalV2.bundle side-by-side into target macOS /Library/GPUBundles/
# Does NOT touch existing XnuCpuMetal.bundle (safe coexistence; selected via boot-arg x1e-native-metal=1).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
KEY="${X1E_LAB_KEY:-$HOME/.ssh/id_ed25519}"
TARGET="${TARGET:?set TARGET=user@asus.local (SSH into the ASUS running macOS)}"
BUNDLE="$ROOT/build/stage4-native-metal/NativeAdrenoMetalV2.bundle"
STAGE=/tmp/x1e-native-metal-install

[[ -d "$BUNDLE" ]] || { echo "missing $BUNDLE - build it on Linux with tools/stage4-native-metal/link-bundle-linux.py" >&2; exit 1; }

SSH=(ssh -i "$KEY" -o IdentitiesOnly=yes -o ConnectTimeout=5)
"${SSH[@]}" "$TARGET" "rm -rf $STAGE && mkdir -p $STAGE"
scp -rq -i "$KEY" -o IdentitiesOnly=yes "$BUNDLE" "$TARGET:$STAGE/"

cat > /tmp/x1e-nm-root.sh <<'EOS'
#!/bin/sh
set -eu
DST="/Library/GPUBundles/NativeAdrenoMetalV2.bundle"
TMP="/Library/GPUBundles/.NativeAdrenoMetalV2.bundle.new"
rm -rf "$TMP"
cp -R /tmp/x1e-native-metal-install/NativeAdrenoMetalV2.bundle "$TMP"
chown -R root:wheel "$TMP"
chmod -R go-w "$TMP"
codesign --force --sign - --pagesize 4096 --identifier org.x1e.NativeAdrenoMetalV2 "$TMP" >/dev/null 2>&1
# Keep the bundle being replaced (one copy per install: the target clock is not synced, so a
# per-day name can collide with an older backup and silently skip it).
# Rollback: mv the backup back over $DST and restart WindowServer.
BAK="/Library/GPUBundles/.NativeAdrenoMetalV2.bundle.bak-$(date +%Y%m%d-%H%M%S)"
if [ -d "$DST" ]; then cp -R "$DST" "$BAK"; echo "backup: $BAK"; fi
rm -rf "$DST"
mv "$TMP" "$DST"
touch /Library/GPUBundles/NativeAdrenoMetal.publish
chown root:wheel /Library/GPUBundles/NativeAdrenoMetal.publish
chmod 644 /Library/GPUBundles/NativeAdrenoMetal.publish
codesign --verify --strict "$DST"
ls -ld "$DST" "/Library/GPUBundles/XnuCpuMetal.bundle"
echo "NATIVE_METAL_BUNDLE_INSTALLED_OK"
EOS

scp -q -i "$KEY" -o IdentitiesOnly=yes /tmp/x1e-nm-root.sh "$TARGET:$STAGE/root.sh"
"${SSH[@]}" "$TARGET" "sudo -n sh $STAGE/root.sh 2>/dev/null"
rm -f /tmp/x1e-nm-root.sh
