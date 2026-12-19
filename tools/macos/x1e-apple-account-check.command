#!/bin/bash
# Collect a bounded, local Apple Account diagnostic report after one sign-in
# attempt.  No credentials or verification codes are requested or collected.
# Unified-log private values remain redacted by macOS unless the user has
# explicitly changed that system setting.

set +u
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin:${PATH:-}"

STAMP="$(date +%Y%m%d-%H%M%S)"
OUT="$HOME/Desktop/x1e-apple-account-$STAMP.txt"
BRIDGE_LOG="/private/var/tmp/x1e-mobileactivationd-bridge.log"

echo "Collecting Apple Account diagnostics; this may take about 10-20 seconds..."
{
    echo "================================"
    echo "X1E Apple Account diagnostic"
    echo "Generated: $(date)"
    echo "Output: $OUT"
    echo "================================"

    echo
    echo "== Boot and identity services"
    /usr/bin/sw_vers
    /usr/sbin/sysctl kern.bootargs
    /bin/ps axww -o pid=,ppid=,user=,state=,etime=,command= |
        /usr/bin/grep -E \
            'mobileactivationd|x1e-absentd|appleaccountd|akd|adid|identityservicesd|fairplaydeviceidentityd|apsd|authd|trustd' ||
        true

    echo
    echo "== Local MobileActivation bridge"
    /bin/ls -l /usr/local/libexec/x1e-absentd "$BRIDGE_LOG" 2>&1 || true
    /usr/bin/codesign -dvvv /usr/local/libexec/x1e-absentd 2>&1 || true
    /bin/launchctl print system/com.apple.mobileactivationd 2>&1 |
        /usr/bin/head -n 120 || true
    /bin/ls -l /Library/Logs/DiagnosticReports/x1e-absentd-*.ips 2>&1 || true
    if [ -r "$BRIDGE_LOG" ]; then
        /usr/bin/tail -n 100 "$BRIDGE_LOG"
    else
        echo "bridge log is not readable from this account"
    fi

    echo
    echo "== Time and network"
    /bin/date
    /usr/sbin/scutil --nwi 2>&1 || true
    /sbin/route -n get default 2>&1 || true
    /usr/bin/curl -sS -o /dev/null \
        -w 'gsa.apple.com HTTP=%{http_code} ip=%{remote_ip} total=%{time_total}s\n' \
        --max-time 15 https://gsa.apple.com/grandslam/GsService2/lookup/v2 ||
        true
    /usr/bin/curl -sS -o /dev/null \
        -w 'setup.icloud.com HTTP=%{http_code} ip=%{remote_ip} total=%{time_total}s\n' \
        --max-time 15 https://setup.icloud.com/configurations/init?context=settings ||
        true
    /usr/sbin/sntp -t 10 time.apple.com 2>&1 || true

    echo
    echo "== Recent relevant unified-log records"
    /usr/bin/log show --last 5m --style compact --info --debug --predicate \
        'process == "mobileactivationd" OR process == "x1e-absentd" OR process == "adid" OR process == "akd" OR process == "appleaccountd" OR process == "identityservicesd" OR process == "fairplaydeviceidentityd" OR process == "System Settings" OR subsystem CONTAINS[c] "AuthKit" OR subsystem CONTAINS[c] "Accounts" OR subsystem CONTAINS[c] "communicationTrust" OR eventMessage CONTAINS[c] "ADIProvisioning" OR eventMessage CONTAINS[c] "AKAnisette" OR eventMessage CONTAINS[c] "AppleID" OR eventMessage CONTAINS[c] "iCloud"' \
        2>&1
} > "$OUT" 2>&1

echo
echo "Saved: $OUT"
