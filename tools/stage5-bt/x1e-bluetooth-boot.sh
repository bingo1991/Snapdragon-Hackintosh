#!/bin/sh
# Apply the verified ASUS BlueTool replacement once the kernel driver is ready.
# The stock com.apple.BlueTool service must be disabled before org.x1e.bluetool
# can advertise com.apple.BlueTool on WCN7850.
set -eu

TAG=org.x1e.bluetooth-boot
STOCK_BLUE_JOB=system/com.apple.BlueTool
STOCK_BLUE_PLIST=/System/Library/LaunchDaemons/com.apple.BlueTool.plist
FAKE_JOB=system/org.x1e.bluetool
FAKE_PLIST=/Library/LaunchDaemons/org.x1e.bluetool.plist
STOCK_BT_JOB=system/com.apple.bluetoothd
STOCK_BT_PLIST=/System/Library/LaunchDaemons/com.apple.bluetoothd.plist
LAUNCHCTL=/bin/launchctl

say()
{
    printf '%s: %s\n' "$TAG" "$*"
    /usr/bin/logger -t "$TAG" "$*" 2>/dev/null || true
}

ready=0
i=0
while [ "$i" -lt 90 ]; do
    if [ -c /dev/cu.BLTH ] &&
       /usr/sbin/sysctl -b debug.x1e_bt_stats 2>/dev/null |
           /usr/bin/grep -aq 'status=2 err=0'; then
        ready=1
        break
    fi
    i=$((i + 1))
    /bin/sleep 1
done

if [ "$ready" != 1 ]; then
    say 'kernel Bluetooth did not become ready within 90 seconds; stock services untouched'
    exit 0
fi

stock_blue_loaded=0
if "$LAUNCHCTL" print "$STOCK_BLUE_JOB" >/dev/null 2>&1; then
    stock_blue_loaded=1
fi

restore_stock()
{
    rc=$?
    trap - EXIT HUP INT TERM
    if "$LAUNCHCTL" print "$FAKE_JOB" >/dev/null 2>&1; then
        "$LAUNCHCTL" bootout "$FAKE_JOB" >/dev/null 2>&1 || true
    fi
    "$LAUNCHCTL" enable "$STOCK_BLUE_JOB" >/dev/null 2>&1 || true
    if [ "$stock_blue_loaded" = 1 ] &&
       ! "$LAUNCHCTL" print "$STOCK_BLUE_JOB" >/dev/null 2>&1; then
        "$LAUNCHCTL" bootstrap system "$STOCK_BLUE_PLIST" >/dev/null 2>&1 || true
    fi
    if "$LAUNCHCTL" print "$STOCK_BT_JOB" >/dev/null 2>&1; then
        "$LAUNCHCTL" kickstart -k "$STOCK_BT_JOB" >/dev/null 2>&1 || true
    else
        "$LAUNCHCTL" bootstrap system "$STOCK_BT_PLIST" >/dev/null 2>&1 || true
    fi
    say "Bluetooth handoff failed (status=$rc); stock services restored"
    exit "$rc"
}
trap restore_stock EXIT HUP INT TERM

# Disable and remove the stock Apple job before advertising the same Mach service.
"$LAUNCHCTL" disable "$STOCK_BLUE_JOB" >/dev/null 2>&1 || true
if "$LAUNCHCTL" print "$STOCK_BLUE_JOB" >/dev/null 2>&1; then
    "$LAUNCHCTL" bootout "$STOCK_BLUE_JOB" >/dev/null 2>&1 || true
fi

"$LAUNCHCTL" enable "$FAKE_JOB" >/dev/null 2>&1 || true
if "$LAUNCHCTL" print "$FAKE_JOB" >/dev/null 2>&1; then
    "$LAUNCHCTL" kickstart -k "$FAKE_JOB"
else
    "$LAUNCHCTL" bootstrap system "$FAKE_PLIST"
fi

i=0
while [ "$i" -lt 25 ]; do
    if "$LAUNCHCTL" print "$FAKE_JOB" 2>/dev/null | /usr/bin/grep -q 'pid ='; then
        break
    fi
    i=$((i + 1))
    /bin/sleep 0.2
done
if ! "$LAUNCHCTL" print "$FAKE_JOB" 2>/dev/null | /usr/bin/grep -q 'pid ='; then
    say 'x1e-bluetool did not remain running'
    exit 1
fi

if "$LAUNCHCTL" print "$STOCK_BT_JOB" >/dev/null 2>&1; then
    "$LAUNCHCTL" kickstart -k "$STOCK_BT_JOB"
else
    "$LAUNCHCTL" bootstrap system "$STOCK_BT_PLIST"
fi
trap - EXIT HUP INT TERM
say 'org.x1e.bluetool owns com.apple.BlueTool; stock bluetoothd restarted'
