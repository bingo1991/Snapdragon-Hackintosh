#!/bin/bash
# SPDX-License-Identifier: MIT
#
# One-click hardware/runtime verification for the ASUS Vivobook S 15 macOS port.
# Read-only: it changes no settings, performs no writes outside its report bundle,
# and never uploads data.

set +u
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin:/usr/local/sbin:${PATH:-}"

STAMP="$(date +%Y%m%d-%H%M%S)"
DEEP_LOGS="${X1E_VERIFY_DEEP_LOGS:-0}"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/x1e-verify.XXXXXX")" || exit 1
LOGS="$TMP/logs"
REPORT="$TMP/x1e-verify-$STAMP.txt"
DESKTOP="$HOME/Desktop"
ARCHIVE="$DESKTOP/x1e-verify-$STAMP.tar.gz"
DESKTOP_REPORT="$DESKTOP/x1e-verify-$STAMP.txt"
PROGRESS_MARK="$DESKTOP/x1e-verify-progress-$STAMP.log"
mkdir -p "$LOGS" "$DESKTOP"
: > "$REPORT"
printf 'start %s pid=%s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "$$" > "$PROGRESS_MARK"

PASS=0
FAIL=0
WARN=0
SKIP=0

mark() {
    # This file is intentionally outside $TMP so a hard reset still leaves
    # the last completed probe on disk for the next Linux-side audit.
    printf '%s %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "$*" >> "$PROGRESS_MARK"
}

section() {
    mark "section: $*"
    printf '\n================================================================\n' | tee -a "$REPORT"
    printf '== %s\n' "$*" | tee -a "$REPORT"
    printf '================================================================\n' | tee -a "$REPORT"
}

info() {
    printf '%s\n' "$*" | tee -a "$REPORT"
}

result() {
    local level="$1"
    shift
    case "$level" in
        PASS) PASS=$((PASS + 1)) ;;
        FAIL) FAIL=$((FAIL + 1)) ;;
        WARN) WARN=$((WARN + 1)) ;;
        SKIP) SKIP=$((SKIP + 1)) ;;
    esac
    printf '[%-4s] %s\n' "$level" "$*" | tee -a "$REPORT"
}

capture() {
    local name="$1"
    shift
    local command_name="${1##*/}"
    if [ "$DEEP_LOGS" != 1 ] && [ "$command_name" = log ]; then
        mark "probe-skip-fast: $name"
        : >"$LOGS/$name.txt"
        return 0
    fi
    mark "probe-begin: $name"
    "$@" >"$LOGS/$name.txt" 2>&1
    local rc=$?
    mark "probe-end: $name rc=$rc"
    return "$rc"
}

capture_pipe() {
    local name="$1"
    shift
    mark "probe-begin: $name"
    ( "$@" ) >"$LOGS/$name.txt" 2>&1
    local rc=$?
    mark "probe-end: $name rc=$rc"
    return "$rc"
}

log_show() {
    local name="$1"
    local predicate="$2"
    if [ "$DEEP_LOGS" != 1 ]; then
        mark "probe-skip-fast: $name"
        : >"$LOGS/$name.txt"
        return 0
    fi
    mark "probe-begin: $name"
    /usr/bin/log show --last 10m --style compact --info --debug \
        --predicate "$predicate" >"$LOGS/$name.txt" 2>&1
    local rc=$?
    mark "probe-end: $name rc=$rc"
    return "$rc"
}

has_cmd() {
    command -v "$1" >/dev/null 2>&1
}

section "System and boot"
capture sw_vers /usr/bin/sw_vers
capture uname /usr/bin/uname -a
capture hardware /usr/sbin/system_profiler SPHardwareDataType
capture ioreg /usr/sbin/ioreg -l -w0
capture ioreg-dt /usr/sbin/ioreg -l -w0 -p IODeviceTree
capture bootargs /usr/sbin/sysctl kern.bootargs
capture bootargs-nvram /usr/sbin/nvram boot-args
capture sysctl-x1e /usr/sbin/sysctl -a
capture kmutil /usr/bin/kmutil showloaded --list-only
capture ps /bin/ps axww -o pid=,ppid=,user=,state=,etime=,command=

BOOT_ARGS="$(/usr/sbin/sysctl -n kern.bootargs 2>/dev/null || true)"
if [ -z "$BOOT_ARGS" ]; then
    BOOT_ARGS="$(/usr/sbin/nvram boot-args 2>/dev/null || true)"
fi
BOOT_EPOCH="$(/usr/sbin/sysctl -n kern.boottime 2>/dev/null |
    sed -nE 's/^[^0-9]*sec[[:space:]]*=[[:space:]]*([0-9]+).*/\1/p' |
    head -n 1)"
BOOT_UTC=""
BOOT_DATE=""
BOOT_TIME_UTC=""
if [ -n "$BOOT_EPOCH" ]; then
    # log(1) is timezone-sensitive and this machine's clock can be shifted at
    # boot.  Keep every boot-scoped check in UTC and filter the captured lines
    # again against kern.boottime; --last alone can include older boots whose
    # timestamps were rewritten by RTC synchronisation.
    BOOT_UTC="$(/bin/date -u -r "$BOOT_EPOCH" '+%Y-%m-%d %H:%M:%S' 2>/dev/null || true)"
    BOOT_DATE="${BOOT_UTC%% *}"
    BOOT_TIME_UTC="${BOOT_UTC#* }"
fi

filter_boot_log() {
    local src="$1"
    local dst="$2"
    if [ -z "$BOOT_DATE" ] || [ -z "$BOOT_TIME_UTC" ]; then
        cp "$src" "$dst"
        return 0
    fi
    # Compare elapsed seconds numerically.  String comparison depends on awk
    # locale/type coercion and silently emptied every boot log on the target.
    /usr/bin/awk -v d="$BOOT_DATE" -v t="$BOOT_TIME_UTC" '
        function seconds(value, p) {
            split(value, p, ":")
            return (p[1] * 3600) + (p[2] * 60) + (p[3] + 0)
        }
        BEGIN { boot_seconds = seconds(t) }
        /^[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9] / {
            if ($1 == d && seconds($2) >= boot_seconds) print
        }' "$src" >"$dst"
}
info "macOS: $(/usr/bin/sw_vers -productVersion 2>/dev/null) ($(/usr/bin/sw_vers -buildVersion 2>/dev/null))"
info "Kernel: $(/usr/bin/uname -a 2>/dev/null)"
info "Boot args: ${BOOT_ARGS:-unavailable}"
info "Command Line Tools: $(/usr/bin/xcode-select -p 2>/dev/null || echo not-installed)"
info "Unified-log scan: $([ "$DEEP_LOGS" = 1 ] && echo deep || echo fast)"
mark "boot-window: ${BOOT_UTC:-unavailable} epoch=${BOOT_EPOCH:-unavailable}"

# ---------------------------------------------------------------------------
# Keyboard/media/brightness
# ---------------------------------------------------------------------------
section "Keyboard, media keys and HUD"
case "$BOOT_ARGS" in
    *snap_i2c_fnkeys=0x13*|*snap_i2c_fnkeys=19*)
        result PASS "Brightness encoding is Consumer 0x0C/0x6F and 0x70" ;;
    *snap_i2c_fnkeys=*)
        result WARN "snap_i2c_fnkeys is set, but not the Consumer brightness encoding (expected 0x13)" ;;
    *)
        result FAIL "snap_i2c_fnkeys is absent; ASUS Fn-key translation is disabled" ;;
esac
capture log-keyboard /usr/bin/log show --last 20m --timezone UTC --style compact --info \
    --predicate 'eventMessage CONTAINS[c] "SnapI2CHID" OR eventMessage CONTAINS[c] "brightness HID" OR eventMessage CONTAINS[c] "ASUS EC" OR eventMessage CONTAINS[c] "ASUS host"'
filter_boot_log "$LOGS/log-keyboard.txt" "$LOGS/log-keyboard-boot.txt"
capture log-ksa /usr/bin/log show --last 40m --timezone UTC --style compact --info \
    --predicate 'process == "KeyboardSetupAssistant" OR process == "KeyboardSetup" OR eventMessage CONTAINS[c] "keyboardtype" OR eventMessage CONTAINS[c] "Keyboard Setup Assistant"'
filter_boot_log "$LOGS/log-ksa.txt" "$LOGS/log-ksa-boot.txt"
if grep -q 'ASUS EC ready' "$LOGS/log-keyboard-boot.txt" 2>/dev/null; then
    result PASS "ASUS EC keyboard/backlight init succeeded"
