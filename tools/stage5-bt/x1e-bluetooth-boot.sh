#!/bin/sh
# Apply the verified ASUS BlueTool replacement once the kernel driver is ready.
#
# The stock com.apple.BlueTool job owns the com.apple.BlueTool Mach service from
# early boot.  org.x1e.bluetool must therefore only be bootstrapped after the
# stock job has been disabled AND removed from the system domain, and its plist
# must live outside /Library/LaunchDaemons so launchd does not auto-load it
# before the handoff.  Success is reported only after the replacement listener
# stays registered and bluetoothd opens /dev/cu.BLTH.
set -eu

TAG=org.x1e.bluetooth-boot
STOCK_BLUE_JOB=system/com.apple.BlueTool
STOCK_BLUE_PLIST=${X1E_BT_STOCK_BLUE_PLIST:-/System/Library/LaunchDaemons/com.apple.BlueTool.plist}
FAKE_JOB=system/org.x1e.bluetool
FAKE_PLIST=${X1E_BT_FAKE_PLIST:-/usr/local/libexec/org.x1e.bluetool.plist}
LEGACY_FAKE_PLIST=${X1E_BT_LEGACY_FAKE_PLIST:-/Library/LaunchDaemons/org.x1e.bluetool.plist}
BOOTSTRAP_PLIST=${X1E_BT_BOOTSTRAP_PLIST:-/Library/LaunchDaemons/org.x1e.bluetool.plist}
STOCK_BT_JOB=system/com.apple.bluetoothd
STOCK_BT_PLIST=${X1E_BT_STOCK_BT_PLIST:-/System/Library/LaunchDaemons/com.apple.bluetoothd.plist}
LAUNCHCTL=${X1E_BT_LAUNCHCTL:-/bin/launchctl}
SYSCTL=${X1E_BT_SYSCTL:-/usr/sbin/sysctl}
GREP=${X1E_BT_GREP:-/usr/bin/grep}
AWK=${X1E_BT_AWK:-/usr/bin/awk}
SLEEP=${X1E_BT_SLEEP:-/bin/sleep}
LOGGER=${X1E_BT_LOGGER:-/usr/bin/logger}
BT_DEV=${X1E_BT_DEV:-/dev/cu.BLTH}

say()
{
    printf '%s: %s\n' "$TAG" "$*"
    "$LOGGER" -t "$TAG" "$*" 2>/dev/null || true
}

job_loaded()
{
    "$LAUNCHCTL" print "$1" >/dev/null 2>&1
}

# Unload a job using its plist path first (the form that works for system
# LaunchDaemons), then fall back to the service target.
bootout_job()
{
    job=$1
    plist=$2
    job_loaded "$job" || return 0
    if [ -n "$plist" ] && [ -e "$plist" ]; then
        out=$("$LAUNCHCTL" bootout system "$plist" 2>&1) || say "bootout system $plist: $out"
    fi
    if job_loaded "$job"; then
        out=$("$LAUNCHCTL" bootout "$job" 2>&1) || say "bootout $job: $out"
    fi
}

wait_job_gone()
{
    job=$1
    i=0
    while [ "$i" -lt 25 ]; do
        if ! job_loaded "$job"; then
            return 0
        fi
        i=$((i + 1))
        "$SLEEP" 0.2
    done
    ! job_loaded "$job"
}

restore_stock()
{
    rc=$?
    trap - EXIT HUP INT TERM
    [ "$rc" -ne 0 ] || rc=1
    bootout_job "$FAKE_JOB" "$FAKE_PLIST"
    bootout_job "$FAKE_JOB" "$LEGACY_FAKE_PLIST"
    bootout_job "$FAKE_JOB" "$BOOTSTRAP_PLIST"
    for p in "$LEGACY_FAKE_PLIST" "$BOOTSTRAP_PLIST"; do
        if [ -e "$p" ]; then
            mv "$p" "${p}.disabled-20270101" 2>/dev/null || true
        fi
    done
    "$LAUNCHCTL" enable "$STOCK_BLUE_JOB" >/dev/null 2>&1 || true
    if ! job_loaded "$STOCK_BLUE_JOB"; then
        "$LAUNCHCTL" bootstrap system "$STOCK_BLUE_PLIST" >/dev/null 2>&1 || true
    fi
    if job_loaded "$STOCK_BT_JOB"; then
        "$LAUNCHCTL" kickstart -k "$STOCK_BT_JOB" >/dev/null 2>&1 || true
    else
        "$LAUNCHCTL" bootstrap system "$STOCK_BT_PLIST" >/dev/null 2>&1 || true
    fi
    say "Bluetooth handoff failed (status=$rc); stock services restored"
    exit "$rc"
}
trap restore_stock EXIT HUP INT TERM

# Self-heal an old installation whose plist still lives in LaunchDaemons and is
# auto-loaded by launchd before this script runs.  Unload it while the legacy
# plist path still exists, then move the plist out of the auto-load directory.
if job_loaded "$FAKE_JOB"; then
    bootout_job "$FAKE_JOB" "$LEGACY_FAKE_PLIST"
    if job_loaded "$FAKE_JOB"; then
        bootout_job "$FAKE_JOB" "$FAKE_PLIST"
    fi
    if ! wait_job_gone "$FAKE_JOB"; then
        say 'could not unload a previously loaded org.x1e.bluetool job'
        exit 1
    fi
fi
if [ -e "$LEGACY_FAKE_PLIST" ]; then
    if mv "$LEGACY_FAKE_PLIST" "${LEGACY_FAKE_PLIST}.disabled-20270101" 2>/dev/null; then
        say 'moved legacy org.x1e.bluetool.plist out of /Library/LaunchDaemons'
    fi
fi

