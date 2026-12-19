#!/usr/bin/env bash
set -euo pipefail

DYLIB="/usr/local/lib/libX1EAneBridge.dylib"
FLAG="/usr/local/etc/x1e_ane_bridge.enabled"

usage() {
  cat <<'EOF'
Usage: toggle-ane-bridge.sh <status|enable|disable|run <cmd...>>
  status   Show dylib/flag/x1e-npud status
  enable   Create opt-in flag (/usr/local/etc/x1e_ane_bridge.enabled); desktop system daemons remain excluded
  disable  Remove opt-in flag
  run ...  Run a single command with DYLD_INSERT_LIBRARIES=/usr/local/lib/libX1EAneBridge.dylib X1E_ANE_BRIDGE=1
EOF
}

cmd="${1:-status}"
case "$cmd" in
  status)
    echo "dylib: $(ls -lh "$DYLIB" 2>/dev/null || echo 'missing')"
    echo "flag:  $([ -f "$FLAG" ] && echo 'ENABLED' || echo 'DISABLED')"
    echo "npud:  $(pgrep -x x1e-npud >/dev/null 2>&1 && echo "running ($(pgrep -x x1e-npud | tr '\n' ' '))" || echo 'not running')"
    echo "excluded: WindowServer Dock Finder loginwindow aned aneuserd mediaanalysisd Spotlight mds"
    ;;
  enable)
    mkdir -p "$(dirname "$FLAG")"
    touch "$FLAG"
    echo "[x1e-ane] Enabled ($FLAG). Excluded system/desktop processes remain untouched."
    ;;
  disable)
    rm -f "$FLAG"
    echo "[x1e-ane] Disabled ($FLAG removed)."
    ;;
  run)
    shift
    if [ "$#" -eq 0 ]; then usage; exit 1; fi
    exec env DYLD_INSERT_LIBRARIES="$DYLIB" X1E_ANE_BRIDGE=1 "$@"
    ;;
  *)
    usage
    exit 1
    ;;
esac