elif grep -q 'SnapI2CHIDKeyboard' "$LOGS/ioreg.txt" 2>/dev/null; then
    result PASS "SnapI2CHID keyboard service is published (boot I/O log may be outside unified log)"
else
    result FAIL "No ASUS keyboard service or EC-ready record found"
fi
if grep -q 'brightness HID' "$LOGS/log-keyboard-boot.txt" 2>/dev/null; then
    result PASS "Brightness events reached the macOS HID event system"
else
    result WARN "No brightness HID event in the last 20m; press F5/F6 and rerun"
fi
if grep -Eq '([[:space:]]|/)KeyboardSetupAssistant([[:space:]]|$)' "$LOGS/ps.txt" 2>/dev/null; then
    result FAIL "KeyboardSetupAssistant is still running for this boot"
elif [ "$DEEP_LOGS" = 1 ] && grep -Eq 'KeyboardSetupAssistant\[' "$LOGS/log-ksa-boot.txt" 2>/dev/null; then
    result FAIL "KeyboardSetupAssistant ran during this boot"
elif [ "$DEEP_LOGS" = 1 ]; then
    result PASS "KeyboardSetupAssistant did not run during this boot"
else
    result SKIP "KeyboardSetupAssistant is not running; historical boot scan needs X1E_VERIFY_DEEP_LOGS=1"
fi

# ---------------------------------------------------------------------------
# Apple Account readiness
# ---------------------------------------------------------------------------
section "Apple Account / activation readiness"
capture log-account /usr/bin/log show --last 20m --timezone UTC --style compact --info \
    --predicate 'process == "mobileactivationd" OR process == "x1e-absentd" OR process == "adid" OR process == "accountsd" OR process == "akd" OR process == "identityservicesd" OR process == "appleaccountd" OR process == "fairplaydeviceidentityd" OR process == "System Settings" OR subsystem BEGINSWITH "com.apple.AuthKit" OR subsystem CONTAINS[c] "AppleAccount" OR eventMessage CONTAINS[c] "mobileactivationd" OR eventMessage CONTAINS[c] "DeviceIdentity" OR eventMessage CONTAINS[c] "Anisette" OR eventMessage CONTAINS[c] "ADIProvisioningEnd" OR eventMessage CONTAINS[c] "AKAnisetteError"'
filter_boot_log "$LOGS/log-account.txt" "$LOGS/log-account-boot.txt"
capture log-bridge-job /bin/launchctl print system/com.apple.mobileactivationd
DENIED=0
case "$BOOT_ARGS" in
    *k27-deny-exec=*mobileactivationd*) DENIED=1 ;;
esac
if [ "$DENIED" = 1 ] && [ -x /usr/local/libexec/x1e-absentd ]; then
    result PASS "stock SEP-dependent mobileactivationd is replaced by the signed local bridge"
elif [ "$DENIED" = 1 ]; then
    result FAIL "mobileactivationd is denied but /usr/local/libexec/x1e-absentd is missing"
else
    result WARN "the stock mobileactivationd is allowed; it is expected to trap when SEP/OIC is unavailable"
fi
if echo "$BOOT_ARGS" | grep -q 'acm_fastsim=1'; then
    result PASS "acm_fastsim=1 is active"
else
    result WARN "acm_fastsim=1 is absent"
fi
REAL_ACT=0
ABSENT_ACT=0
BRIDGE_JOB_RUNNING=0
BRIDGE_READY=0
ACT_SEEN_RECENTLY=0
grep -E '(^|[[:space:]])/usr/libexec/mobileactivationd([[:space:]]|$)' "$LOGS/ps.txt" >/dev/null 2>&1 && REAL_ACT=1
grep -E '([[:space:]]|/)x1e-absentd([[:space:]]|$)' "$LOGS/ps.txt" >/dev/null 2>&1 && ABSENT_ACT=1
grep -q 'state = running' "$LOGS/log-bridge-job.txt" 2>/dev/null && BRIDGE_JOB_RUNNING=1
if [ -r /private/var/tmp/x1e-mobileactivationd-bridge.log ] &&
    grep -q 'listener ready' /private/var/tmp/x1e-mobileactivationd-bridge.log; then
    BRIDGE_READY=1
fi
grep -q 'Mobile Activation Startup' "$LOGS/log-account-boot.txt" 2>/dev/null && ACT_SEEN_RECENTLY=1
if [ "$DENIED" = 1 ] && { [ "$BRIDGE_READY" = 1 ] || [ "$ABSENT_ACT" = 1 ] || [ "$BRIDGE_JOB_RUNNING" = 1 ]; }; then
    result PASS "signed MobileActivation bridge is serving the launchd job"
elif [ "$REAL_ACT" = 1 ] && [ "$DENIED" = 0 ]; then
    result PASS "Real mobileactivationd process is running"
elif [ "$DENIED" = 0 ] && [ "$ACT_SEEN_RECENTLY" = 1 ]; then
    result PASS "Real mobileactivationd ran recently (on-demand process)"
elif [ "$DENIED" = 0 ]; then
    result WARN "mobileactivationd is allowed but on-demand/not running right now"
else
    result FAIL "mobileactivationd is unavailable"
fi
if grep -Eq '(^|[[:space:]])akd([[:space:]]|$)' "$LOGS/ps.txt" 2>/dev/null; then
    result PASS "akd is running"
else
    result WARN "akd is not running; authenticate once and rerun before collecting logs"
fi
if [ "$DEEP_LOGS" != 1 ]; then
    result WARN "Apple Account unified-log scan skipped; use X1E_VERIFY_DEEP_LOGS=1 for a live login capture"
elif [ "$DENIED" = 1 ] && grep -Eqi 'bootpolicy_get_oic:.*(SEP|Failed)|SEP command [0-9]+ returned|Failed to retrieve OIC' "$LOGS/log-account-boot.txt" 2>/dev/null; then
    result FAIL "stock mobileactivationd still ran and hit the SEP/OIC trap"
elif [ "$DENIED" = 0 ] && grep -Eqi 'bootpolicy_get_oic:.*(SEP|Failed)|SEP command [0-9]+ returned|Failed to retrieve OIC' "$LOGS/log-account-boot.txt" 2>/dev/null; then
    result WARN "stock mobileactivationd hit its expected SEP/OIC trap; install the signed local bridge"
elif grep -Eqi 'ADIProvisioningEnd.*-43004|AKAnisetteError.*-8004' "$LOGS/log-account-boot.txt" 2>/dev/null; then
    result FAIL "FairPlay/Anisette still reports -43004/-8004 in this boot"
elif grep -Eqi 'Could not find encrypted token key|continuation-key token is missing|AKAuthenticationError.*-7007' "$LOGS/log-account-boot.txt" 2>/dev/null; then
    result FAIL "Apple Account local token-key stage still fails (-7007)"
elif grep -Eq 'MobileActivation.ErrorDomain Code=-1' "$LOGS/log-account-boot.txt" 2>/dev/null; then
    result WARN "BAA/device attestation is unavailable on the local bridge (expected without SEP)"
elif grep -Eqi 'Authenticate|auth.*fail|AccountUpdate.*error|Password is bad' "$LOGS/log-account-boot.txt" 2>/dev/null; then
    result WARN "Apple Account logs contain an authentication failure; check the live login capture"
else
    result PASS "No FairPlay, Anisette or Apple Account token-key failure found for this boot"
fi

# ---------------------------------------------------------------------------
# CPU and GPU performance scaling
# ---------------------------------------------------------------------------
section "CPU and GPU performance scaling"
capture perf-sysctl /usr/sbin/sysctl \
    debug.x1e_cpufreq_gov \
    debug.x1e_cpufreq_clusters \
    debug.x1e_memlat \
    debug.x1e_memlat_status \
    debug.x1e_gpu_dcvs_target \
    debug.x1e_gpu_compute_boost \
    debug.x1e_gpu_fuse_info \
    debug.x1e_gpu_slumber_stats
