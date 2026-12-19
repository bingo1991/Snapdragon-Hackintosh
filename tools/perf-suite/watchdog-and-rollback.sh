#!/usr/bin/env bash
# Unified Watchdog Disarm/Check & Independent Rollback helper for X1E macOS
#
# Usage:
#   watchdog-and-rollback.sh status           [user@asus.local]
#   watchdog-and-rollback.sh disarm           [user@asus.local]
#   watchdog-and-rollback.sh rollback-bundle  [user@asus.local] [backup-path]
#   watchdog-and-rollback.sh rollback-hidpi   [user@asus.local]
set -euo pipefail

CMD="${1:-status}"
TARGET="${2:-user@asus.local}"
ARG3="${3:-}"
KEY="${X1E_LAB_KEY:-$HOME/.ssh/id_ed25519}"
SSH=(ssh -i "$KEY" -o IdentitiesOnly=yes -o ConnectTimeout=5)
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

case "$CMD" in
  status)
    "${SSH[@]}" "$TARGET" '
      echo "=== Watchdog & Trace Status ==="
      for k in debug.x1e_boot_wdog debug.x1e_hb_wdog debug.x1e_hw_wdog debug.x1e_ftrace_enable \
               debug.x1e_gpu_opp_lock debug.x1e_gpu_dcvs_swap_opp debug.x1e_gpu_2m_pages \
               debug.x1e_gpu_llcc debug.x1e_ddr_bw_floor debug.x1e_gpu_slumber; do
        v=$(sysctl -n "$k" 2>/dev/null || echo "N/A")
        printf "  %-30s = %s\n" "$k" "$v"
      done
      echo "=== GPU / Display Telemetry ==="
      ioreg -lw0 -r -c NativeAdrenoGpuPublished 2>/dev/null | grep -E "X1EGpu(FreqMHz|OppIdx|BwIdx|Llcc|PtL2Blocks|Contig2mMiB|DcvsBusyPct|Resets)" | sed "s/^/  /" || true
      ioreg -lw0 -r -c XnuDisplay 2>/dev/null | grep -E "X1EDpu(Scaled|Flip|Refresh|90Hz)" | sed "s/^/  /" || true
      echo "=== Installed Bundle Backups ==="
      ls -ld /Library/GPUBundles/.NativeAdrenoMetalV2.bundle.bak-* 2>/dev/null | sed "s/^/  /" || echo "  (none)"
    '
    ;;
  disarm)
    "${SSH[@]}" "$TARGET" 'sudo -n bash -c "
      for k in debug.x1e_boot_wdog debug.x1e_hb_wdog debug.x1e_hw_wdog debug.x1e_ftrace_enable debug.x1e_gpu_opp_lock; do
        sysctl -w \"\$k=0\" >/dev/null 2>&1 || true
      done
      echo \"Disarmed. Waiting 10s for readback confirmation...\"
      sleep 10
      ALL_ZERO=1
      for k in debug.x1e_boot_wdog debug.x1e_hb_wdog debug.x1e_hw_wdog debug.x1e_ftrace_enable; do
        v=\$(sysctl -n \"\$k\" 2>/dev/null || echo 0)
        printf \"  READBACK %-26s = %s\n\" \"\$k\" \"\$v\"
        if [ \"\$v\" != \"0\" ]; then ALL_ZERO=0; fi
      done
      [ \"\$ALL_ZERO\" = \"1\" ] || { echo \"ERROR: watchdogs not 0!\" >&2; exit 1; }
      echo WATCHDOG_DISARM_VERIFIED_OK
    "'
    ;;
  rollback-bundle)
    "${SSH[@]}" "$TARGET" "sudo -n bash -c '
      set -eu
      BAK=\"$ARG3\"
      if [ -z \"\$BAK\" ]; then
        BAK=\$(ls -1dt /Library/GPUBundles/.NativeAdrenoMetalV2.bundle.bak-* 2>/dev/null | head -n 1 || true)
      fi
      if [ -z \"\$BAK\" ] || [ ! -d \"\$BAK\" ]; then echo \"ERROR: No backup bundle found\" >&2; exit 1; fi
      DST=/Library/GPUBundles/NativeAdrenoMetalV2.bundle
      TMP=/Library/GPUBundles/.NativeAdrenoMetalV2.bundle.rollback
      rm -rf \"\$TMP\"
      cp -R \"\$BAK\" \"\$TMP\"
      chown -R root:wheel \"\$TMP\"
      chmod -R go-w \"\$TMP\"
      codesign --verify --strict \"\$TMP\"
      rm -rf \"\$DST\"
      mv \"\$TMP\" \"\$DST\"
      echo \"BUNDLE_ROLLED_BACK_OK from \$BAK\"
    '"
    ;;
  rollback-hidpi)
    bash "$ROOT/tools/perf-suite/hidpi-override.sh" --rollback "$TARGET"
    ;;
  *)
    echo "Usage: $0 [status|disarm|rollback-bundle|rollback-hidpi] [user@host]" >&2
    exit 2
    ;;
esac
