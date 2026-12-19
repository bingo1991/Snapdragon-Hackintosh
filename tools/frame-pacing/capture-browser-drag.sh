#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Capture a synchronized 90 Hz real-browser-window-drag profile from the X1E macOS target:
#   - Pre/post gpu-counters.sh (X1EHidIrq, X1ESurfFence, X1EGpuPreempt, X1EDpuFlips, X1EScanoutSync)
#   - Zero-interference X1EFrameTrace v2 (collect-macos.sh, interval=0) + report.py --hz 90
#   - 5-second WindowServer `sample` (1 ms) + top CPU processes (WindowServer / Safari / Chrome)
#   - Automatic ws_main_thread breakdown + vsync_callback mutex-wait + top-15 pure CPU leaves
#
# Usage:
#   bash tools/frame-pacing/capture-browser-drag.sh <run_name> [duration_s=15] [hz=90]
#   bash tools/frame-pacing/capture-browser-drag.sh --parse-sample <sample.txt>
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

parse_ws_sample() {
  local sample_file="$1"
  python3 - "$sample_file" <<'PY'
import re, sys
from collections import Counter

path = sys.argv[1]
with open(path, encoding="utf-8", errors="replace") as f:
    text = f.read()

m_main = re.search(r'(    \d+ Thread_\d+: ws_main_thread.*?)(?=\n    \d+ Thread_|\nTotal number in stack)', text, re.S)
m_disp = re.search(r'(    \d+ Thread_\d+: com\.apple\.coreanimation\.display\.external-0.*?)(?=\n    \d+ Thread_|\nTotal number in stack)', text, re.S)

def max_hit(sec, pattern):
    best = 0
    for l in sec.splitlines():
        if re.search(pattern, l):
            m = re.search(r'\b(\d+)\s+\S', l)
            if m:
                best = max(best, int(m.group(1)))
    return best

def sum_hits_at_calls(sec, pattern):
    total = 0
    for l in sec.splitlines():
        if re.search(pattern, l):
            m = re.search(r'\b(\d+)\s+\S', l)
            if m:
                total += int(m.group(1))
    return total

print(f"=== WindowServer Sample Summary: {path} ===")
if m_main:
    ms = m_main.group(1)
    tot = max_hit(ms, r'ws_main_thread')
    upd = sum_hits_at_calls(ms, r'\bCGXUpdateDisplay\b')
    fls = sum_hits_at_calls(ms, r'\bMetalContext::Flush\b')
    car = sum_hits_at_calls(ms, r'\bCARenderOGLRenderDisplayWithOptions\b')
    prep = sum_hits_at_calls(ms, r'\bWS::Updater::prepare_coreanimation\b')
    print(f"ws_main_thread total={tot}: CGXUpdateDisplay={upd} ({upd*100.0/max(tot,1):.1f}%), "
          f"CARenderOGL={car} ({car*100.0/max(tot,1):.1f}%), "
          f"MetalContext::Flush/commit={fls} ({fls*100.0/max(tot,1):.1f}%), "
          f"prepare_CA={prep} ({prep*100.0/max(tot,1):.1f}%)")

    lines = ms.splitlines()
    leaves = Counter()
    for i, l in enumerate(lines):
        m2 = re.search(r'^(\s*[\+\!\:\| ]*?)(\d+)\s+(.*)$', l)
        if not m2:
            continue
        prefix, cnt, body = m2.group(1), int(m2.group(2)), m2.group(3)
        is_leaf = True
        if i + 1 < len(lines):
            m3 = re.search(r'^(\s*[\+\!\:\| ]*?)(\d+)\s+(.*)$', lines[i+1])
            if m3 and len(m3.group(1)) > len(prefix):
                is_leaf = False
        if is_leaf:
            sym = re.sub(r'\s+\[0x[0-9a-f]+\]$', '', body)
            leaves[sym] += cnt
    print("Top 15 ws_main_thread leaves:")
    for sym, c in leaves.most_common(15):
        print(f"  {c:4d}  {sym}")

if m_disp:
    ds = m_disp.group(1)
    dtot = max_hit(ds, r'com\.apple\.coreanimation\.display\.external-0')
    vwait = sum_hits_at_calls(ds, r'vsync_callback')
    mwait = sum_hits_at_calls(ds, r'__psynch_mutexwait')
    print(f"display.external-0 total={dtot}: vsync_callback={vwait} ({vwait*100.0/max(dtot,1):.1f}%), "
          f"__psynch_mutexwait={mwait} ({mwait*100.0/max(dtot,1):.1f}%)")
PY
}