CPU_GOV="$(sed -n 's/^debug\.x1e_cpufreq_gov: //p' "$LOGS/perf-sysctl.txt" 2>/dev/null | head -n 1)"
CPU_CLUSTERS="$(sed -n 's/^debug\.x1e_cpufreq_clusters: //p' "$LOGS/perf-sysctl.txt" 2>/dev/null | head -n 1)"
CPU_PROBE="$(grep -m1 '"X1ECpuFreqProbe" = ' "$LOGS/ioreg.txt" 2>/dev/null | sed -E 's/.*max=([0-9]+).*/\1/')"
MEMLAT_MODE="$(sed -n 's/^debug\.x1e_memlat: //p' "$LOGS/perf-sysctl.txt" 2>/dev/null | head -n 1)"
MEMLAT_STATUS="$(sed -n 's/^debug\.x1e_memlat_status: //p' "$LOGS/perf-sysctl.txt" 2>/dev/null | head -n 1)"
GPU_TARGET="$(sed -n 's/^debug\.x1e_gpu_dcvs_target: //p' "$LOGS/perf-sysctl.txt" 2>/dev/null | head -n 1)"
GPU_CBOOST="$(sed -n 's/^debug\.x1e_gpu_compute_boost: //p' "$LOGS/perf-sysctl.txt" 2>/dev/null | head -n 1)"
GPU_FUSE="$(sed -n 's/^debug\.x1e_gpu_fuse_info: //p' "$LOGS/perf-sysctl.txt" 2>/dev/null | head -n 1)"
GPU_EFF_MAX="$(printf '%s\n' "$GPU_FUSE" | sed -nE 's/.*(^| )effMax=([0-9]+).*/\2/p')"
info "CPU clusters: ${CPU_CLUSTERS:-unavailable}"
info "Memlat: mode=${MEMLAT_MODE:-unavailable} ${MEMLAT_STATUS:-unavailable}"
info "GPU: target=${GPU_TARGET:-unavailable}% computeBoost=${GPU_CBOOST:-0} fuse=${GPU_FUSE:-unavailable}"
if [ "${CPU_GOV:-0}" = 3 ] && [ "${CPU_PROBE:-0}" -ge 3417600 ]; then
    result PASS "CPU cluster DVFS is active and the 3.4176 GHz ceiling is available"
elif [ "${CPU_GOV:-0}" = 3 ]; then
    result WARN "CPU cluster DVFS is active, but the expected 3.4176 GHz ceiling could not be confirmed"
else
    result WARN "CPU cluster DVFS governor is not mode 3 (value: ${CPU_GOV:-unavailable})"
fi
if [ "${MEMLAT_MODE:-0}" != 0 ] && printf '%s\n' "$MEMLAT_STATUS" | grep -Eq '(^|[[:space:]])run=1([[:space:]]|$)'; then
    result PASS "CPUCP MEMLAT bandwidth/latency tuning is active"
else
    result WARN "CPUCP MEMLAT is inactive; memory-bandwidth-bound CPU/GPU workloads may underperform"
fi
if [ "${GPU_EFF_MAX:-0}" -ge 11 ]; then
    result PASS "Adreno GMU permits the full effective OPP range (effMax=${GPU_EFF_MAX}, 1250 MHz class)"
else
    result WARN "Adreno effective GPU ceiling is below the expected 1250 MHz class (effMax=${GPU_EFF_MAX:-unknown})"
fi
if [ "${GPU_CBOOST:-0}" -gt 0 ]; then
    result PASS "GPU compute load raises DCVS to OPP ${GPU_CBOOST}"
else
    result WARN "GPU compute boost is disabled; compute/benchmark load may ramp below maximum OPP"
fi

# ---------------------------------------------------------------------------
# Hardware video acceleration
# ---------------------------------------------------------------------------
section "Hardware video acceleration"
capture vtpv-status /usr/sbin/sysctl debug.x1e_vtpv_status debug.x1e_vpu_status
VIDEO_KERNEL=0
grep -q 'AppleVideoToolboxParavirtualizationDriver' "$LOGS/ioreg.txt" 2>/dev/null && VIDEO_KERNEL=1
if [ "$VIDEO_KERNEL" = 1 ]; then
    result PASS "AppleVideoToolboxParavirtualizationDriver is published"
else
    result FAIL "AppleVideoToolboxParavirtualizationDriver is absent"
fi
VIDEO_DAEMON=0
grep -E '(^|[[:space:]])(x1e-vt-encoderd|[^[:space:]]*/x1e-vt-encoderd)([[:space:]]|$)' "$LOGS/ps.txt" >/dev/null 2>&1 && VIDEO_DAEMON=1
if [ "$VIDEO_DAEMON" = 1 ]; then
    result PASS "x1e-vt-encoderd is running"
else
    result WARN "x1e-vt-encoderd is not running in this snapshot; play a local H.264/HEVC video and rerun from that desktop session"
fi
if [ -e /private/var/db/x1e-vtpv-dec-disabled ]; then
    result WARN "Hardware VideoToolbox decode is disabled by the crash-safety marker; software fallback only"
else
    result PASS "Hardware VideoToolbox decode is not marked disabled"
fi
VT_PROBE=""
if [ -x /usr/local/libexec/x1e-vt-probe ]; then
    VT_PROBE=/usr/local/libexec/x1e-vt-probe
elif /usr/bin/xcode-select -p >/dev/null 2>&1 && /usr/bin/xcrun --find clang >/dev/null 2>&1; then
    cat >"$TMP/vtprobe.c" <<'EOF'
#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
int main(void) {
    int h264 = VTIsHardwareDecodeSupported(kCMVideoCodecType_H264);
    int hevc = VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC);
    printf("H264=%d HEVC=%d\n", h264, hevc);
    return (h264 && hevc) ? 0 : 1;
}
EOF
    if /usr/bin/xcrun clang -O2 \
        -framework VideoToolbox -framework CoreMedia -framework CoreFoundation \
        "$TMP/vtprobe.c" -o "$TMP/x1e-vt-probe" >"$LOGS/vt-compile.txt" 2>&1; then
        VT_PROBE="$TMP/x1e-vt-probe"
    fi
fi
if [ -n "$VT_PROBE" ]; then
    "$VT_PROBE" >"$LOGS/vtprobe.txt" 2>&1
    if [ $? -eq 0 ]; then
        result PASS "VideoToolbox reports H.264/HEVC hardware decode: $(cat "$LOGS/vtprobe.txt")"
    else
        result WARN "VTIsHardwareDecodeSupported returned no hardware codec: $(cat "$LOGS/vtprobe.txt" 2>/dev/null); this probe is not definitive for a paravirtual decoder"
    fi
else
    result WARN "No CLT/VT probe binary; cannot call VTIsHardwareDecodeSupported. Rerun with /usr/local/libexec/x1e-vt-probe installed"
fi
if [ -r /var/log/x1e-vt-encoderd.log ]; then
    /usr/bin/tail -n 4000 /var/log/x1e-vt-encoderd.log >"$LOGS/vt-encoderd-log.txt" 2>&1
    /usr/bin/awk '
        /starting x1e-vt-encoderd/ { buf = "" }
        { buf = buf $0 "\n" }
        END { printf "%s", buf }
    ' "$LOGS/vt-encoderd-log.txt" >"$LOGS/vt-encoderd-boot.txt"
else
    : >"$LOGS/vt-encoderd-log.txt"
    : >"$LOGS/vt-encoderd-boot.txt"
fi
if grep -Eq '^debug\.x1e_vtpv_status:' "$LOGS/vtpv-status.txt" 2>/dev/null; then
    VTPV_STATUS="$(sed -n 's/^debug\.x1e_vtpv_status: //p' "$LOGS/vtpv-status.txt" | head -n 1)"
    VPU_STATUS="$(sed -n 's/^debug\.x1e_vpu_status: //p' "$LOGS/vtpv-status.txt" | head -n 1)"
    info "VTPV: ${VTPV_STATUS:-unavailable}"
    info "VPU:  ${VPU_STATUS:-unavailable}"
    VTPV_HOST="$(printf '%s\n' "$VTPV_STATUS" | sed -nE 's/.*(^| )host=([0-9]+).*/\2/p')"
    VTPV_DEC="$(printf '%s\n' "$VTPV_STATUS" | sed -nE 's/.*(^| )dec=([0-9]+).*/\2/p')"
    VTPV_FB="$(printf '%s\n' "$VTPV_STATUS" | sed -nE 's/.*(^| )fb=([0-9]+).*/\2/p')"
    VTPV_SURF="$(printf '%s\n' "$VTPV_STATUS" | sed -nE 's/.*(^| )surf=([0-9]+).*/\2/p')"
    VTPV_OPEN="$(printf '%s\n' "$VTPV_STATUS" | sed -nE 's/.*(^| )opens=([0-9]+).*/\2/p')"
    VPU_DEC_FRAMES="$(printf '%s\n' "$VPU_STATUS" | sed -nE 's/.*(^| )dec=([0-9]+).*/\2/p')"
    if [ "${VPU_DEC_FRAMES:-0}" -gt 0 ] || [ "${VTPV_SURF:-0}" -gt 0 ]; then
        result PASS "VPU33 hardware decode produced frames (VPU decodedFrames=${VPU_DEC_FRAMES:-0}, VTPV surfaces=${VTPV_SURF:-0})"
    elif [ "${VTPV_HOST:-0}" -gt 0 ] && [ "${VTPV_DEC:-0}" -gt 0 ]; then
        result WARN "VPU33 decoder session exists but no decoded frame was observed (opens=${VTPV_OPEN:-0}, surfaces=${VTPV_SURF:-0}); capture while playback is visibly active"
    elif [ "${VTPV_FB:-0}" -gt 0 ]; then
        result WARN "This snapshot is not during an active hardware-decoded video: VTPV host=${VTPV_HOST:-0}, fallbacks=${VTPV_FB:-0}, VPU decodedFrames=${VPU_DEC_FRAMES:-0}"
    else
        result SKIP "No active video playback was sampled; rerun while playing a local H.264/HEVC file"
    fi
