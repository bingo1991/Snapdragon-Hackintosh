#!/bin/zsh
# Capture a live Photos + Wallpaper interaction report on the ASUS macOS volume.

set +e

stamp="$(date +%Y%m%d-%H%M%S)"
raw_log="/tmp/x1e-photos-wallpaper-$stamp.log"
report="$HOME/Desktop/x1e-photos-wallpaper-$stamp.txt"

log_predicate='process == "Photos" OR process CONTAINS[c] "Photos" OR process CONTAINS[c] "Wallpaper" OR process == "WindowServer" OR eventMessage CONTAINS[c] "NM-V2" OR eventMessage CONTAINS[c] "NativeAdreno" OR eventMessage CONTAINS[c] "XR10" OR eventMessage CONTAINS[c] "unsupported extended range" OR eventMessage CONTAINS[c] "MTLPixelFormat" OR eventMessage CONTAINS[c] "wallpaper"'

/usr/bin/log stream --style compact --info --debug --predicate "$log_predicate" > "$raw_log" 2>&1 &
log_pid=$!
trap 'kill "$log_pid" 2>/dev/null; wait "$log_pid" 2>/dev/null' EXIT HUP INT TERM

sleep 1
/usr/bin/open -a Photos >/dev/null 2>&1
/usr/bin/open 'x-apple.systempreferences:com.apple.Wallpaper-Settings.extension' >/dev/null 2>&1

/usr/bin/osascript <<'APPLESCRIPT' >/dev/null 2>&1
display dialog "请先在“照片”中打开图库并切换几张照片，再在“系统设置 → 墙纸”中更换壁纸。完成后点击“完成”（最多等待 120 秒）。" buttons {"完成"} default button 1 with title "X1E Photos / Wallpaper" giving up after 120
APPLESCRIPT

sleep 1
kill "$log_pid" 2>/dev/null
wait "$log_pid" 2>/dev/null
trap - EXIT HUP INT TERM

{
    echo "=== X1E Photos / Wallpaper verification $stamp ==="
    /usr/bin/sw_vers
    /usr/sbin/sysctl kern.osversion 2>&1
    echo
    echo "=== processes ==="
    /bin/ps axww -o pid,ppid,user,state,etime,command |
        /usr/bin/grep -E 'Photos|Wallpaper|WindowServer' |
        /usr/bin/grep -v grep
    echo
    echo "=== recent reports ==="
    /bin/ls -lt "$HOME/Library/Logs/DiagnosticReports"/Photos* \
        "$HOME/Library/Logs/DiagnosticReports"/Wallpaper* \
        /Library/Logs/DiagnosticReports/Photos* \
        /Library/Logs/DiagnosticReports/Wallpaper* 2>/dev/null | head -n 30
    echo
    echo "=== live log ==="
    /bin/cat "$raw_log"
    echo
    echo "=== end ==="
} > "$report" 2>&1

/usr/bin/open -R "$report"
echo "Photos / Wallpaper report: $report"
