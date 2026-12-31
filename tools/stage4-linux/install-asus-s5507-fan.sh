#!/usr/bin/env bash
# Build and install the read-only ASUS S5507 fan-query helper and its udev rule.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CC="${CC:-/usr/bin/cc}"
OUT="$ROOT/build/asus-s5507-fan-query"

[ "$(id -u)" = 0 ] || { echo "run as root: sudo $0" >&2; exit 1; }
[ -x "$CC" ] || { echo "missing C compiler: $CC" >&2; exit 1; }
command -v udevadm >/dev/null || { echo "missing udevadm" >&2; exit 1; }

mkdir -p "$(dirname "$OUT")"
"$CC" -O2 -Wall -Wextra -Werror \
  -o "$OUT" "$ROOT/tools/stage4-linux/asus-s5507-fan-query.c"

install -D -m 0755 "$OUT" /usr/local/libexec/asus-s5507-fan-query
install -D -m 0644 \
  "$ROOT/tools/stage4-linux/70-asus-vivobook-s15-ec.rules" \
  /etc/udev/rules.d/70-asus-vivobook-s15-ec.rules

udevadm control --reload-rules
udevadm trigger --action=change --subsystem-match=i2c-dev
udevadm settle

[ -L /dev/asus-ec ] || {
  echo "installed, but /dev/asus-ec did not appear" >&2
  exit 1
}
echo "installed /usr/local/libexec/asus-s5507-fan-query"
echo "stable device: /dev/asus-ec -> $(readlink -f /dev/asus-ec)"
echo "test as the desktop user with: asus-s5507-fan-query all"