else
    result WARN "VTPV/VPU sysctl telemetry is unavailable"
fi
VT_DEC_REQUESTS="$(grep -c ' +dec ' "$LOGS/vt-encoderd-boot.txt" 2>/dev/null || true)"
VT_DEC_DSTA="$(grep -c '\[x1e-vt-dec\] dsta' "$LOGS/vt-encoderd-boot.txt" 2>/dev/null || true)"
VT_DEC_DFRM="$(grep -c '\[x1e-vt-dec\] dfrm accepted' "$LOGS/vt-encoderd-boot.txt" 2>/dev/null || true)"
VT_DEC_DONE="$(grep -c '\[x1e-vt-dec\] decoded' "$LOGS/vt-encoderd-boot.txt" 2>/dev/null || true)"
if [ "${VT_DEC_REQUESTS:-0}" -gt 0 ]; then
    if [ "${VT_DEC_DONE:-0}" -gt 0 ]; then
        result PASS "x1e-vt-encoderd completed VPU decode work (requests=${VT_DEC_REQUESTS}, dsta=${VT_DEC_DSTA}, dfrm=${VT_DEC_DFRM}, decodedEvents=${VT_DEC_DONE})"
    elif [ "${VT_DEC_DSTA:-0}" -gt 0 ] && [ "${VT_DEC_DFRM:-0}" -gt 0 ]; then
        result WARN "decoder accepted frames but no VPU completion was logged (requests=${VT_DEC_REQUESTS}, dsta=${VT_DEC_DSTA}, dfrm=${VT_DEC_DFRM})"
    elif [ "${VT_DEC_DSTA:-0}" -gt 0 ]; then
        result FAIL "VPU decoder session started but no compressed frame reached it (requests=${VT_DEC_REQUESTS}, dsta=${VT_DEC_DSTA})"
    else
        result FAIL "VideoToolbox requested a paravirtual decoder, but x1e-vt-encoderd never started it (requests=${VT_DEC_REQUESTS})"
    fi
fi
capture_pipe log-video /usr/bin/log show --last 15m --timezone UTC --style compact --info \
    --predicate 'process == "x1e-vt-encoderd" OR process == "VTDecoderXPCService" OR process == "QuickTime Player" OR process == "AudiovisualThumb" OR eventMessage CONTAINS[c] "X1EVideoParavirt" OR eventMessage CONTAINS[c] "AppleVideoToolboxParavirtualizationUserClient" OR eventMessage CONTAINS[c] "failed MACF" OR eventMessage CONTAINS[c] "x1e-vpu" OR eventMessage CONTAINS[c] "VPU33" OR eventMessage CONTAINS[c] "UsingHardwareAcceleratedVideoDecoder" OR eventMessage CONTAINS[c] "nm_v2_batch_commit" OR eventMessage CONTAINS[c] "iosurface_unsupported"'
filter_boot_log "$LOGS/log-video.txt" "$LOGS/log-video-boot.txt"
if grep -q 'AppleVideoToolboxParavirtualizationUserClient failed MACF' "$LOGS/log-video-boot.txt" 2>/dev/null; then
    result FAIL "QuickTime/QuickLook media helper was denied VideoToolbox user-client access by MACF"
fi

# ---------------------------------------------------------------------------
# Bluetooth
# ---------------------------------------------------------------------------
section "Bluetooth"
capture bluetooth /usr/sbin/system_profiler SPBluetoothDataType -detailLevel full
capture bluetooth-ioreg /usr/sbin/ioreg -l -w0 -r -c IOBluetoothHCIController
# Keep the pre-crash calling convention.  These custom sysctls return text,
# not a packed binary structure; -b also made a driver read a suspect change
# immediately before the first observed hard reset.
capture bt-x1e-stats /usr/sbin/sysctl debug.x1e_bt_stats
capture bt-x1e-log /usr/sbin/sysctl debug.x1e_bt_log
capture bt-multi-adv /usr/bin/plutil -extract LE.SupportsMultipleAdvertising raw -o - /Library/Preferences/com.apple.MobileBluetooth.debug.plist
capture log-bluetooth /usr/bin/log show --last 10m --timezone UTC --style compact --info \
    --predicate 'process == "bluetoothd" AND (eventMessage CONTAINS[c] "status 712" OR eventMessage CONTAINS[c] "Overriding Multiple Advertising" OR eventMessage CONTAINS[c] "single advertising" OR eventMessage CONTAINS[c] "stackDidStart" OR eventMessage CONTAINS[c] "LinkKey" OR eventMessage CONTAINS[c] "LinkKeys" OR eventMessage CONTAINS[c] "CBMsgIdConnect" OR eventMessage CONTAINS[c] "CBMsgIdDisconnect" OR eventMessage CONTAINS[c] "ConnectDevice" OR eventMessage CONTAINS[c] "Pairing failed" OR eventMessage CONTAINS[c] "Failed to connect")'
filter_boot_log "$LOGS/log-bluetooth.txt" "$LOGS/log-bluetooth-boot.txt"
( /usr/bin/grep -c 'status 712' "$LOGS/log-bluetooth-boot.txt" 2>/dev/null || true ) >"$LOGS/bt-status712-count.txt"
if grep -q 'X1EBluetooth' "$LOGS/ioreg.txt" 2>/dev/null || grep -q 'IOBluetoothHCIController' "$LOGS/ioreg.txt" 2>/dev/null; then
    result PASS "Bluetooth HCI controller is published"
else
    result FAIL "Bluetooth HCI controller is not published"
fi
if grep -q 'bluetoothd' "$LOGS/ps.txt" 2>/dev/null; then
    result PASS "bluetoothd is running"
else
    result FAIL "bluetoothd is not running"
fi
if [ -x /usr/local/libexec/x1e-bluetool ] && launchctl print system/org.x1e.bluetool >/dev/null 2>&1; then
    result PASS "x1e-bluetool LaunchDaemon is active"
else
    result FAIL "x1e-bluetool is not installed or the LaunchDaemon is not active"
fi
if grep -Eq '^[[:space:]]*State:[[:space:]]*On([[:space:]]|$)' "$LOGS/bluetooth.txt" 2>/dev/null; then
    result PASS "Bluetooth controller reports State: On"
elif grep -Eq '^[[:space:]]*State:[[:space:]]*Off([[:space:]]|$)' "$LOGS/bluetooth.txt" 2>/dev/null; then
    result FAIL "Bluetooth controller reports State: Off"
else
    result WARN "Bluetooth controller power state could not be determined"
fi
BT_ADDRESS_OK=0
if grep -Eq '^[[:space:]]*Address:[[:space:]]*[0-9A-Fa-f]{2}([:-][0-9A-Fa-f]{2}){5}' "$LOGS/bluetooth.txt" 2>/dev/null; then
    BT_ADDRESS_OK=1
    result PASS "Bluetooth controller reports a valid address"
else
    result FAIL "Bluetooth controller address is NULL or missing"
fi
if [ "$DEEP_LOGS" != 1 ]; then
    result SKIP "Bluetooth unified-log failure scan skipped in fast mode"
