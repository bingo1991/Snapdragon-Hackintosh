#!/bin/sh
# Bring up the full ADSP and the ASUS WSA884x audio path after the macOS Data
# volume is mounted.  Executed by launchd through /bin/sh, so the script itself
# does not need a code signature.
set -u
PATH=/usr/bin:/bin:/usr/sbin:/sbin

fw_dir=/private/var/firmware/qcom/x1e80100/ASUSTeK/vivobook-s15
adsp_fw="$fw_dir/qcadsp8380.mbn"
adsp_dtb="$fw_dir/adsp_dtbs.elf"

log() {
    printf '%s %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*"
}

capture_diagnostics() {
    rc=$?
    set +e
    {
        echo "=== X1E audio diagnostics $(date) exit=$rc ==="
        /usr/sbin/system_profiler SPAudioDataType 2>&1
        echo
        /bin/launchctl print system/com.apple.audio.coreaudiod 2>&1
        echo
        /bin/ps axww -o pid,ppid,user,state,etime,command |
            /usr/bin/grep -E 'coreaudiod|audio|X1EAudio' |
            /usr/bin/grep -v grep
        echo
        /usr/bin/log show --last 10m --style compact --info --debug \
            --predicate 'process == "coreaudiod" OR process == "org.x1e.audio-auto" OR process == "AMFI" OR eventMessage CONTAINS[c] "X1EAudio" OR eventMessage CONTAINS[c] "X1EAudioHAL" OR eventMessage CONTAINS[c] "AudioServerPlugIn" OR eventMessage CONTAINS[c] "AMFI" OR eventMessage CONTAINS[c] "HALC"' \
            2>&1
    } > /var/log/x1e-audio-diagnostics.log 2>&1
    return "$rc"
}

trap capture_diagnostics EXIT

# The kernel boot-arg fires before the Data volume is mounted.  Wait until the
# firmware files are actually readable from the mounted Data volume.
i=0
while [ "$i" -lt 60 ]; do
    if [ -r "$adsp_fw" ] && [ -r "$adsp_dtb" ]; then
        break
    fi
    i=$((i + 1))
    sleep 0.5
done
if [ ! -r "$adsp_fw" ] || [ ! -r "$adsp_dtb" ]; then
    log "ASUS ADSP firmware is not readable under $fw_dir"
    exit 1
fi

# LaunchDaemons can start before X1EGopDisplay registers its debug sysctls.
# Wait up to 30 s for the ADSP PAS interface instead of treating it as stage 0.
i=0
while [ "$i" -lt 60 ]; do
    stage=$(/usr/sbin/sysctl -n debug.x1e_adsp_pas 2>/dev/null) && break
    stage=
    i=$((i + 1))
    sleep 0.5
done
if [ -z "$stage" ]; then
    log "debug.x1e_adsp_pas sysctl is not available; ADSP auto bring-up skipped"
    exit 1
fi
if [ "$stage" != "12" ]; then
    log "triggering full ADSP PAS (current stage=$stage)"
    /usr/sbin/sysctl -w debug.x1e_adsp_pas=2 >/dev/null 2>&1 || true
fi

i=0
while [ "$i" -lt 120 ]; do
    stage=$(/usr/sbin/sysctl -n debug.x1e_adsp_pas 2>/dev/null || echo -1)
    if [ "$stage" = "12" ]; then
        break
    fi
    case "$stage" in
        -*) break ;;
    esac
    i=$((i + 1))
    sleep 0.5
done
if [ "$stage" != "12" ]; then
    log "ADSP PAS failed (stage=$stage)"
    /usr/sbin/sysctl -n debug.x1e_adsp_pas_status 2>&1 || true
    exit 1
fi

log "full ADSP and adsp_apps GLINK are ready"
# The ADSP resume callback rebuilds GLINK and opens adsp_apps; give the first
# channel-open round trip time to complete before step 20 asks for PRM votes.
sleep 5

/bin/sh /usr/local/libexec/x1e-audio-bringup.sh
rc=$?
log "audio bring-up exit=$rc"
log "audio status: $(/usr/sbin/sysctl -n debug.x1e_audio_status 2>&1)"
exit "$rc"
