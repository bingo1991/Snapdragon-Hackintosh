#!/usr/bin/env bash
# Upstream Yoga Slim 7x-only HiDPI override (2944x1840 panel).
# Do not run this panel/ProductID override on the ASUS 2880x1620 S5507QAD.
#
# Usage:
#   hidpi-override.sh --install   [user@yoga.local]
#   hidpi-override.sh --rollback  [user@yoga.local]
#   hidpi-override.sh --status    [user@yoga.local]
set -euo pipefail

ACTION="${1:---status}"
TARGET="${2:-user@yoga.local}"
KEY="${X1E_LAB_KEY:-$HOME/.ssh/id_ed25519}"
SSH=(ssh -i "$KEY" -o IdentitiesOnly=yes -o ConnectTimeout=5)

OVERRIDE_DIR="/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-610"
OVERRIDE_FILE_A068="$OVERRIDE_DIR/DisplayProductID-a068"
OVERRIDE_FILE_UNKN="$OVERRIDE_DIR/DisplayProductID-756e6b6e"
BACKUP_DIR="/Library/Displays/Contents/Resources/Overrides/.x1e-hidpi-backup"

gen_plist() {
local prod_id="${1:-0x756e6b6e}"
python3 - "$prod_id" <<'PY'
import plistlib, struct, sys

prod_id = int(sys.argv[1], 0)

# 5 primary MacBook-Pro-style scaled UI presets (8-byte entries -> Larger Text .. More Space)
# Exact 16:10 ratios around native 2944x1840 (1472x920@2x)
primary_2x = [
    (3840, 2400),  # 1920x1200 HiDPI (More Space)
    (3360, 2100),  # 1680x1050 HiDPI (Spacious practical)
    (2944, 1840),  # 1472x920  HiDPI (Default native 2x)
    (2560, 1600),  # 1280x800  HiDPI (Comfortable larger)
    (2304, 1440),  # 1152x720  HiDPI (Larger Text)
]

# 4 extra practical 16:10 HiDPI steps (12-byte entries with flag 0x1 -> Show All Resolutions)
extra_2x = [
    (3584, 2240),  # 1792x1120 HiDPI
    (3200, 2000),  # 1600x1000 HiDPI
    (2688, 1680),  # 1344x840  HiDPI
    (2048, 1280),  # 1024x640  HiDPI
]

scale_res = []
for w, h in primary_2x:
    scale_res.append(struct.pack('>II', w, h))
for w, h in extra_2x:
    scale_res.append(struct.pack('>III', w, h, 1))

plist = {
    "DisplayProductID": prod_id,
    "DisplayVendorID": 0x0610,
    "DisplayProductName": "Built-in PROLED XDR Display",
    "IOGFlags": 4,
    "display-refresh-rate-policy": b"\x00\x00\x00\x00\x00\x00\x00\x01",
    "scale-resolutions": scale_res,
}
sys.stdout.buffer.write(plistlib.dumps(plist, fmt=plistlib.FMT_XML))
PY
}

case "$ACTION" in
  --install)
    TMP_UNKN="/tmp/x1e-DisplayProductID-756e6b6e.plist"
    TMP_A068="/tmp/x1e-DisplayProductID-a068.plist"
    gen_plist 0x756e6b6e > "$TMP_UNKN"
    gen_plist 0xa068     > "$TMP_A068"
    scp -q -i "$KEY" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no "$TMP_UNKN" "$TARGET:/tmp/x1e-DisplayProductID-756e6b6e.plist"
    scp -q -i "$KEY" -o IdentitiesOnly=yes -o StrictHostKeyChecking=no "$TMP_A068" "$TARGET:/tmp/x1e-DisplayProductID-a068.plist"
    rm -f "$TMP_UNKN" "$TMP_A068"
    "${SSH[@]}" "$TARGET" "sudo -n bash -c 'set -eu; mkdir -p \"$OVERRIDE_DIR\" \"$BACKUP_DIR\"; for id in 756e6b6e a068; do for ext in \"\" \".plist\"; do f=\"$OVERRIDE_DIR/DisplayProductID-\${id}\${ext}\"; if [ -f \"\$f\" ] && [ ! -f \"$BACKUP_DIR/DisplayProductID-\${id}\${ext}.orig\" ]; then cp -p \"\$f\" \"$BACKUP_DIR/DisplayProductID-\${id}\${ext}.orig\"; fi; cp \"/tmp/x1e-DisplayProductID-\$id.plist\" \"\$f\"; chown root:wheel \"\$f\"; chmod 644 \"\$f\"; plutil -lint \"\$f\"; done; rm -f \"/tmp/x1e-DisplayProductID-\$id.plist\"; done; echo \"HIDPI_OVERRIDE_INSTALLED: 756e6b6e + a068 (both plain and .plist)\"'"
    ;;
  --rollback)
    "${SSH[@]}" "$TARGET" "sudo -n bash -c 'set -eu; for id in 756e6b6e a068; do for ext in \"\" \".plist\"; do f=\"$OVERRIDE_DIR/DisplayProductID-\${id}\${ext}\"; if [ -f \"$BACKUP_DIR/DisplayProductID-\${id}\${ext}.orig\" ]; then cp -p \"$BACKUP_DIR/DisplayProductID-\${id}\${ext}.orig\" \"\$f\"; chown root:wheel \"\$f\"; chmod 644 \"\$f\"; else rm -f \"\$f\"; fi; done; done; echo HIDPI_OVERRIDE_ROLLED_BACK'"
    ;;
  --status)
    "${SSH[@]}" "$TARGET" "ls -la '$OVERRIDE_DIR' 2>/dev/null || echo 'NO_OVERRIDE_INSTALLED'; plutil -p '$OVERRIDE_FILE_UNKN' 2>/dev/null || true"
    ;;
  *)
    echo "Usage: $0 [--install|--rollback|--status] [user@host]" >&2
    exit 2
    ;;
esac
