#!/bin/bash
# SPDX-License-Identifier: MIT
# First-stage X1ECdspNpu bring-up for ASUS Vivobook S 15.
# Keeps Apple's ANE services untouched and runs x1e-npud in the foreground.
set -euo pipefail
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin:/usr/local/libexec"

if [ "$(id -u)" -ne 0 ]; then
    user_home="${HOME:-/Users/$(id -un)}"
    stamp="$(date +%Y%m%d-%H%M%S)"
    export X1E_NPU_RUN_LOG="${X1E_NPU_RUN_LOG:-$user_home/Library/Logs/X1E/npu-bringup-$stamp.log}"
    exec sudo -E "$0" "$@"
fi

RUN_LOG="${X1E_NPU_RUN_LOG:-/var/log/x1e-npu-bringup.log}"
mkdir -p "$(dirname "$RUN_LOG")"
touch "$RUN_LOG"
chmod 0644 "$RUN_LOG"
exec > >(tee -a "$RUN_LOG") 2>&1
printf 'NPU bring-up log: %s\n' "$RUN_LOG"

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

stats=""
for _ in $(seq 1 30); do
    stats="$(sysctl -n debug.x1e_cdsp_stats)"
    case "$stats" in
        *'stage=11 glinkUp=1'*'rootPdStage=5'*) break ;;
    esac
    sleep 1
done
case "$stats" in
    *'stage=11 glinkUp=1'*'rootPdStage=5'*) ;;
    *)
        sysctl debug.x1e_cdsp_pas_status debug.x1e_cdsp_stats
        echo 'CDSP transport did not reach stage=11 / GLINK UP / Root PD ready within 30 seconds.' >&2
        exit 1
        ;;
esac

sysctl -w debug.x1e_cdsp_irq=1
sysctl -w debug.x1e_cdsp_coherent=1
echo "$stats"
echo 'CDSP transport is ready. Starting x1e-npud and waiting for the NPU to become online.'

"$NPUD" &
npud_pid=$!

cleanup() {
    if kill -0 "$npud_pid" 2>/dev/null; then
        kill -TERM "$npud_pid" 2>/dev/null || true
        wait "$npud_pid" 2>/dev/null || true
    fi
}
trap cleanup INT TERM

ready=0
for _ in $(seq 1 60); do
    if ! kill -0 "$npud_pid" 2>/dev/null; then
        set +e
        wait "$npud_pid"
        rc=$?
        set -e
        echo "x1e-npud exited before becoming online (rc=$rc)."
        echo "Log: $RUN_LOG"
        exit "${rc:-1}"
    fi
    if "$NPUD_STAT" 2>/dev/null | grep -q '^npud  : online .*hmx=1 '; then
        ready=1
        break
    fi
    sleep 1
done

if [ "$ready" -ne 1 ]; then
    echo 'x1e-npud did not report online/HMX within 60 seconds.'
    "$NPUD_STAT" || true
    sysctl debug.x1e_cdsp_pas_status debug.x1e_cdsp_stats || true
    echo "Log: $RUN_LOG"
    cleanup
    exit 4
fi

echo 'NPU is online and HMX is ready. Keep this window open while using NPU services.'
echo 'Press Ctrl-C to stop x1e-npud.'
"$NPUD_STAT"
wait "$npud_pid"
