#!/bin/bash
# Repair the local X1E Camera launcher/icon presentation on macOS:
#   1. hide the system-extension activation host from Applications/Launchpad;
#   2. bump the viewer metadata and re-sign it so IconServices drops its cache;
#   3. re-register both bundles with LaunchServices and restart icon consumers.
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    exec sudo "$0" "$@"
fi

VIEWER="/Applications/X1E Camera Viewer.app"
OLD_VIEWER="/Applications/X1E Camera.app"
HOST="/Applications/.X1E Camera Extension.app"
LEGACY="/Applications/X1E Camera Extension.app"
LEGACY_DIR="/Library/Application Support/X1E Camera"

if [ ! -d "$VIEWER" ] && [ -d "$OLD_VIEWER" ]; then
    mv "$OLD_VIEWER" "$VIEWER"
elif [ -d "$OLD_VIEWER" ]; then
    mkdir -p "$LEGACY_DIR"
    mv "$OLD_VIEWER" "$LEGACY_DIR/X1E Camera.legacy-$(date +%Y%m%d-%H%M%S).app"
fi

if [ ! -d "$HOST" ] && [ -d "$LEGACY" ]; then
    mv "$LEGACY" "$HOST"
elif [ -d "$LEGACY" ]; then
    mkdir -p "$LEGACY_DIR"
    mv "$LEGACY" "$LEGACY_DIR/X1E Camera Extension.legacy-$(date +%Y%m%d-%H%M%S).app"
fi

if [ ! -d "$HOST" ]; then
    echo "missing camera extension host: $HOST" >&2
    exit 1
fi

if [ ! -d "$VIEWER" ]; then
    echo "missing camera viewer: $VIEWER" >&2
    exit 1
fi

PLIST="$VIEWER/Contents/Info.plist"
RESOURCES="$VIEWER/Contents/Resources"
ICNS="$VIEWER/Contents/Resources/X1ECamera.icns"
PNG="$RESOURCES/x1e-camera-icon.png"
PB="/usr/libexec/PlistBuddy"
CONSOLE_UID="$(/usr/bin/stat -f '%u' /dev/console 2>/dev/null || true)"
CONSOLE_USER="$(/usr/bin/stat -f '%Su' /dev/console 2>/dev/null || true)"
CONSOLE_GROUP="$(/usr/bin/stat -f '%Sg' /dev/console 2>/dev/null || true)"
CONSOLE_HOME="$(/usr/bin/dscl . -read "/Users/$CONSOLE_USER" NFSHomeDirectory 2>/dev/null | /usr/bin/awk '{print $2}' || true)"
if [ -n "$CONSOLE_USER" ] && [ "$CONSOLE_USER" != "root" ]; then
    /usr/sbin/chown -R "$CONSOLE_USER:$CONSOLE_GROUP" "$VIEWER" "$HOST"
fi

# Rebuild the ICNS with Apple's own iconutil instead of relying on a
# hand-encoded icon container. The PNG is rendered in the repository; an
# installed copy is used here, with the existing ICNS as a source fallback.
TMP="$(mktemp -d /tmp/x1e-camera-icon.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
if [ ! -s "$PNG" ] && [ -s "$ICNS" ]; then
    /usr/bin/sips -s format png "$ICNS" --out "$TMP/source.png" >/dev/null 2>&1 || true
    [ ! -s "$TMP/source.png" ] || PNG="$TMP/source.png"
