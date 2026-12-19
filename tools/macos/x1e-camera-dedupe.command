#!/bin/bash
# Run as the desktop user (no sudo). Remove stale LaunchServices records left
# by the old /Applications/X1E Camera.app path and rebuild the user app index.
set -u

VIEWER="/Applications/X1E Camera Viewer.app"
OLD_VIEWER="/Applications/X1E Camera.app"
LEGACY_HOST="/Applications/X1E Camera Extension.app"
LSREGISTER="/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"

if [ ! -d "$VIEWER" ]; then
    echo "missing camera viewer: $VIEWER" >&2
    exit 1
fi
if [ -x "$LSREGISTER" ]; then
    "$LSREGISTER" -u "$OLD_VIEWER" >/dev/null 2>&1 || true
    "$LSREGISTER" -u "$LEGACY_HOST" >/dev/null 2>&1 || true
    "$LSREGISTER" -u "$VIEWER" >/dev/null 2>&1 || true
    "$LSREGISTER" -kill -r -domain local -domain user >/dev/null 2>&1 || true
    "$LSREGISTER" -f "$VIEWER" >/dev/null 2>&1 || true
fi

/usr/bin/touch "$VIEWER"
sleep 2
/usr/bin/killall Dock Finder iconservicesagent >/dev/null 2>&1 || true
echo "LaunchServices cleaned; only X1E Camera Viewer.app should remain."
