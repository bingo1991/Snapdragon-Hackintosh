#!/bin/bash
# Sample the same Mach CPU counters used by Stats and print X1E DVFS telemetry.
# Run this, then start the Geekbench CPU benchmark during the sampling window.

set -u
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin:/usr/local/sbin:${PATH:-}"

DURATION="${1:-20}"
STAMP="$(date +%Y%m%d-%H%M%S)"
OUT="$HOME/Desktop/x1e-cpu-live-$STAMP.txt"

if [ ! -x /usr/local/libexec/x1e-cpu-probe ]; then
    echo "Missing /usr/local/libexec/x1e-cpu-probe" >&2
    exit 1
fi

exec > >(tee "$OUT") 2>&1
echo "Starting ${DURATION}s live CPU check. Start Geekbench 7's CPU benchmark now."
/usr/local/libexec/x1e-cpu-probe "$DURATION"
echo "Saved: $OUT"

if [ -t 0 ] && [ -z "${X1E_CPU_NO_PAUSE:-}" ]; then
    printf 'Press Return to close... '
    read -r _ || true
fi