if [ "${1:-}" = "--parse-sample" ]; then
  parse_ws_sample "$2"
  exit 0
fi

RUN_NAME="${1:?Usage: capture-browser-drag.sh <run_name> [duration_s=15] [hz=90]}"
DUR="${2:-15}"
HZ="${3:-90}"
MAC_HOST="${MAC_HOST:-user@asus.local}"
SSH_KEY="${SSH_KEY:-$HOME/.ssh/id_ed25519}"
OUT_DIR="${X1E_DRAG_OUT_DIR:-$ROOT/build/frame-pacing/$RUN_NAME}"
mkdir -p "$OUT_DIR"

SSH_OPTS=(-n -i "$SSH_KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=5)

echo "==> [1/5] Pre-drag counters snapshot -> $OUT_DIR/counters-before.txt"
X1E_MACOS_HOST="$MAC_HOST" bash "$ROOT/tools/lab/gpu-counters.sh" "$OUT_DIR/counters-before.txt"

echo "==> [2/5] Capturing ${DUR}s zero-interference X1EFrameTrace + 5s WindowServer sample..."
echo "    >>> START DRAGGING THE BROWSER WINDOW CONTINUOUSLY NOW! <<<"

(
  sleep 3
  ssh "${SSH_OPTS[@]}" "$MAC_HOST" \
    'WS_PID=$(pgrep -x WindowServer | head -n1); sudo -n sample "$WS_PID" 5 1 -f /tmp/ws-drag-sample.txt >/dev/null 2>&1; cat /tmp/ws-drag-sample.txt 2>/dev/null || true; rm -f /tmp/ws-drag-sample.txt' \
    > "$OUT_DIR/ws-sample.txt"
) &
SAMPLE_PID=$!

(
  for t in 2 5 8 11; do
    sleep 3
    echo "=== ps @ +${t}s ==="
    ssh "${SSH_OPTS[@]}" "$MAC_HOST" \
      'ps -Ao pid,pcpu,pmem,comm -r | head -n 15'
  done
) > "$OUT_DIR/ps-top.txt" &
PS_PID=$!

FTRACE_OK=1
if ! X1E_MACOS_HOST="$MAC_HOST" X1E_COLLECT_INTERVAL="${X1E_COLLECT_INTERVAL:-3}" \
  bash "$ROOT/tools/frame-pacing/collect-macos.sh" "$DUR" "$OUT_DIR/ktrace.plists"; then
  FTRACE_OK=0
  echo "[capture-browser-drag] NOTE: X1EFrameTrace unavailable (x1e-ftrace=0); skipping ktrace report." >&2
fi

wait "$SAMPLE_PID" || true
wait "$PS_PID" || true

echo "==> [3/5] Post-drag counters snapshot -> $OUT_DIR/counters-after.txt"
X1E_MACOS_HOST="$MAC_HOST" bash "$ROOT/tools/lab/gpu-counters.sh" "$OUT_DIR/counters-after.txt"

if [ "$FTRACE_OK" = "1" ] && [ -s "$OUT_DIR/ktrace.plists" ]; then
  echo "==> [4/5] Generating frame-pacing report (--hz $HZ)..."
  python3 "$ROOT/tools/frame-pacing/report.py" "$OUT_DIR/ktrace.plists" --hz "$HZ" | tee "$OUT_DIR/report.txt"
else
  echo "==> [4/5] Skipped frame-pacing ktrace report (ftrace off)."
fi

echo "==> [5/5] Analyzing WindowServer sample..."
if [ -s "$OUT_DIR/ws-sample.txt" ]; then
  parse_ws_sample "$OUT_DIR/ws-sample.txt" | tee "$OUT_DIR/ws-sample-summary.txt"
else
  echo "WARN: ws-sample.txt is empty" >&2
fi

echo "Done! All outputs saved under: $OUT_DIR"
