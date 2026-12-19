#!/bin/sh
# Bring up the X1E AudioReach/SoundWire engine in staged order.
# Boot the ASUS "macOS 27 (native GPU)" entry with x1e-audio=1 (dormant);
# run this as root after Wi-Fi/SSH is available, or from Terminal on the ASUS itself.
set -u

if [ "$(id -u)" != 0 ]; then
    echo "run with sudo" >&2
    exit 1
fi

SYSCTL=/usr/sbin/sysctl

status_stage() {
    "$SYSCTL" -n debug.x1e_audio_status 2>/dev/null | sed -n 's/^.* st=\(-*[0-9][0-9]*\) .*/\1/p'
}

wait_stage() {
    want="$1"
    tries="${2:-60}"
    i=0
    while [ "$i" -lt "$tries" ]; do
        out="$("$SYSCTL" -n debug.x1e_audio_status 2>/dev/null || true)"
        st="$(printf '%s\n' "$out" | sed -n 's/^.* st=\(-*[0-9][0-9]*\) .*/\1/p')"
        case "$st" in
            -*) echo "Audio bring-up failed at st=$st" >&2; echo "$out" >&2; return 1 ;;
        esac
        if [ "$st" = "$want" ]; then
            printf '%s\n' "$out"
            return 0
        fi
        sleep 0.25
        i=$((i + 1))
    done
    echo "Timed out waiting for audio stage $want (last=${st:-?})" >&2
    "$SYSCTL" -n debug.x1e_audio_status >&2 || true
    return 1
}

step() {
    n="$1"
    want="$2"
    echo "== audio step $n =="
    "$SYSCTL" -w "debug.x1e_audio_ctrl=$n" >/dev/null || return 1
    wait_stage "$want" 80
}

initial_stage="$(status_stage)"
if [ "$initial_stage" = "70" ]; then
    echo "X1E audio is already serving CoreAudio HAL (stage=70)."
    if [ -d /Library/Audio/Plug-Ins/HAL/X1EAudio.driver ]; then
        /usr/bin/killall coreaudiod 2>/dev/null || true
        echo "Restarted coreaudiod; check: system_profiler SPAudioDataType"
    fi
    exit 0
fi

step 10 15 || exit 1   # APPS SMMU + DMA window
step 20 35 || exit 1   # PRM/ADSP clocks
step 31 41 || exit 1   # WSA/VA rails
step 32 42 || exit 1   # LPI pins (ASUS GPIO10/11 + shared reset GPIO12)
step 33 43 || exit 1   # VA macro / DMICs
step 34 50 || exit 1   # WSA884x x2 on the single ASUS WSA bus
step 40 70 || exit 1   # AudioReach graphs + CoreAudio HAL service

if [ -d /Library/Audio/Plug-Ins/HAL/X1EAudio.driver ]; then
    /usr/bin/killall coreaudiod 2>/dev/null || true
    echo "Restarted coreaudiod; check: system_profiler SPAudioDataType"
fi
echo "X1E audio ready."
