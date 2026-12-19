#!/bin/zsh
# One-shot ASUS audio + camera verification after booting macOS.
# Writes a local report and a camera test image to the Desktop; uploads nothing.

set +e

report="$HOME/Desktop/x1e-av-verification-$(date +%Y%m%d-%H%M%S).txt"
camera_image="$HOME/Desktop/x1e-camera-test-$(date +%Y%m%d-%H%M%S).ppm"
av_image="$HOME/Desktop/x1e-avcapture-test-$(date +%Y%m%d-%H%M%S).png"

if ! /usr/bin/sudo -v; then
    echo "Administrator authentication is required."
    exit 1
fi

{
    echo "=== X1E audio + camera verification $(date) ==="
    echo
    echo "=== audio: kernel state ==="
    /usr/sbin/sysctl debug.x1e_adsp_pas debug.x1e_adsp_pas_status debug.x1e_audio_status 2>&1
    echo
    echo "=== audio: CoreAudio devices ==="
    /usr/sbin/system_profiler SPAudioDataType 2>&1
    echo
    echo "=== camera: kext state before trigger ==="
    /usr/sbin/sysctl debug.x1e_camera debug.x1e_camera_status debug.x1e_camera_stream debug.x1e_camera_pins 2>&1
    echo
    echo "=== camera: level-2 probe ==="
    /usr/bin/sudo /usr/sbin/sysctl -w debug.x1e_camera=2 2>&1
    /bin/sleep 2
    /usr/sbin/sysctl debug.x1e_camera_status 2>&1
    echo
    echo "=== camera: local preview stream (4 s) ==="
    if [ -x /usr/local/bin/x1e-camsnap ]; then
        /usr/local/bin/x1e-camsnap -s 4 -o "$camera_image" 2>&1
        echo "camera_command_exit=$? image=$camera_image"
    else
        echo "missing /usr/local/bin/x1e-camsnap"
    fi
    echo
    echo "=== camera: sign and activate CMIO extension ==="
    if [ -x /usr/local/libexec/x1e-camera-setup.sh ]; then
        /usr/bin/sudo /usr/local/libexec/x1e-camera-setup.sh 2>&1
        echo "camera_setup_exit=$?"
    else
        echo "missing /usr/local/libexec/x1e-camera-setup.sh"
    fi
    echo
    echo "=== camera: AVFoundation path used by FaceTime/Photo Booth ==="
    if [ -x /usr/local/bin/x1e-avcapture-test ]; then
        /usr/local/bin/x1e-avcapture-test 5 "$av_image" 720 2>&1
        echo "avcapture_exit=$? image=$av_image"
    else
        echo "missing /usr/local/bin/x1e-avcapture-test"
    fi
    echo
    echo "=== audio logs ==="
    /usr/bin/log show --last 5m --style compact --info --debug \
        --predicate 'process == "coreaudiod" OR process == "org.x1e.audio-auto" OR eventMessage CONTAINS[c] "X1EAudio" OR eventMessage CONTAINS[c] "X1EAudioHAL" OR eventMessage CONTAINS[c] "CoreAudio"' \
        2>&1
    echo
    echo "=== camera logs ==="
    /usr/bin/log show --last 5m --style compact --info --debug \
        --predicate 'process == "X1ECamera" OR process == "X1E Camera" OR process == "com.x1e.camera.sysext.Extension" OR eventMessage CONTAINS[c] "x1e-cam" OR eventMessage CONTAINS[c] "X1ECamera" OR eventMessage CONTAINS[c] "com.x1e.camera"' \
        2>&1
    echo
    echo "=== wallpaper / Photos logs ==="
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
    echo "=== end ==="
} > "$report" 2>&1

/usr/bin/open -R "$report"
echo "Verification report: $report"