elif grep -Eq 'Stack is not ready|Returning bluetooth power state: deadbeef|Daemon central manager isn.t powered on|state is "(Unknown|Unsupported)"' "$LOGS/log-bluetooth-boot.txt" 2>/dev/null; then
    if grep -Eq '^[[:space:]]*State:[[:space:]]*On([[:space:]]|$)' "$LOGS/bluetooth.txt" 2>/dev/null && [ "$BT_ADDRESS_OK" = 1 ]; then
        result PASS "Bluetooth controller is initialized (startup log keywords are stale)"
    else
        result FAIL "Bluetooth HCI is published, but controller power-up/initialization has not completed"
    fi
elif grep -Eqi 'CRITICAL|firmware.*fail|download.*fail' "$LOGS/log-bluetooth-boot.txt" 2>/dev/null; then
    result WARN "Bluetooth logs contain a failure; see bundle"
else
    result PASS "No Bluetooth failure keyword in the last 10m"
fi
if grep -qx 'false' "$LOGS/bt-multi-adv.txt" 2>/dev/null; then
    result PASS "Bluetooth LE multi-instance advertising is disabled for WCN7850"
else
    result FAIL "WCN7850 will loop on unsupported Apple multi-instance LE advertising"
fi
if [ "$DEEP_LOGS" != 1 ]; then
    result SKIP "bluetoothd override log check needs X1E_VERIFY_DEEP_LOGS=1"
elif grep -q 'Overriding Multiple Advertising support - disabled' "$LOGS/log-bluetooth-boot.txt" 2>/dev/null &&
   grep -q 'Using a single advertising instance' "$LOGS/log-bluetooth-boot.txt" 2>/dev/null; then
    result PASS "bluetoothd accepted the single-instance advertising override"
else
    result FAIL "bluetoothd did not report the single-instance advertising override"
fi
BT_712_COUNT="$(cat "$LOGS/bt-status712-count.txt" 2>/dev/null || echo 0)"
if [ "$DEEP_LOGS" != 1 ]; then
    result SKIP "Bluetooth STATUS 712 log check needs X1E_VERIFY_DEEP_LOGS=1"
elif [ "${BT_712_COUNT:-0}" = 0 ]; then
    result PASS "No Bluetooth STATUS 712 failures in this boot"
else
    result FAIL "Bluetooth logged ${BT_712_COUNT} STATUS 712 failure(s) in this boot"
fi
if [ "$DEEP_LOGS" != 1 ]; then
    result SKIP "Bluetooth Connect/Pair log check needs X1E_VERIFY_DEEP_LOGS=1"
elif grep -Eqi 'Pairing failed|Failed to connect' "$LOGS/log-bluetooth-boot.txt" 2>/dev/null; then
    result FAIL "Bluetooth connect/pair failure was recorded in this boot"
elif grep -Eq 'CBMsgIdConnect|ConnectDevice|LinkKeyNotification|LinkKeyRequest' "$LOGS/log-bluetooth-boot.txt" 2>/dev/null; then
    result PASS "Bluetooth connect/pair activity was recorded in this boot"
else
    result WARN "No Bluetooth Connect/Pair request was captured; perform pair -> disconnect -> reconnect while logging"
fi

# ---------------------------------------------------------------------------
# Wi-Fi, WPA and AWDL/AirDrop
# ---------------------------------------------------------------------------
section "Wi-Fi, WPA and AWDL/AirDrop"
capture wifi-hw /usr/sbin/networksetup -listallhardwareports
capture wifi-en0 /sbin/ifconfig en0
capture wifi-summary /usr/sbin/ipconfig getsummary en0
capture wifi-networksetup /usr/sbin/networksetup -getairportnetwork en0
capture wifi-profiler /usr/sbin/system_profiler SPAirPortDataType -detailLevel full
capture wifi-awdl /sbin/ifconfig awdl0
capture wifi-log /usr/bin/log show --last 10m --style compact --info \
    --predicate 'process == "airportd" OR process == "sharingd" OR eventMessage CONTAINS[c] "AWDL" OR eventMessage CONTAINS[c] "airdrop" OR eventMessage CONTAINS[c] "x1e-wifi"'
EN0=0
grep -Eq 'inet [[:digit:]]+' "$LOGS/wifi-en0.txt" 2>/dev/null && EN0=1
if [ "$EN0" = 1 ]; then
    result PASS "en0 is up and has an IPv4 address"
else
    result FAIL "en0 has no IPv4 address"
fi
WIFI_LINK=0
WIFI_SECURITY=""
WIFI_DHCP_STATE=""
if [ -r "$LOGS/wifi-summary.txt" ]; then
    grep -Eq '^[[:space:]]*LinkStatusActive[[:space:]]*:[[:space:]]*TRUE' "$LOGS/wifi-summary.txt" 2>/dev/null && WIFI_LINK=1
    WIFI_SECURITY="$(sed -nE 's/^[[:space:]]*Security[[:space:]]*:[[:space:]]*(.*)$/\1/p' "$LOGS/wifi-summary.txt" 2>/dev/null | head -n 1)"
    WIFI_DHCP_STATE="$(sed -nE 's/^[[:space:]]*State[[:space:]]*:[[:space:]]*(.*)$/\1/p' "$LOGS/wifi-summary.txt" 2>/dev/null | head -n 1)"
fi
if [ "$WIFI_LINK" = 1 ]; then
    result PASS "Wi-Fi is associated (DHCP state: ${WIFI_DHCP_STATE:-unknown}, Security: ${WIFI_SECURITY:-unknown})"
elif [ "$EN0" = 1 ]; then
    result WARN "en0 has an IPv4 address, but ipconfig does not report an active Wi-Fi link"
else
    result FAIL "Wi-Fi is not associated"
fi
if [ -r "$LOGS/wifi-networksetup.txt" ] && grep -q 'not associated' "$LOGS/wifi-networksetup.txt" 2>/dev/null; then
    info "Legacy networksetup airport API is unavailable on this driver; using ipconfig getsummary instead."
fi
if [ -r "$LOGS/wifi-awdl.txt" ] && grep -q 'flags=' "$LOGS/wifi-awdl.txt" 2>/dev/null; then
    if echo "$BOOT_ARGS" | grep -Eq '(^|[[:space:]])(x1e-awdl|awdl)=1([[:space:]]|$)'; then
        result PASS "awdl0 exists and AWDL is enabled by boot argument"
    else
        result FAIL "awdl0 exists but neither x1e-awdl=1 nor awdl=1 is present"
    fi
else
    result FAIL "awdl0 is absent (AirDrop/AWDL unavailable)"
fi
if echo "$BOOT_ARGS" | grep -q 'x1e-bt-coex=1'; then
    result PASS "Wi-Fi/Bluetooth coexistence is enabled"
elif ! echo "$BOOT_ARGS" | grep -q 'x1e-bt-coex=0'; then
    result PASS "Wi-Fi/Bluetooth coexistence is enabled by default"
else
    result WARN "x1e-bt-coex=0 disables Wi-Fi/Bluetooth coexistence"
fi

# ---------------------------------------------------------------------------
# Battery, charge limit and SMC
# ---------------------------------------------------------------------------
section "Battery, charge limit and SMC"
capture pmset /usr/bin/pmset -g batt
capture power /usr/sbin/system_profiler SPPowerDataType
capture battery /usr/sbin/ioreg -r -c AppleSmartBattery -l -w0
capture battery-full /usr/sbin/ioreg -r -c AppleSmartBatteryPack -l -w0
if grep -q 'AppleSmartBattery' "$LOGS/battery.txt" 2>/dev/null; then
    result PASS "AppleSmartBattery is present"
    info "Battery: $(grep -E 'CurrentCapacity|MaxCapacity|CycleCount|DesignCapacity|Temperature' "$LOGS/battery.txt" 2>/dev/null | tr '\n' ' ')"
else
    result FAIL "AppleSmartBattery is absent"
fi
if grep -q 'ShipChargeLimit' "$LOGS/battery.txt" 2>/dev/null; then
    result PASS "ShipChargeLimitData is published"
else
    result WARN "ShipChargeLimitData is absent; charge-limit control may not be active"
fi
if grep -Eq 'debug\.x1e_(batt|smc)' "$LOGS/sysctl-x1e.txt" 2>/dev/null || grep -q 'X1EAppleSMC' "$LOGS/ioreg.txt" 2>/dev/null; then
    result PASS "X1E battery/SMC controls are present"
else
    result WARN "No X1E battery/SMC control property found"
fi
if [ -d /var/db/powerlog ] && [ -r /var/db/powerlog ]; then
    result PASS "PowerLog data is readable"
else
    result WARN "PowerLog data is absent or not readable"
