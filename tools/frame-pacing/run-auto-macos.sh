#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Unattended frame-pacing run on bare-metal macOS (or Mac reference):
# - Opens a single dedicated Safari window and reuses its tab across workloads (closes the window on exit via trap).
# - Snapshots GPU/display counters before and after via tools/lab/gpu-counters.sh.
# - Collects kernel X1EFrameTrace (if enabled) + per-second GPU MHz & WindowServer %CPU.
# - Reads rAF JSON back via Safari window title (&title=json), then runs report.py.
#
# Usage: tools/frame-pacing/run-auto-macos.sh <label> <out_dir> [seconds=30] [workloads=idle,drag,scroll,glass,canvas] [--no-ktrace]
set -euo pipefail

LABEL="${1:?label}"
OUT="${2:?out dir}"
SECS="${3:-30}"
WORKLOADS="${4:-idle,drag,scroll,glass,canvas}"
NO_KTRACE="${5:-}"
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KEY="${X1E_LAB_KEY:-$HOME/.ssh/id_ed25519}"
MACOS_HOST="${X1E_MACOS_HOST:-user@asus.local}"
SSH=(ssh -i "$KEY" -o IdentitiesOnly=yes -o ConnectTimeout=5 -o BatchMode=yes "$MACOS_HOST")

case "$SECS" in (*[!0-9]*|'') echo "seconds must be a number" >&2; exit 2;; esac
case "$LABEL" in (*[!A-Za-z0-9._-]*) echo "label: letters, digits, . _ - only" >&2; exit 2;; esac
mkdir -p "$OUT"

if [ "$NO_KTRACE" != "--no-ktrace" ] && [ -x "$ROOT/tools/lab/gpu-counters.sh" ]; then
  X1E_MACOS_HOST="$MACOS_HOST" "$ROOT/tools/lab/gpu-counters.sh" "$OUT/counters-before.txt" || true
fi

scp -q -i "$KEY" -o IdentitiesOnly=yes "$HERE/frame-pacing.html" "$MACOS_HOST:/tmp/fp.html"

# Create one dedicated Safari window and remember its numeric ID so we never leak extra tabs.
WIN_ID="$("${SSH[@]}" "osascript -e 'tell application \"Safari\"
  activate
  make new document with properties {URL:\"about:blank\"}
  return id of front window
end tell'" 2>/dev/null | tr -d '[:space:]')"

cleanup() {
  if [ -n "${WIN_ID:-}" ]; then
    "${SSH[@]}" "osascript -e 'tell application \"Safari\" to close (every window whose id is $WIN_ID)'" >/dev/null 2>&1 || true
  fi
  "${SSH[@]}" "rm -f /tmp/fp.html" >/dev/null 2>&1 || true
}
trap cleanup EXIT

IFS=, read -r -a LIST <<< "$WORKLOADS"
for w in "${LIST[@]}"; do
  case "$w" in (idle|drag|scroll|glass|canvas) ;; (*) echo "unknown workload $w" >&2; exit 2;; esac
  echo "[run-auto] $w: ${SECS}s (Safari window id=$WIN_ID)" >&2
  url="file:///tmp/fp.html?auto=$w&seconds=$SECS&label=$LABEL&title=json"
  "${SSH[@]}" "osascript -e 'tell application \"Safari\" to set URL of current tab of window id $WIN_ID to \"$url\"'" >/dev/null
  # The page starts after 3 s and warms up for 2 s; record the kernel trace over the measured window.
  sleep 5
  if [ "$NO_KTRACE" != "--no-ktrace" ]; then
    X1E_MACOS_HOST="$MACOS_HOST" X1E_COLLECT_FREQ_OUT="$OUT/freq-$LABEL-$w.csv" \
      "$HERE/collect-macos.sh" "$SECS" "$OUT/ktrace-$LABEL-$w.plists" || echo "[run-auto] $w: kernel trace missing" >&2
  else
    sleep "$SECS"
  fi
  title() { "${SSH[@]}" "osascript -e 'tell application \"Safari\" to name of current tab of window id $WIN_ID'" 2>/dev/null || true; }
  n=""
  for _ in $(seq 1 30); do
    t="$(title)"
    if [[ "$t" =~ ^FPJ\ $w\ 0/([0-9]+)\  ]]; then n="${BASH_REMATCH[1]}"; break; fi
    sleep 1
  done
  json=""
  if [[ -n "$n" ]]; then
    for ((k = 0; k < n; k++)); do
      if ((k > 0)); then
        "${SSH[@]}" "osascript -e 'tell application \"Safari\" to set URL of current tab of window id $WIN_ID to \"$url#c=$k\"'" >/dev/null
      fi
      chunk=""
      for _ in $(seq 1 15); do
        t="$(title)"
        prefix="FPJ $w $k/$n "
        if [[ "$t" == "$prefix"* ]]; then chunk="${t#"$prefix"}"; break; fi
        sleep 0.3
      done
      [[ -n "$chunk" ]] || { echo "[run-auto] $w: chunk $k/$n missing" >&2; json=""; break; }
      json+="$chunk"
    done
  fi
  if [[ -n "$json" ]] && python3 -I -c 'import json,sys; json.loads(sys.stdin.read())' <<< "$json"; then
    printf '%s\n' "$json" > "$OUT/raf-$LABEL-$w.json"
    echo "[run-auto] $w: rAF result saved ($n chunks)" >&2
  else
    echo "[run-auto] $w: no complete rAF result in the title" >&2
  fi
  sleep 1
done

if [ "$NO_KTRACE" != "--no-ktrace" ] && [ -x "$ROOT/tools/lab/gpu-counters.sh" ]; then
  X1E_MACOS_HOST="$MACOS_HOST" "$ROOT/tools/lab/gpu-counters.sh" "$OUT/counters-after.txt" || true
fi

if ls "$OUT"/ktrace-"$LABEL"-*.plists "$OUT"/raf-"$LABEL"-*.json >/dev/null 2>&1; then
  EXTRA_ARGS=()
  if [ -f "$OUT/counters-before.txt" ] && [ -f "$OUT/counters-after.txt" ]; then
    EXTRA_ARGS+=(--counters "$OUT/counters-before.txt" "$OUT/counters-after.txt")
  fi
  python3 "$HERE/report.py" "$OUT"/ktrace-"$LABEL"-*.plists "$OUT"/raf-"$LABEL"-*.json \
    "${EXTRA_ARGS[@]}" --json "$OUT/report-$LABEL.json" > "$OUT/report-$LABEL.txt" || true
  echo "[run-auto] report -> $OUT/report-$LABEL.txt" >&2
fi
echo "[run-auto] done -> $OUT" >&2
