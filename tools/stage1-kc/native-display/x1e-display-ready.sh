#!/bin/sh
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
case " $(sysctl -n kern.bootargs) " in
    *" x1e-ext=2 "*) ;;
    *) exit 0 ;;
esac
previous=
passed=0
attempt=0
while [ "$attempt" -lt 40 ]; do
    attempt=$((attempt + 1))
    sleep 5
    armed=$(sysctl -n debug.x1e_boot_wdog 2>/dev/null || echo -1)
    [ "$armed" != 0 ] || exit 0
    [ "$armed" = 1 ] || continue
    server=$(pgrep -x WindowServer || true)
    if [ -z "$server" ] || [ "$server" != "$previous" ]; then
        previous=$server
        passed=0
        continue
    fi
    if [ "$(sysctl -n debug.x1e_hw_wdog 2>/dev/null || echo -1)" != 0 ] ||
       [ "$(sysctl -n debug.x1e_hb_wdog 2>/dev/null || echo -1)" != 0 ]; then
        passed=0
        continue
    fi
    if ! ioreg -rc AppleParavirtDisplay -d1 -l -w0 | awk '
        /^\+-o / {head++}
        /"X1EDpuFlips" =/ {flips[head]=$3}
        /"external" = No/ {panel=head}
        /"X1EExternalOnline" = Yes/ {connected=head}
        /"X1EExternalFetch" = Yes/ {active=head}
        END {exit !(panel && flips[panel] >= 8 && (!connected || (active==connected && flips[connected]>0)))}'; then
        passed=0
        continue
    fi
    passed=$((passed + 1))
    if [ "$passed" -ge 5 ]; then
        sysctl -w debug.x1e_boot_wdog=0
        test "$(sysctl -n debug.x1e_boot_wdog)" = 0
        exit 0
    fi
done
exit 1