fi

# ---------------------------------------------------------------------------
# USB / TF
# ---------------------------------------------------------------------------
section "USB, USB-C and card readers"
capture usb-ioreg /usr/sbin/ioreg -l -w0 -p IOUSB
capture usb-x1e-log /usr/bin/log show --last 20m --style compact --info --debug \
    --predicate 'eventMessage CONTAINS[c] "[x1e-usb]"'
capture usb-host-log /usr/bin/log show --last 20m --timezone UTC --style compact --info --debug \
    --predicate 'subsystem == "com.apple.usb" AND (eventMessage CONTAINS[c] "X1EUsbXhci" OR eventMessage CONTAINS[c] "usb-host-tf")'
filter_boot_log "$LOGS/usb-host-log.txt" "$LOGS/usb-host-log-boot.txt"
capture disks /usr/sbin/diskutil list
if grep -q 'X1EUsbXhci' "$LOGS/ioreg.txt" 2>/dev/null || grep -q 'AppleUSBXHCI' "$LOGS/ioreg.txt" 2>/dev/null; then
    result PASS "USB xHCI controller is present"
else
    result FAIL "USB xHCI controller is not present"
fi
USB_XHCI_CTRLS="$(grep -Ec '\+-o X1EUsbXhci@' "$LOGS/usb-ioreg.txt" 2>/dev/null || true)"
info "Started X1E xHCI controllers: ${USB_XHCI_CTRLS:-0} (expected 4)"
if [ "${USB_XHCI_CTRLS:-0}" -ge 4 ]; then
    result PASS "All four ASUS X1E xHCI controllers started"
else
    result WARN "Only ${USB_XHCI_CTRLS:-0}/4 X1E xHCI controllers started; TF may be unavailable"
fi
USB_DEVICES="$(grep -Ec '"USB Product Name"|"idVendor" =|"idProduct" =' "$LOGS/usb-ioreg.txt" 2>/dev/null || true)"
info "USB product/vendor records: ${USB_DEVICES:-0}"
if grep -q '"X1EAsusTfRails" = "ready"' "$LOGS/ioreg.txt" 2>/dev/null &&
   grep -q '"X1EAsusTfRedriver" = "ready"' "$LOGS/ioreg.txt" 2>/dev/null; then
    result PASS "ASUS TF PMIC rails were enabled and PTN3222 reset was released"
else
    result FAIL "ASUS TF PTN3222 rails/reset were not reported ready"
fi
XHCI_FAILURES="$(grep -Ec 'command failure|host controller was not halted|Host System Error' "$LOGS/usb-host-log-boot.txt" 2>/dev/null || true)"
if [ "$DEEP_LOGS" != 1 ]; then
    result SKIP "xHCI recovery-log scan skipped in fast mode"
elif [ "${XHCI_FAILURES:-0}" -eq 0 ]; then
    result PASS "No xHCI command/HSE recovery failures in this boot"
else
    result FAIL "xHCI logged ${XHCI_FAILURES} command/HSE recovery failure(s) in this boot"
fi
USB_READER_ENUM=0
if grep -q '"idVendor" = 1507' "$LOGS/usb-ioreg.txt" 2>/dev/null &&
   grep -q '"idProduct" = 1889' "$LOGS/usb-ioreg.txt" 2>/dev/null; then
    USB_READER_ENUM=1
fi
REMOVABLE_DISK=0
if grep -Eq '^/dev/disk([3-9]|[1-9][0-9]+)' "$LOGS/disks.txt" 2>/dev/null; then
    REMOVABLE_DISK=1
fi
if [ "$USB_READER_ENUM" = 1 ] && [ "$REMOVABLE_DISK" = 1 ]; then
    result PASS "Genesys 1507:1889 TF reader enumerated and exposed an additional disk"
elif [ "$USB_READER_ENUM" = 1 ]; then
    result FAIL "Genesys 1507:1889 TF reader enumerated, but no removable media disk appeared"
elif grep -q '"UsbEnumerationState" = 1' "$LOGS/usb-ioreg.txt" 2>/dev/null; then
    result FAIL "The USB2 TF controller has an unnamed partially-enumerated device (state=1), but Genesys 1507:1889 descriptors did not complete"
else
    # Do not match the root IOKitDiagnostics dictionary: its class table
    # contains strings such as IOPortTransportStateSD on every boot.
    result FAIL "The internal ASUS Genesys 1507:1889 TF card reader did not enumerate over USB"
fi

# ---------------------------------------------------------------------------
# Audio, camera, display and HUD
# ---------------------------------------------------------------------------
section "Audio, camera and display"
capture audio /usr/sbin/system_profiler SPAudioDataType -detailLevel full
capture audio-sysctl /usr/sbin/sysctl debug.x1e_audio_status debug.x1e_audio_ctrl
capture audio-log /usr/bin/log show --last 20m --style compact --info \
    --predicate 'process == "coreaudiod" OR eventMessage CONTAINS[c] "X1EAudio" OR eventMessage CONTAINS[c] "x1e-audio"'
( /usr/bin/grep -c 'HALS_IOThread.mm:.*Failed to start the workgroup' "$LOGS/audio-log.txt" 2>/dev/null || true ) \
    >"$LOGS/audio-workgroup-failures.txt"
capture camera-ioreg /usr/sbin/ioreg -l -w0 -r -n X1ECamera
capture camera-sysctl /usr/sbin/sysctl debug.x1e_camera debug.x1e_camera_status debug.x1e_camera_stream
capture displays /usr/sbin/system_profiler SPDisplaysDataType -detailLevel full
capture display-ioreg /usr/sbin/ioreg -l -w0 -r -c IOMobileFramebufferLegacy
capture external-display-ioreg /usr/sbin/ioreg -l -w0 -r -c AppleParavirtDisplay
capture dp-sysctl /usr/sbin/sysctl debug.x1e_dp0_status debug.x1e_dp0_port debug.x1e_dp0_changes \
    debug.x1e_dp0_auto debug.x1e_dp0_edid debug.x1e_typec_status
capture dp-log /bin/cat /var/log/x1e-dp0.log
capture hdmi-log /usr/bin/log show --last 20m --style compact --info --debug \
    --predicate 'eventMessage CONTAINS[c] "[x1e-hdmi]"'
capture display-ready-log /bin/cat /var/log/x1e-display-ready.log
capture builtin-modes /usr/local/libexec/x1e-builtin-display --list
if grep -q 'ASUS Vivobook S 15' "$LOGS/audio.txt" 2>/dev/null || grep -Eq 'Output|Input' "$LOGS/audio.txt" 2>/dev/null; then
    result PASS "CoreAudio device is visible"
else
    result FAIL "CoreAudio device is not visible"
fi
if grep -Eq 'self-test[^[:cntrl:]]*mic\(ok=1[^[:cntrl:]]*(peak=0 mean=0 nz=0|pk=0,mn=0,nz=0)\)' "$LOGS/audio-log.txt" 2>/dev/null ||
   grep -Eq 'mic\(ok=1[^[:cntrl:]]*(peak=0 mean=0 nz=0|pk=0,mn=0,nz=0)\)' "$LOGS/audio-sysctl.txt" 2>/dev/null; then
    result FAIL "Microphone capture graph starts, but every captured sample is digital zero"
elif grep -Eq 'self-test[^[:cntrl:]]*mic\(ok=1[^[:cntrl:]]*nz=[1-9]' "$LOGS/audio-log.txt" 2>/dev/null ||
     grep -Eq 'mic\(ok=1[^[:cntrl:]]*nz=[1-9]' "$LOGS/audio-sysctl.txt" 2>/dev/null; then
    result PASS "Microphone capture produced non-zero samples"
elif grep -q 'mic(ok=0' "$LOGS/audio-sysctl.txt" 2>/dev/null; then
    result FAIL "Microphone AudioReach graph is not ready"
else
    result WARN "Microphone capture activity was not present in this snapshot"
fi
if grep -Eq 'pcmNZ=[1-9][0-9]*' "$LOGS/audio-sysctl.txt" 2>/dev/null; then
    result PASS "AudioReach speaker path consumed non-zero PCM data"
else
    result WARN "No non-zero speaker PCM activity was sampled; play audio and rerun during playback"
fi
AUDIO_WORKGROUP_FAILURES="$(cat "$LOGS/audio-workgroup-failures.txt" 2>/dev/null || echo 0)"
if [ "$DEEP_LOGS" != 1 ]; then
    result SKIP "CoreAudio workgroup log scan skipped in fast mode"
