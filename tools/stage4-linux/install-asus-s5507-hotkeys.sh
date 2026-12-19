#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HERE="$ROOT/tools/stage4-linux"

install -m 0644 "$HERE/70-asus-vivobook-s15.hwdb" /etc/udev/hwdb.d/70-asus-vivobook-s15.hwdb
install -m 0755 "$HERE/asus-s5507-hotkeysd.py" /usr/local/libexec/asus-s5507-hotkeysd
install -m 0644 "$HERE/asus-s5507-hotkeys.service" /etc/systemd/system/asus-s5507-hotkeys.service

TARGET_USER="${SUDO_USER:-}"
if [ -z "$TARGET_USER" ] && [ -n "${PKEXEC_UID:-}" ]; then
  TARGET_USER="$(getent passwd "$PKEXEC_UID" | cut -d: -f1)"
fi
if [ -n "$TARGET_USER" ] && id "$TARGET_USER" >/dev/null 2>&1; then
  TARGET_UID="$(id -u "$TARGET_USER")"
  TARGET_GID="$(id -g "$TARGET_USER")"
  TARGET_HOME="$(getent passwd "$TARGET_USER" | cut -d: -f6)"
  EXT_DIR="$TARGET_HOME/.local/share/gnome-shell/extensions/asus-vivobook-s15-osd@local"
  install -d -o "$TARGET_UID" -g "$TARGET_GID" -m 0755 "$EXT_DIR"
  install -o "$TARGET_UID" -g "$TARGET_GID" -m 0644 \
    "$HERE/gnome-extension/asus-vivobook-s15-osd@local/metadata.json" \
    "$HERE/gnome-extension/asus-vivobook-s15-osd@local/extension.js" "$EXT_DIR/"
fi

systemd-hwdb update
udevadm control --reload
udevadm trigger --action=add --subsystem-match=input
systemctl daemon-reload
systemctl enable asus-s5507-hotkeys.service
systemctl restart asus-s5507-hotkeys.service
systemctl is-active --quiet asus-s5507-hotkeys.service

if [ -n "${TARGET_USER:-}" ] && [ -S "/run/user/$TARGET_UID/bus" ] &&
   command -v gnome-extensions >/dev/null 2>&1; then
  runuser -u "$TARGET_USER" -- env \
    XDG_RUNTIME_DIR="/run/user/$TARGET_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$TARGET_UID/bus" \
    gnome-extensions enable asus-vivobook-s15-osd@local >/dev/null 2>&1 || true

  # A newly installed extension is not discovered by an already-running
  # Wayland GNOME Shell until the next login.  Persist the enabled state now
  # without discarding any other user-enabled extension.
  CURRENT_ENABLED="$(runuser -u "$TARGET_USER" -- env \
    XDG_RUNTIME_DIR="/run/user/$TARGET_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$TARGET_UID/bus" \
    gsettings get org.gnome.shell enabled-extensions)"
  NEW_ENABLED="$(python3 - "$CURRENT_ENABLED" asus-vivobook-s15-osd@local <<'PY'
import ast
import sys

raw = sys.argv[1].removeprefix("@as ").strip()
items = ast.literal_eval(raw) if raw else []
if sys.argv[2] not in items:
    items.append(sys.argv[2])
print("[" + ", ".join(repr(item) for item in items) + "]")
PY
)"
  runuser -u "$TARGET_USER" -- env \
    XDG_RUNTIME_DIR="/run/user/$TARGET_UID" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$TARGET_UID/bus" \
    gsettings set org.gnome.shell enabled-extensions "$NEW_ENABLED"
fi