# Free the Mach service endpoint before waiting for the kernel driver, so
# bluetoothd cannot keep the stock job alive while we wait.
"$LAUNCHCTL" disable "$STOCK_BLUE_JOB" >/dev/null 2>&1 || true
bootout_job "$STOCK_BLUE_JOB" "$STOCK_BLUE_PLIST"
if ! wait_job_gone "$STOCK_BLUE_JOB"; then
    say 'could not unload stock com.apple.BlueTool (endpoint still registered); refusing to start replacement'
    "$LAUNCHCTL" print "$STOCK_BLUE_JOB" 2>&1 | "$GREP" -E 'state =|path =|pid =|last exit' >&2 || true
    exit 1
fi

ready=0
i=0
while [ "$i" -lt 90 ]; do
    if [ -c "$BT_DEV" ] &&
       "$SYSCTL" -b debug.x1e_bt_stats 2>/dev/null |
           "$GREP" -aq 'status=2 err=0'; then
        ready=1
        break
    fi
    i=$((i + 1))
    "$SLEEP" 1
done

if [ "$ready" != 1 ]; then
    say 'kernel Bluetooth did not become ready within 90 seconds; restoring stock services'
    exit 1
fi

# The stock job can reappear if something bootstrapped it again; make sure the
# endpoint is still free right before claiming it.
if job_loaded "$STOCK_BLUE_JOB"; then
    bootout_job "$STOCK_BLUE_JOB" "$STOCK_BLUE_PLIST"
    if ! wait_job_gone "$STOCK_BLUE_JOB"; then
        say 'stock com.apple.BlueTool reappeared before handoff; aborting'
        exit 1
    fi
fi

if [ ! -e "$FAKE_PLIST" ]; then
    say "missing replacement plist: $FAKE_PLIST"
    exit 1
fi
# launchd rejects bootstrapping a system job from /usr/local/libexec.  Stage a
# copy in /Library/LaunchDaemons for the bootstrap call, then move it out again
# so it cannot be auto-loaded early on the next boot.
if [ -e "$BOOTSTRAP_PLIST" ]; then
    mv "$BOOTSTRAP_PLIST" "${BOOTSTRAP_PLIST}.disabled-20270101" 2>/dev/null || true
fi
if ! cp "$FAKE_PLIST" "$BOOTSTRAP_PLIST"; then
    say "failed to stage $BOOTSTRAP_PLIST from $FAKE_PLIST"
    exit 1
fi
chmod 644 "$BOOTSTRAP_PLIST" 2>/dev/null || true
"$LAUNCHCTL" enable "$FAKE_JOB" >/dev/null 2>&1 || true
if ! out=$("$LAUNCHCTL" bootstrap system "$BOOTSTRAP_PLIST" 2>&1); then
    say "launchctl bootstrap failed for $BOOTSTRAP_PLIST: $out"
    mv "$BOOTSTRAP_PLIST" "${BOOTSTRAP_PLIST}.disabled-20270101" 2>/dev/null || true
    exit 1
fi
# The job is now loaded in launchd memory; remove the auto-load copy before the
# next boot.  launchd keeps servicing the loaded job until reboot.
mv "$BOOTSTRAP_PLIST" "${BOOTSTRAP_PLIST}.disabled-20270101" 2>/dev/null || true

# x1e-bluetool exits when its Mach listener cannot activate.  Require a stable
# running pid for ~1.6s before treating the listener as registered; checking
# only for "pid =" was the previous false-positive.
stable_pid=""
stable=0
i=0
while [ "$i" -lt 75 ]; do
    info=$("$LAUNCHCTL" print "$FAKE_JOB" 2>/dev/null || true)
    pid=$(printf '%s\n' "$info" | "$AWK" '/pid = / {print $3; exit}')
    state=$(printf '%s\n' "$info" | "$AWK" '/state = / {print $3; exit}')
    if [ -n "$pid" ] && [ "$state" = "running" ]; then
        if [ "$pid" = "$stable_pid" ]; then
            stable=$((stable + 1))
        else
            stable_pid=$pid
            stable=0
        fi
        if [ "$stable" -ge 8 ]; then
            break
        fi
    else
        stable_pid=""
        stable=0
    fi
    i=$((i + 1))
    "$SLEEP" 0.2
done
if [ "$stable" -lt 8 ]; then
    say 'x1e-bluetool did not register com.apple.BlueTool (listener failed or process exited)'
    exit 1
fi

if job_loaded "$STOCK_BT_JOB"; then
    "$LAUNCHCTL" kickstart -k "$STOCK_BT_JOB"
else
    "$LAUNCHCTL" bootstrap system "$STOCK_BT_PLIST"
fi

# End-to-end check: bluetoothd must open /dev/cu.BLTH through the replacement.
opened=0
i=0
while [ "$i" -lt 150 ]; do
    if "$SYSCTL" -b debug.x1e_bt_stats 2>/dev/null |
           "$GREP" -aq 'tty:.*open=1'; then
        opened=1
        break
    fi
    info=$("$LAUNCHCTL" print "$FAKE_JOB" 2>/dev/null || true)
    pid=$(printf '%s\n' "$info" | "$AWK" '/pid = / {print $3; exit}')
    if [ -z "$pid" ]; then
        say 'x1e-bluetool exited during bluetoothd handoff'
        exit 1
    fi
    i=$((i + 1))
    "$SLEEP" 0.2
done
if [ "$opened" != 1 ]; then
    say 'bluetoothd did not open /dev/cu.BLTH after handoff'
    exit 1
fi

trap - EXIT HUP INT TERM
say "org.x1e.bluetool registered com.apple.BlueTool; bluetoothd opened /dev/cu.BLTH (pid=$stable_pid)"