elif [ "${AUDIO_WORKGROUP_FAILURES:-0}" = 0 ]; then
    result PASS "CoreAudio IO workgroup started without HALS_IOThread errors"
else
    result WARN "CoreAudio logged ${AUDIO_WORKGROUP_FAILURES} HALS_IOThread workgroup failures; confirm audible playback during a video"
fi
if grep -Eqi 'Headphone|Headset|Jack' "$LOGS/audio.txt" 2>/dev/null; then
    result PASS "Headphone/headset audio route is visible"
else
    result WARN "No headphone/headset route detected (insert a headset and rerun if present)"
fi
if grep -q 'X1ECamera' "$LOGS/ioreg.txt" 2>/dev/null; then
    result PASS "X1ECamera service is present"
else
    result FAIL "X1ECamera service is absent"
fi
BUILTIN_DISPLAY=0
if grep -q 'AppleParavirtDisplay' "$LOGS/display-ioreg.txt" "$LOGS/ioreg.txt" 2>/dev/null; then
    BUILTIN_DISPLAY=1
fi
if [ "$BUILTIN_DISPLAY" = 1 ]; then
    DISPLAY_WIDTH="$(sed -nE 's/.*"DisplayWidth" = ([0-9]+).*/\1/p' "$LOGS/display-ioreg.txt" 2>/dev/null | head -n 1)"
    DISPLAY_HEIGHT="$(sed -nE 's/.*"DisplayHeight" = ([0-9]+).*/\1/p' "$LOGS/display-ioreg.txt" 2>/dev/null | head -n 1)"
    if [ -n "$DISPLAY_WIDTH" ] && [ -n "$DISPLAY_HEIGHT" ]; then
        result PASS "Built-in display framebuffer is active (${DISPLAY_WIDTH}x${DISPLAY_HEIGHT})"
    else
        result PASS "Built-in display framebuffer is active"
    fi
else
    result FAIL "No built-in display framebuffer was found"
fi
if [ -s "$LOGS/builtin-modes.txt" ] && grep -q '^mode ' "$LOGS/builtin-modes.txt" 2>/dev/null; then
    if grep -Eq '^mode 1920x1080([[:space:]]|$)' "$LOGS/builtin-modes.txt" 2>/dev/null; then
        result FAIL "1920x1080 is still exposed in the macOS display mode list"
    else
        result PASS "1920x1080 is absent from the macOS display mode list"
    fi
    if grep -Eq '^mode 2048x1152([[:space:]]|$)|^mode 2304x1296([[:space:]]|$)' "$LOGS/builtin-modes.txt" 2>/dev/null; then
        result FAIL "Unneeded 2048x1152 or 2304x1296 mode is still exposed"
    else
        result PASS "2048x1152 and 2304x1296 raw modes are absent"
    fi
    if grep -Eq '^mode 1440x810([[:space:]]|$)' "$LOGS/builtin-modes.txt" 2>/dev/null &&
       grep -Eq '^mode 1600x900 backing=3200x1800([[:space:]]|$)' "$LOGS/builtin-modes.txt" 2>/dev/null &&
       grep -Eq '^mode 2880x1620([[:space:]]|$)' "$LOGS/builtin-modes.txt" 2>/dev/null; then
        result PASS "Required 1440x810 2x, 1600x900 2x, and 2880x1620 native 1x modes are present"
    else
        result FAIL "One of the required 1440x810, 1600x900, or 2880x1620 display modes is missing"
    fi
    unexpected_modes=$(grep -E '^mode ' "$LOGS/builtin-modes.txt" 2>/dev/null |
        grep -Ev '^mode (1440x810|1600x900|2880x1620)([[:space:]]|$)' || true)
    if [ -z "$unexpected_modes" ]; then
        result PASS "Only 1440x810 2x, 1600x900 2x, and native 2880x1620 1x modes are exposed"
    else
        result FAIL "Unexpected display modes are exposed: $(echo "$unexpected_modes" | awk '{print $2}' | tr '\n' ' ')"
    fi
else
    result SKIP "Could not enumerate CoreGraphics display modes"
fi
if grep -Eq '"X1EExternalFetch" = Yes' "$LOGS/external-display-ioreg.txt" 2>/dev/null; then
    result PASS "External DisplayPort/HDMI scanout is active"
elif grep -Eq '"X1EExternalOnline" = Yes' "$LOGS/external-display-ioreg.txt" 2>/dev/null; then
    result FAIL "External display was detected online, but the external DPU scanout is not active"
else
    result SKIP "No fetched external DisplayPort/HDMI display is currently attached"
fi
DP_PORT_VALUE="$(sed -n 's/^debug\.x1e_dp0_port: //p' "$LOGS/dp-sysctl.txt" 2>/dev/null | head -n 1)"
DP_CONNECTOR=""
case "$DP_PORT_VALUE" in
    ''|*[!0-9]*) ;;
    *) DP_CONNECTOR=$((DP_PORT_VALUE & 255)) ;;
esac
if grep -q '"X1EAsusHdmiMonitor" = Yes' "$LOGS/ioreg.txt" "$LOGS/display-ioreg.txt" 2>/dev/null; then
    if grep -q '"X1EAsusHdmiHpd" = Yes' "$LOGS/ioreg.txt" "$LOGS/display-ioreg.txt" 2>/dev/null; then
        if grep -Eq '"X1EExternalFetch" = Yes' "$LOGS/external-display-ioreg.txt" 2>/dev/null; then
            result PASS "ASUS HDMI PS185HDM HPD is high and external scanout is active"
        else
            result FAIL "ASUS HDMI PS185HDM HPD is high, but no external scanout is active"
        fi
    else
        result SKIP "ASUS HDMI monitor is running, but HPD is low (no HDMI display attached)"
    fi
else
    result FAIL "ASUS HDMI HPD monitor did not start; DP2 output is unavailable"
fi

# ---------------------------------------------------------------------------
# Ambient light / true tone
# ---------------------------------------------------------------------------
section "Automatic brightness / True Tone"
capture als-ioreg /usr/sbin/ioreg -l -w0 -r -n X1EAmbientLightDevice
capture als-service /usr/sbin/ioreg -l -w0 -r -n X1EAmbientLightService
capture log-als /usr/bin/log show --last 15m --style compact --info --debug \
    --predicate 'eventMessage CONTAINS[c] "x1e-als" OR eventMessage CONTAINS[c] "X1EAmbientLight"'
if grep -q 'src=tcs3701_hw' "$LOGS/log-als.txt" 2>/dev/null; then
    result PASS "Ambient-light samples are arriving from hardware"
elif grep -q 'X1EAmbientLight' "$LOGS/als-ioreg.txt" "$LOGS/als-service.txt" 2>/dev/null; then
    result SKIP "ALS service is present, but no compatible hardware sample source is active; auto-brightness/True Tone is not available"
else
    result SKIP "No ALS hardware service or activity was found"
fi

# ---------------------------------------------------------------------------
# NPU/CDSP, USB4/Thunderbolt, sleep, RTC and fan
# ---------------------------------------------------------------------------
section "NPU/CDSP"
capture npu-ps /bin/ps axww -o pid=,command=
capture npu-stats /usr/sbin/sysctl debug.x1e_cdsp_pas debug.x1e_cdsp_pas_status debug.x1e_cdsp_fw debug.x1e_cdsp_stats
capture npu-runstats /bin/cat /var/run/x1e-npud.stats
if [ -x /usr/local/bin/x1e-ane-stat ]; then
    capture npu-ane-stat /usr/local/bin/x1e-ane-stat --json
fi
if grep -q 'X1ECdspNpu' "$LOGS/ioreg.txt" 2>/dev/null; then
    if [ -s "$LOGS/npu-ane-stat.txt" ] &&
       grep -Eq '"online"[[:space:]]*:[[:space:]]*true' "$LOGS/npu-ane-stat.txt" 2>/dev/null &&
       grep -Eq '"hmx_ready"[[:space:]]*:[[:space:]]*1' "$LOGS/npu-ane-stat.txt" 2>/dev/null; then
        result PASS "X1ECdspNpu is loaded and x1e-npud reports the NPU online"
    elif [ -s "$LOGS/npu-stats.txt" ] &&
         grep -q 'stage=11' "$LOGS/npu-stats.txt" 2>/dev/null &&
         grep -q 'glinkUp=1' "$LOGS/npu-stats.txt" 2>/dev/null &&
         grep -q 'rootPdStage=5' "$LOGS/npu-stats.txt" 2>/dev/null; then
        result WARN "CDSP transport and RootPD are ready, but x1e-npud is offline or has not reached online/HMX"
    else
        result PASS "X1ECdspNpu is loaded (inert until PAS bring-up or x1e-npud is requested)"
    fi