fi
if [ -s "$PNG" ]; then
    ICONSET="$TMP/X1ECamera.iconset"
    mkdir -p "$ICONSET"
    /usr/bin/sips -z 16 16 "$PNG" --out "$ICONSET/icon_16x16.png" >/dev/null
    /usr/bin/sips -z 32 32 "$PNG" --out "$ICONSET/icon_16x16@2x.png" >/dev/null
    /usr/bin/sips -z 32 32 "$PNG" --out "$ICONSET/icon_32x32.png" >/dev/null
    /usr/bin/sips -z 64 64 "$PNG" --out "$ICONSET/icon_32x32@2x.png" >/dev/null
    /usr/bin/sips -z 128 128 "$PNG" --out "$ICONSET/icon_128x128.png" >/dev/null
    /usr/bin/sips -z 256 256 "$PNG" --out "$ICONSET/icon_128x128@2x.png" >/dev/null
    /usr/bin/sips -z 256 256 "$PNG" --out "$ICONSET/icon_256x256.png" >/dev/null
    /usr/bin/sips -z 512 512 "$PNG" --out "$ICONSET/icon_256x256@2x.png" >/dev/null
    /usr/bin/sips -z 512 512 "$PNG" --out "$ICONSET/icon_512x512.png" >/dev/null
    /usr/bin/sips -z 1024 1024 "$PNG" --out "$ICONSET/icon_512x512@2x.png" >/dev/null
    /usr/bin/iconutil -c icns -o "$TMP/X1ECamera.icns" "$ICONSET"
    /usr/bin/install -m 0644 "$TMP/X1ECamera.icns" "$ICNS"
fi

"$PB" -c "Set :CFBundleIdentifier com.x1e.camera.viewer.desktop" "$PLIST" >/dev/null 2>&1 ||
    "$PB" -c "Add :CFBundleIdentifier string com.x1e.camera.viewer.desktop" "$PLIST"
"$PB" -c "Set :CFBundleIconFile X1ECamera.icns" "$PLIST" >/dev/null 2>&1 ||
    "$PB" -c "Add :CFBundleIconFile string X1ECamera.icns" "$PLIST"
# With no Assets.car, CFBundleIconName can make IconServices ignore the
# legacy ICNS entry on newer macOS.  Keep the canonical CFBundleIconFile path.
"$PB" -c "Delete :CFBundleIconName" "$PLIST" >/dev/null 2>&1 || true
"$PB" -c "Set :CFBundleShortVersionString 0.5" "$PLIST" >/dev/null 2>&1 ||
    "$PB" -c "Add :CFBundleShortVersionString string 0.5" "$PLIST"
"$PB" -c "Set :CFBundleVersion 5" "$PLIST" >/dev/null 2>&1 ||
    "$PB" -c "Add :CFBundleVersion string 5" "$PLIST"

/usr/bin/xattr -dr com.apple.quarantine "$VIEWER" 2>/dev/null || true
/usr/bin/codesign --force --sign - --timestamp=none "$VIEWER"
touch "$VIEWER" "$PLIST" "$ICNS"

LSREGISTER="/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
if [ -x "$LSREGISTER" ]; then
    if [ -n "$CONSOLE_UID" ] && [ -n "$CONSOLE_USER" ] && [ "$CONSOLE_UID" != "0" ]; then
        LS_AS_USER=(/bin/launchctl asuser "$CONSOLE_UID" /usr/bin/sudo -u "$CONSOLE_USER" /usr/bin/env "HOME=$CONSOLE_HOME")
    else
        LS_AS_USER=()
    fi
    "${LS_AS_USER[@]}" "$LSREGISTER" -u "$LEGACY" >/dev/null 2>&1 || true
    "${LS_AS_USER[@]}" "$LSREGISTER" -f "$HOST" >/dev/null 2>&1 || true
    "${LS_AS_USER[@]}" "$LSREGISTER" -u "$OLD_VIEWER" >/dev/null 2>&1 || true
    "${LS_AS_USER[@]}" "$LSREGISTER" -u "$VIEWER" >/dev/null 2>&1 || true
    "${LS_AS_USER[@]}" "$LSREGISTER" -f "$VIEWER" >/dev/null 2>&1 || true
fi

if [ -n "$CONSOLE_UID" ] && [ "$CONSOLE_UID" != "0" ]; then
    /bin/launchctl asuser "$CONSOLE_UID" /usr/bin/killall Dock Finder iconservicesagent >/dev/null 2>&1 || true
fi
/usr/bin/killall iconservicesd >/dev/null 2>&1 || true

echo "X1E Camera refreshed: $VIEWER"
echo "Extension activation host hidden at: $HOST"
