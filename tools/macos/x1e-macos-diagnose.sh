#!/bin/zsh
# X1E macOS bring-up diagnostic. Creates a local report on the Desktop and
# opens Privacy & Security > Location Services so a failing extension can be
# sampled. It changes no settings and uploads nothing.

set +e

report="$HOME/Desktop/x1e-diagnostics-$(date +%Y%m%d-%H%M%S).txt"

log_snapshot() {
    /usr/bin/log show --last 4m --style compact --info --debug \
        --predicate 'process == "tccd" OR process == "System Settings" OR process == "locationd" OR process == "communicationtrustd" OR process == "lsd" OR process == "launchservicesd" OR process == "SecurityPrivacyExtension" OR subsystem CONTAINS[c] "tcc" OR subsystem CONTAINS[c] "communicationTrust" OR eventMessage CONTAINS[c] "Privacy" OR eventMessage CONTAINS[c] "communicationtrustd" OR eventMessage CONTAINS[c] "CommTrust"' \
        2>&1
}

{
    echo "=== X1E diagnostic $(date) ==="
    echo
    echo "=== macOS ==="
    /usr/bin/sw_vers
    /usr/bin/uname -a
    echo
    echo "=== identity ==="
    /usr/sbin/sysctl machdep.cpu.brand_string hw.model hw.target hw.product 2>&1
    echo
    echo "=== hardware ==="
    /usr/sbin/system_profiler SPHardwareDataType 2>&1
    echo
    echo "=== displays ==="
    if [ -x /usr/local/libexec/x1e-builtin-display ]; then
        /usr/local/libexec/x1e-builtin-display --list 2>&1
        echo
    fi
    echo "--- com.x1e.display-default ---"
    /bin/launchctl print "gui/$(/usr/bin/id -u)/com.x1e.display-default" 2>&1
    for file in \
        "$HOME/Library/Logs/x1e-display-default.log" \
        "$HOME/Library/Logs/x1e-display-default.err.log"
    do
        if [ -r "$file" ]; then
            echo "--- $file ---"
            /bin/cat "$file"
        fi
    done
    echo
    /usr/sbin/system_profiler SPDisplaysDataType -detailLevel full 2>&1
    echo
    echo "=== audio ==="
    echo "--- adsp pas ---"
    /usr/sbin/sysctl debug.x1e_adsp_pas 2>&1
    /usr/sbin/sysctl -n debug.x1e_adsp_pas_status 2>&1
    echo
    echo "--- audio engine ---"
    /usr/sbin/sysctl debug.x1e_audio_status 2>&1
    echo
    echo "--- org.x1e.audio-auto ---"
    /bin/launchctl print system/org.x1e.audio-auto 2>&1
    for file in \
        /var/log/x1e-audio-auto.log \
        /var/log/x1e-audio-auto.err
    do
        if [ -r "$file" ]; then
            echo "--- $file ---"
            /bin/cat "$file"
        fi
    done
    echo
    echo "--- audio devices ---"
    /usr/sbin/system_profiler SPAudioDataType 2>&1
    echo
    echo "--- audio logs ---"
    /usr/bin/log show --last 10m --style compact --info --debug \
        --predicate 'process == "coreaudiod" OR process == "org.x1e.audio-auto" OR process CONTAINS[c] "x1eau" OR eventMessage CONTAINS[c] "X1EAudio" OR eventMessage CONTAINS[c] "x1e-audio" OR eventMessage CONTAINS[c] "x1e_adsp" OR eventMessage CONTAINS[c] "X1EAudioHAL" OR eventMessage CONTAINS[c] "CoreAudio"' \
        2>&1
    echo
    echo "=== camera ==="
    /usr/sbin/sysctl debug.x1e_camera debug.x1e_camera_status debug.x1e_camera_stream debug.x1e_camera_pins 2>&1
    echo
    echo "--- X1ECamera IORegistry ---"
    /usr/sbin/ioreg -l -r -n X1ECamera 2>&1 | head -n 120
    echo
    echo "--- camera logs ---"
    /usr/bin/log show --last 10m --style compact --info --debug \
        --predicate 'process == "X1ECamera" OR process == "X1E Camera" OR process == "com.x1e.camera.sysext.Extension" OR eventMessage CONTAINS[c] "x1e-cam" OR eventMessage CONTAINS[c] "X1ECamera" OR eventMessage CONTAINS[c] "debug.x1e_camera" OR eventMessage CONTAINS[c] "com.x1e.camera"' \
        2>&1
    echo
    echo "=== wallpaper and Photos ==="
    /usr/bin/log show --last 15m --style compact --info --debug \
        --predicate 'process == "WallpaperAgent" OR process == "wallpaperexportd" OR process CONTAINS[c] "Wallpaper" OR process == "Photos" OR eventMessage CONTAINS[c] "wallpaper" OR eventMessage CONTAINS[c] "extended range"' \
        2>&1
    echo
    echo "--- recent Wallpaper/Photos diagnostic reports ---"
    /bin/ls -lt "$HOME/Library/Logs/DiagnosticReports"/Wallpaper* \
        "$HOME/Library/Logs/DiagnosticReports"/Photos* \
        /Library/Logs/DiagnosticReports/Wallpaper* \
        /Library/Logs/DiagnosticReports/Photos* 2>/dev/null | head -n 30
    echo
    echo "=== product IORegistry ==="
    /usr/sbin/ioreg -l -p IODeviceTree -n product 2>&1
    echo
    echo "=== relevant processes ==="
    /bin/ps axww -o pid,ppid,user,state,etime,command |
        /usr/bin/grep -E 'tccd|communicationtrustd|callservicesd|contactsd|identityservicesd|locationd|System Settings|SecurityPrivacy|lsd|launchservicesd|System Information|coreaudiod|x1e-audio' |
        /usr/bin/grep -v grep
    echo
    echo "=== launchd state ==="
    for service in \
        system/com.apple.tccd.system \
        gui/$(/usr/bin/id -u)/com.apple.tccd \
        gui/$(/usr/bin/id -u)/com.apple.communicationtrustd
    do
        echo "--- $service ---"
        /bin/launchctl print "$service" 2>&1
    done
    echo
    echo "=== logs before opening Privacy ==="
    log_snapshot
    echo
    echo "=== opening Privacy & Security > Location Services ==="
    /usr/bin/open 'x-apple.systempreferences:com.apple.preference.security?Privacy_LocationServices'
    /bin/sleep 10
    echo
    echo "=== relevant processes after opening Privacy ==="
    /bin/ps axww -o pid,ppid,user,state,etime,command |
        /usr/bin/grep -E 'tccd|communicationtrustd|callservicesd|contactsd|identityservicesd|locationd|System Settings|SecurityPrivacy|lsd|launchservicesd|System Information' |
        /usr/bin/grep -v grep
    echo
    for pid in $(/usr/bin/pgrep -x 'System Settings' 2>/dev/null); do
        echo "=== sample System Settings pid=$pid ==="
        /usr/bin/sample "$pid" 1 1 2>&1
    done
    for pid in $(/usr/bin/pgrep -x 'SecurityPrivacyExtension' 2>/dev/null); do
        echo "=== sample SecurityPrivacyExtension pid=$pid ==="
        /usr/bin/sample "$pid" 1 1 2>&1
    done
    for pid in $(/usr/bin/pgrep -x 'communicationtrustd' 2>/dev/null); do
        echo "=== sample communicationtrustd pid=$pid ==="
        /usr/bin/sample "$pid" 1 1 2>&1
    done
    echo
    echo "=== logs after opening Privacy ==="
    log_snapshot
    echo
    echo "=== END ==="
} > "$report" 2>&1

/usr/bin/open -R "$report"
echo "Diagnostic report: $report"