elif grep -Eq '(^|[[:space:]])(x1e-aned|x1e_npud|x1e_npu_bench)([[:space:]]|$)' "$LOGS/npu-ps.txt" 2>/dev/null; then
    result WARN "An NPU daemon is running, but X1ECdspNpu was not found in the IORegistry snapshot"
else
    result FAIL "X1ECdspNpu is not loaded in this build"
fi

section "USB4 / Thunderbolt"
capture usb4-status /usr/sbin/sysctl debug.x1e_usb4_status
capture thunder /usr/sbin/system_profiler SPThunderboltDataType -detailLevel full
capture thunder-ioreg /usr/sbin/ioreg -l -w0 -p IOThunderbolt
if grep -q 'boot_mask=0x3' "$LOGS/usb4-status.txt" 2>/dev/null; then
    if [ -s "$LOGS/thunder-ioreg.txt" ] && grep -q 'IOThunderbolt' "$LOGS/thunder-ioreg.txt" 2>/dev/null; then
        result PASS "ASUS USB4/TB4 ports 0/1 are enabled by default and the tunnel service is present"
    else
        result FAIL "ASUS USB4/TB4 mask is enabled, but the Thunderbolt tunnel service is absent"
    fi
elif grep -q 'X1EUsb4' "$LOGS/ioreg.txt" 2>/dev/null; then
    result SKIP "X1EUsb4 is loaded but USB4 Port 0/1 are disabled in this boot"
else
    result FAIL "X1EUsb4 is not present in this kernel collection"
fi

section "Sleep, RTC and power management"
capture pmset-settings /usr/bin/pmset -g
capture pmset-assertions /usr/bin/pmset -g assertions
capture power-io /usr/sbin/ioreg -r -c IOPMrootDomain -d1 -l
if echo "$BOOT_ARGS" | grep -q 'x1e-sleep=1'; then
    result PASS "x1e-sleep=1 is enabled"
else
    result FAIL "x1e-sleep=1 is absent; suspend-to-idle is not enabled"
fi
if echo "$BOOT_ARGS" | grep -q 'idle-psci=0'; then
    result PASS "idle-psci=0 keeps secondary CPUs IPI-wakeable"
else
    result FAIL "idle-psci=0 is absent; secondary CPUs may not park for s2idle"
fi
capture boot-wdog /usr/sbin/sysctl debug.x1e_boot_wdog debug.x1e_hw_wdog debug.x1e_hb_wdog
capture x1e-sleep /usr/sbin/sysctl machdep.x1e_sleep
info "s2idle telemetry: $(/usr/sbin/sysctl -n machdep.x1e_sleep 2>/dev/null)"
info "RTC/system time: $(/bin/date -u 2>/dev/null)"
info "Boot time: $(/usr/sbin/sysctl -n kern.boottime 2>/dev/null)"
result WARN "Cross-boot RTC persistence requires a cold-boot check; run a lid close/open cycle for sleep/wake telemetry"

section "ASUS fan and EC"
capture_pipe fan-sysctl /bin/bash -c '
    for sample in 1 2 3 4 5; do
        printf "=== sample %s ===\n" "$sample"
        /usr/sbin/sysctl debug.x1e_ec_fans debug.x1e_fan1_rpm debug.x1e_fan2_rpm \
            debug.x1e_tsens_max_mc debug.x1e_tsens
        [ "$sample" = 5 ] || sleep 1
    done'
FAN1="$(awk '/^debug\.x1e_fan1_rpm:/ {v=$2; if (v ~ /^[0-9]+$/) good=v}
              END {if (good != "") print good}' "$LOGS/fan-sysctl.txt" 2>/dev/null)"
FAN2="$(awk '/^debug\.x1e_fan2_rpm:/ {v=$2; if (v ~ /^[0-9]+$/) good=v}
              END {if (good != "") print good}' "$LOGS/fan-sysctl.txt" 2>/dev/null)"
TEMP_MC="$(sed -n 's/^debug\.x1e_tsens_max_mc: //p' "$LOGS/fan-sysctl.txt" 2>/dev/null | head -n 1)"
[ -z "$TEMP_MC" ] || info "SoC maximum temperature: ${TEMP_MC} mC"
case "${FAN1:-}" in
    ''|*[!0-9]*) FAN1_OK=0 ;;
    *) FAN1_OK=1 ;;
esac
case "${FAN2:-}" in
    ''|*[!0-9]*) FAN2_OK=0 ;;
    *) FAN2_OK=1 ;;
esac
if grep -q 'debug\.x1e_ec_fans:.*valid=0x3' "$LOGS/fan-sysctl.txt" 2>/dev/null &&
   [ "$FAN1_OK" = 1 ] && [ "$FAN2_OK" = 1 ]; then
    result PASS "ASUS EC reports both fan tachometers (fan1=${FAN1} RPM, fan2=${FAN2} RPM)"
elif grep -q 'debug\.x1e_ec_fans:.*enabled=0' "$LOGS/fan-sysctl.txt" 2>/dev/null; then
    result WARN "ASUS EC fan polling is disabled by x1e-ec-fans=0"
elif grep -q 'X1EAsusECState' "$LOGS/ioreg.txt" 2>/dev/null; then
    result WARN "ASUS EC telemetry driver is present, but both fan readings are not valid yet"
else
    result FAIL "No ASUS EC fan telemetry is present in this kernel collection"
fi

# ---------------------------------------------------------------------------
# Recent app crashes and service logs
# ---------------------------------------------------------------------------
section "Recent crashes"
capture crashes /bin/bash -c 'ls -lt "$HOME/Library/Logs/DiagnosticReports" /Library/Logs/DiagnosticReports 2>/dev/null | head -n 120'
if grep -Eqi 'WorkBuddy|Weather|Photos|WindowServer|akd|mobileactivationd' "$LOGS/crashes.txt" 2>/dev/null; then
    result WARN "Recent crash reports mention one of the tracked services"
else
    result PASS "No tracked crash report found"
fi

section "Targeted unified logs"
log_show log-mobileactivationd 'process == "mobileactivationd" OR process == "akd" OR process == "identityservicesd" OR process == "appleaccountd"'
log_show log-x1e 'eventMessage CONTAINS[c] "x1e" OR process CONTAINS[c] "x1e" OR process CONTAINS[c] "X1E"'
log_show log-bluetooth-wifi '(process == "sharingd" AND (eventMessage CONTAINS[c] "AirDrop" OR eventMessage CONTAINS[c] "failed")) OR (process == "airportd" AND (eventMessage CONTAINS[c] "AWDL" OR eventMessage CONTAINS[c] "failed" OR eventMessage CONTAINS[c] "error")) OR (process == "bluetoothd" AND (eventMessage CONTAINS[c] "Pairing failed" OR eventMessage CONTAINS[c] "Failed to connect" OR eventMessage CONTAINS[c] "LinkKey"))'
log_show log-video 'process == "x1e-vt-encoderd" OR process == "QuickTime Player" OR process == "AudiovisualThumb" OR eventMessage CONTAINS[c] "X1EVideo" OR eventMessage CONTAINS[c] "VPU33" OR eventMessage CONTAINS[c] "VideoToolbox" OR eventMessage CONTAINS[c] "failed MACF" OR eventMessage CONTAINS[c] "nm_v2_batch_commit" OR eventMessage CONTAINS[c] "iosurface_unsupported"'

section "Summary"
mark "summary"
info "PASS=$PASS  FAIL=$FAIL  WARN=$WARN  SKIP=$SKIP"
info "Report directory: $TMP"
info "Generated: $STAMP"
info "Crash-safe progress: $PROGRESS_MARK"

cp "$REPORT" "$DESKTOP_REPORT"
( cd "$TMP" && /usr/bin/tar -czf "$ARCHIVE" . ) || true

printf '\nFull report: %s\n' "$DESKTOP_REPORT"
printf 'Log archive: %s\n' "$ARCHIVE"
if [ -t 0 ] && [ -z "${X1E_VERIFY_NO_PAUSE:-}" ]; then
    printf 'Press Return to close... '
    read -r _ || true
fi

rm -rf "$TMP" 2>/dev/null || true
exit 0
