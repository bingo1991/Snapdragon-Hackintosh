#!/bin/sh
# Sign and activate the local CMIO camera extension on the ASUS macOS volume.
# First validate the kernel side with:
#   sudo sysctl -w debug.x1e_camera=2
#   sudo sysctl -w debug.x1e_camera=3
# and the preview app ("/Applications/X1E Camera.app").
set -eu

if [ "$(id -u)" != 0 ]; then
    echo "run with sudo" >&2
    exit 1
fi

APP="/Applications/X1E Camera Extension.app"
EXT="$APP/Contents/Library/SystemExtensions/com.x1e.camera.sysext.Extension.systemextension"
VIEWER="/Applications/X1E Camera.app"
CAMCLI="/usr/local/bin/x1e-camsnap"
AVTEST="/usr/local/bin/x1e-avcapture-test"
[ -d "$EXT" ] || { echo "missing camera extension: $EXT" >&2; exit 1; }

HOST_ENT="$(mktemp /tmp/x1e-c5-host.XXXXXX)"
EXT_ENT="$(mktemp /tmp/x1e-c5-ext.XXXXXX)"
trap 'rm -f "$HOST_ENT" "$EXT_ENT"' EXIT HUP INT TERM

cat >"$HOST_ENT" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>com.apple.developer.system-extension.install</key><true/>
</dict></plist>
EOF

cat >"$EXT_ENT" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>com.apple.security.app-sandbox</key><true/>
  <key>com.apple.security.application-groups</key><array><string>com.x1e.camera</string></array>
  <key>com.apple.security.temporary-exception.sbpl</key><array>
    <string>(allow sysctl-read sysctl-write (sysctl-name-prefix "debug.x1e_camera"))</string>
    <string>(allow mach-register (global-name "com.x1e.camera.service"))</string>
  </array>
</dict></plist>
EOF

/usr/bin/codesign --force --sign - --timestamp=none --entitlements "$EXT_ENT" "$EXT"
/usr/bin/codesign --force --sign - --timestamp=none --entitlements "$HOST_ENT" "$APP"
[ ! -d "$VIEWER" ] || /usr/bin/codesign --force --sign - --timestamp=none "$VIEWER"
[ ! -x "$CAMCLI" ] || /usr/bin/codesign --force --sign - --timestamp=none "$CAMCLI"
[ ! -x "$AVTEST" ] || /usr/bin/codesign --force --sign - --timestamp=none "$AVTEST"
for p in "$APP" "$VIEWER" "$CAMCLI" "$AVTEST" /Library/Audio/Plug-Ins/HAL/X1EAudio.driver; do
    [ ! -e "$p" ] || /usr/bin/xattr -dr com.apple.quarantine "$p" 2>/dev/null || true
done

"$APP/Contents/MacOS/X1ECameraInstaller"
