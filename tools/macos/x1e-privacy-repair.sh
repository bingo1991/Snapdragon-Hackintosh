#!/bin/zsh
# Restart the per-user CommunicationTrust agent, then open the Location
# Services privacy pane and capture a local diagnostic report. This does not
# edit TCC databases or any system files.

set +e

uid=$(/usr/bin/id -u)
service="gui/$uid/com.apple.communicationtrustd"
report="$HOME/Desktop/x1e-privacy-repair-$(date +%Y%m%d-%H%M%S).txt"

log_snapshot() {
    /usr/bin/log show --last 3m --style compact --info --debug \
        --predicate 'process == "tccd" OR process == "System Settings" OR process == "locationd" OR process == "communicationtrustd" OR process == "SecurityPrivacyExtension" OR subsystem CONTAINS[c] "tcc" OR subsystem CONTAINS[c] "communicationTrust" OR eventMessage CONTAINS[c] "communicationtrustd"' \
        2>&1
}

{
    echo "=== X1E privacy repair $(date) ==="
    echo
    echo "=== launchd before restart ($service) ==="
    /bin/launchctl print "$service" 2>&1
    echo
    echo "=== restart communicationtrustd ==="
    /bin/launchctl kickstart -k "$service" 2>&1
    kickstart_status=$?
    echo "kickstart_exit=$kickstart_status"
    if [ "$kickstart_status" -ne 0 ]; then
        echo "launchctl kickstart failed; terminating the user process as fallback"
        /usr/bin/killall communicationtrustd 2>&1
        echo "killall_exit=$?"
    fi
    /bin/sleep 2
    echo
    echo "=== processes after restart ==="
    /bin/ps axww -o pid,ppid,user,state,etime,command |
        /usr/bin/grep -E 'communicationtrustd|callservicesd|contactsd|identityservicesd|SecurityPrivacy' |
        /usr/bin/grep -v grep
    echo
    echo "=== launchd after restart ==="
    /bin/launchctl print "$service" 2>&1
    echo
    echo "=== opening Privacy & Security > Location Services ==="
    /usr/bin/open 'x-apple.systempreferences:com.apple.preference.security?Privacy_LocationServices'
    /bin/sleep 10
    echo
    echo "=== processes after opening Privacy ==="
    /bin/ps axww -o pid,ppid,user,state,etime,command |
        /usr/bin/grep -E 'communicationtrustd|callservicesd|contactsd|identityservicesd|SecurityPrivacy' |
        /usr/bin/grep -v grep
    echo
    for pid in $(/usr/bin/pgrep -x 'SecurityPrivacyExtension' 2>/dev/null); do
        echo "=== sample SecurityPrivacyExtension pid=$pid ==="
        /usr/bin/sample "$pid" 1 1 2>&1
    done
    for pid in $(/usr/bin/pgrep -x 'communicationtrustd' 2>/dev/null); do
        echo "=== sample communicationtrustd pid=$pid ==="
        /usr/bin/sample "$pid" 1 1 2>&1
    done
    echo
    echo "=== relevant logs ==="
    log_snapshot
    echo
    echo "=== END ==="
} > "$report" 2>&1

/usr/bin/open -R "$report"
echo "Privacy repair report: $report"
