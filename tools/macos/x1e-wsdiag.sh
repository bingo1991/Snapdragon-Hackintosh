#!/bin/sh
# One-shot diagnostic: capture WindowServer's full user/kernel stacks after boot.
set -eu

OUT=/private/var/tmp
sleep 20

PID="$(/usr/bin/pgrep -x WindowServer | /usr/bin/head -n 1 || true)"
{
	printf 'WindowServer PID: %s\n' "${PID:-missing}"
	/usr/sbin/ioreg -l -p IODeviceTree -r -n product 2>&1 || true
	/usr/sbin/ioreg -r -c IOTimeSyncRootService -l 2>&1 || true
	/usr/sbin/ioreg -r -c IOTimeSyncClockManager -l 2>&1 || true
	/usr/sbin/ioreg -r -c IOTimeSyncDaemonService -l 2>&1 || true
	/usr/sbin/ioreg -r -c IOTimeSyncgPTPManager -l 2>&1 || true
	/bin/launchctl print system/com.apple.clocksyncd 2>&1 || true
} > "$OUT/x1e-wsdiag-boot.txt"

if [ -n "$PID" ]; then
	/usr/bin/sample "$PID" 5 -file "$OUT/x1e-windowserver.sample" 2>&1 || true
fi

/usr/bin/log show --last boot --style syslog --info \
	--predicate 'process == "clocksyncd" OR eventMessage CONTAINS[c] "IOTimeSync" OR eventMessage CONTAINS[c] "TimeSync"' \
	> "$OUT/x1e-timesync.log" 2>&1 || true
