#!/bin/bash
# SPDX-License-Identifier: MIT
# First-stage X1ECdspNpu bring-up for ASUS Vivobook S 15.
# Keeps Apple's ANE services untouched and runs x1e-npud in the foreground.
set -euo pipefail
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin:/usr/local/libexec"

if [ "$(id -u)" -ne 0 ]; then
    exec sudo "$0" "$@"
fi

NPUD=/usr/local/bin/x1e-npud
NPUD_STAT=/usr/local/bin/x1e-ane-stat
ANED=/usr/local/libexec/x1e-aned
ENT=/usr/local/libexec/x1e-aned.entitlements

for path in "$NPUD" "$NPUD_STAT" "$ANED" "$ENT"; do
    [ -s "$path" ] || { echo "missing NPU runtime file: $path" >&2; exit 1; }
done

codesign --verify --strict "$NPUD"
codesign --verify --strict "$NPUD_STAT"
codesign --force --sign - --timestamp=none --entitlements "$ENT" "$ANED"
codesign --verify --strict "$ANED"
codesign -d --entitlements :- "$ANED" 2>/dev/null |
    grep -q 'com.apple.ane.iokit-user-access' ||
    { echo 'x1e-aned entitlement missing after signing' >&2; exit 1; }

sysctl -n debug.x1e_cdsp_stats >/dev/null ||
    { echo 'X1ECdspNpu is not loaded by this kernel collection' >&2; exit 1; }

if pgrep -x x1e-npud >/dev/null; then
    echo 'x1e-npud is already running:'
    "$NPUD_STAT"
    exit 0
fi

stage="$(sysctl -n debug.x1e_cdsp_pas)"
case "$stage" in
    0)
        pgrep -x WindowServer >/dev/null ||
            { echo 'Wait for WindowServer, then run this command again.' >&2; exit 1; }
        vpu="$(sysctl -n debug.x1e_vpu_status 2>/dev/null || true)"
        case "$vpu" in
            *'st=20'*'err=0'*'sysErr=0'*) ;;
            *)
                echo "VPU is not ready yet: ${vpu:-unavailable}" >&2
                echo 'Play or open one local video, wait ten seconds, then retry.' >&2
                exit 1
                ;;
        esac
        sysctl -w debug.x1e_cdsp_fw=1
        sysctl -w debug.x1e_cdsp_pas=2
        ;;
    11) ;;
    *)
        sysctl debug.x1e_cdsp_pas_status debug.x1e_cdsp_stats
        echo "CDSP is in an intermediate/failure stage ($stage); reboot before retrying." >&2
        exit 1
        ;;
esac

stats="$(sysctl -n debug.x1e_cdsp_stats)"
case "$stats" in
    *'stage=11 glinkUp=1'*'rootPdStage=5'*) ;;
    *)
        sysctl debug.x1e_cdsp_pas_status debug.x1e_cdsp_stats
        echo 'CDSP transport did not reach stage=11 / GLINK UP / Root PD ready.' >&2
        exit 1
        ;;
esac

sysctl -w debug.x1e_cdsp_irq=1
sysctl -w debug.x1e_cdsp_coherent=1
echo "$stats"
echo 'CDSP transport is ready. Starting x1e-npud in the foreground; keep this window open.'
echo 'Press Ctrl-C to stop x1e-npud. Run x1e-ane-stat from another Terminal to inspect it.'
exec "$NPUD"
