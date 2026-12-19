#!/bin/bash
# Replace the Linux linker-signed x1e-dp0d with a macOS-ad-hoc signature
# (which includes the empty CMS slot AMFI expects), then reload its daemon.
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    exec sudo "$0" "$@"
fi

BIN="/usr/local/libexec/x1e-dp0d"
PLIST="/Library/LaunchDaemons/org.x1e.dp0.plist"
LABEL="org.x1e.dp0"

[ -x "$BIN" ] || { echo "missing executable: $BIN" >&2; exit 1; }
[ -f "$PLIST" ] || { echo "missing launch daemon: $PLIST" >&2; exit 1; }

/usr/bin/xattr -dr com.apple.quarantine "$BIN" 2>/dev/null || true
/usr/bin/codesign --force --sign - --timestamp=none "$BIN"
/usr/bin/codesign --verify --strict --verbose=2 "$BIN"
/bin/chmod 0755 "$BIN"

/bin/launchctl bootout system "$PLIST" >/dev/null 2>&1 || true
/bin/launchctl bootstrap system "$PLIST"
/bin/launchctl kickstart -k "system/$LABEL"
sleep 2

/bin/launchctl print "system/$LABEL" | sed -n '1,24p'
if [ -f /var/log/x1e-dp0.log ]; then
    tail -n 30 /var/log/x1e-dp0.log
fi
