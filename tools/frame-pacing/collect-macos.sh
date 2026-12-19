#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# G0: pull the kernel frame trace (X1EGopDisplay, boot-arg x1e-ftrace=1) from the bare-metal macOS over SSH.
# The display publishes its last 512 main frames as the "X1EFrameTrace" property once a second; this script snapshots it every
# second for N seconds (the ring holds about 5.7 s at 90 frames/s) into one file that report.py merges by frame number.
#
# Records ##X1FT-WINDOW-START <ns>## / ##X1FT-WINDOW-END <ns>## (CLOCK_UPTIME_RAW == mach_absolute_time ns) around the loop
# so report.py trims the exact measurement window without guessing --ktrace-window.
# Optional: X1E_COLLECT_FREQ_OUT=/path/to/freq.csv also samples X1EGpuFreqMHz and WindowServer %CPU per snapshot.
# Optional: X1E_COLLECT_INTERVAL=N (default 1):
#   0 = zero-observer single snapshot AFTER sleeping <seconds> (ideal for <= 5 s; 512-frame ring holds ~5.68 s @ 90 Hz)
#   N >= 1 = sleep N s between snapshots so ioreg (~66 ms) does not fire every 1 s.
# Optional: X1E_SSH_EXTRA="..." passes extra flags to ssh (e.g. HostKeyAlias for shared Ethernet IP).
#
# Usage: tools/frame-pacing/collect-macos.sh <seconds> <out_file>
set -euo pipefail

SECONDS_TO_RUN="${1:?seconds}"
OUT="${2:?out file}"
KEY="${X1E_LAB_KEY:-$HOME/.ssh/id_ed25519}"
MACOS_HOST="${X1E_MACOS_HOST:-user@asus.local}"
FREQ_OUT="${X1E_COLLECT_FREQ_OUT:-}"
INTERVAL="${X1E_COLLECT_INTERVAL:-1}"
SSH_EXTRA="${X1E_SSH_EXTRA:-}"

case "$SECONDS_TO_RUN" in (*[!0-9]*|'') echo "seconds must be a number" >&2; exit 2;; esac
case "$INTERVAL" in (*[!0-9]*|'') echo "X1E_COLLECT_INTERVAL must be a number" >&2; exit 2;; esac
mkdir -p "$(dirname "$OUT")"
[ -n "$FREQ_OUT" ] && mkdir -p "$(dirname "$FREQ_OUT")"

REMOTE_SCRIPT='
n="$1"
want_freq="$2"
interval="$3"
ws_pid=$(pgrep -x WindowServer | head -n1 || true)
now_ns() {
  python3 -c "import time; print(time.clock_gettime_ns(time.CLOCK_UPTIME_RAW))" 2>/dev/null || echo 0
}
sample_freq() {
  idx="$1"
  if [ "$want_freq" = "1" ]; then
    gmhz=$(/usr/sbin/ioreg -r -c NativeAdrenoGpuPublished -k X1EGpuFreqMHz -d 1 2>/dev/null | sed -nE "s/.*\"X1EGpuFreqMHz\" = ([0-9]+).*/\1/p" | head -n1)
    wscpu=""
    if [ -n "$ws_pid" ]; then
      wscpu=$(ps -o %cpu= -p "$ws_pid" 2>/dev/null | tr -d " " || true)
    fi
    echo "##X1FT-FREQ ${idx},${gmhz:-0},${wscpu:-0}##"
  fi
}
echo "##X1FT-WINDOW-START $(now_ns)##"
if [ "$interval" -eq 0 ]; then
  sleep "$n"
  echo "##X1FT-WINDOW-END $(now_ns)##"
  echo "##X1FT-SNAPSHOT##"
  /usr/sbin/sysctl -w debug.x1e_ftrace_publish=1 >/dev/null 2>&1 || true
  /usr/sbin/ioreg -a -r -c AppleParavirtDisplay -k X1EFrameTrace -d 1
  sample_freq 0
else
  elapsed=0
  idx=0
  while [ "$elapsed" -lt "$n" ]; do
    rem=$((n - elapsed))
    step="$interval"
    if [ "$rem" -lt "$step" ]; then step="$rem"; fi
    sleep "$step"
    elapsed=$((elapsed + step))
    echo "##X1FT-SNAPSHOT##"
    /usr/sbin/sysctl -w debug.x1e_ftrace_publish=1 >/dev/null 2>&1 || true
    /usr/sbin/ioreg -a -r -c AppleParavirtDisplay -k X1EFrameTrace -d 1
    sample_freq "$idx"
    idx=$((idx + 1))
  done
  echo "##X1FT-WINDOW-END $(now_ns)##"
fi
'

want_freq=0
[ -n "$FREQ_OUT" ] && want_freq=1

RAW_TMP="$(mktemp)"
trap 'rm -f "$RAW_TMP"' EXIT

SSH_OPTS=(-i "$KEY" -o IdentitiesOnly=yes -o ConnectTimeout=5 -o BatchMode=yes)
if [ -n "$SSH_EXTRA" ]; then
  # shellcheck disable=SC2206
  SSH_OPTS+=($SSH_EXTRA)
fi

ssh "${SSH_OPTS[@]}" "$MACOS_HOST" \
  "sh -s -- $SECONDS_TO_RUN $want_freq $INTERVAL" <<< "$REMOTE_SCRIPT" > "$RAW_TMP"

if [ -n "$FREQ_OUT" ]; then
  {
    echo "sec,gpu_mhz,ws_cpu_pct"
    sed -nE 's/^##X1FT-FREQ (.*)##$/\1/p' "$RAW_TMP"
  } > "$FREQ_OUT"
  grep -v '^##X1FT-FREQ ' "$RAW_TMP" > "$OUT"
else
  mv "$RAW_TMP" "$OUT"
fi

snaps=$(grep -c '##X1FT-SNAPSHOT##' "$OUT" || true)
if ! grep -q 'X1EFrameTrace' "$OUT"; then
  echo "[collect-macos] $snaps snapshots, but no X1EFrameTrace property: is the boot-arg x1e-ftrace=1 set?" >&2
  exit 1
fi
echo "[collect-macos] $snaps snapshots -> $OUT" >&2
