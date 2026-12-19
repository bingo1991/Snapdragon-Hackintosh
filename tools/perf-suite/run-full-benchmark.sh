#!/usr/bin/env bash
# End-to-end reproducible performance & smoothness benchmark suite for X1E macOS
# Covers:
#   1. System / GPU / Display / DCVS / LLCC / Watchdog telemetry snapshot
#   2. Custom Metal & OpenCL microbenchmark (BW, ALU, Dispatch, Submit, SGEMM, 3K 6-pass Blur)
#   3. HiDPI display modes enumeration (including refresh rates & active backing resolution)
#   4. Safari Start Page translucent backdrop 15s window drag smoothness + X1EFrameTrace + WindowServer sample
#   5. Optional Geekbench 7 Metal & OpenCL full runs (--with-gb7)
#
# Usage:
#   run-full-benchmark.sh <output-dir> [--with-gb7] [--target user@asus.local]
set -euo pipefail

OUT="${1:?usage: run-full-benchmark.sh <output-dir> [--with-gb7] [--target user@host]}"
shift || true
WITH_GB7=0
TARGET="user@asus.local"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --with-gb7) WITH_GB7=1; shift ;;
    --target) TARGET="$2"; shift 2 ;;
    *) echo "Unknown arg: $1" >&2; exit 2 ;;
  esac
done

KEY="${X1E_LAB_KEY:-$HOME/.ssh/id_ed25519}"
SSH=(ssh -i "$KEY" -o IdentitiesOnly=yes -o ConnectTimeout=5)
mkdir -p "$OUT"

echo "==> [1/4] Collecting system, GPU, LLCC, and display telemetry -> $OUT/sysinfo.txt"
"${SSH[@]}" "$TARGET" '
  echo "=== Kernel & Boot Args ==="
  uname -a
  sysctl -n kern.bootargs
  echo "=== Sysctl Knobs ==="
  for k in debug.x1e_boot_wdog debug.x1e_gpu_opp_lock debug.x1e_gpu_dcvs_swap_opp \
           debug.x1e_gpu_2m_pages debug.x1e_gpu_llcc debug.x1e_ddr_bw_floor debug.x1e_gpu_slumber; do
    printf "  %-30s = %s\n" "$k" "$(sysctl -n "$k" 2>/dev/null || echo N/A)"
  done
  echo "=== NativeAdrenoGpuPublished ==="
  ioreg -lw0 -r -c NativeAdrenoGpuPublished 2>/dev/null | grep -E "X1EGpu|X1EScanout" | sed "s/^/  /" || true
  echo "=== XnuDisplay ==="
  ioreg -lw0 -r -c XnuDisplay 2>/dev/null | grep -E "X1EDpu|IOMFBScaling|DisplayAttributes" | head -n 40 | sed "s/^/  /" || true
  echo "=== HiDPI Modes (/tmp/list_modes) ==="
  if [ -x /tmp/list_modes ]; then /tmp/list_modes; fi
' > "$OUT/sysinfo.txt" 2>&1

echo "==> [2/4] Running GPU microbenchmark (DCVS + OPP=11 locked)..."
"${SSH[@]}" "$TARGET" '/tmp/gpu_microbench' > "$OUT/microbench-dcvs.txt" 2>&1
"${SSH[@]}" "$TARGET" 'sudo -n sysctl -w debug.x1e_gpu_opp_lock=11 >/dev/null 2>&1; /tmp/gpu_microbench; sudo -n sysctl -w debug.x1e_gpu_opp_lock=0 >/dev/null 2>&1' > "$OUT/microbench-opp11.txt" 2>&1
grep -E "METAL_DEVICE|OPENCL_GPU|BENCH_" "$OUT/microbench-opp11.txt"

echo "==> [3/4] Running 15s Safari Start Page backdrop window drag smoothness test..."
"${SSH[@]}" "$TARGET" '
  open -a Safari >/dev/null 2>&1 || true
  sleep 2
  sudo -n sysctl -w debug.x1e_ftrace_enable=1 >/dev/null 2>&1 || true
  if [ -x /tmp/auto_safari_drag ]; then
    /tmp/auto_safari_drag --seconds 15
  else
    echo "WARN: /tmp/auto_safari_drag not present"
  fi
  sudo -n sysctl -w debug.x1e_ftrace_publish=2 >/dev/null 2>&1 || true
  sudo -n sysctl -w debug.x1e_ftrace_enable=0 >/dev/null 2>&1 || true
' > "$OUT/safari-drag.txt" 2>&1
tail -n 20 "$OUT/safari-drag.txt"

if [ "$WITH_GB7" = "1" ]; then
  echo "==> [4/4] Running Geekbench 7 Metal & OpenCL..."
  for api in metal opencl; do
    echo "    -> Geekbench 7 $api..."
    "${SSH[@]}" "$TARGET" "python3 -u - <<'PY'
import subprocess, time, sys
t0 = time.time()
p = subprocess.Popen(['/Applications/Geekbench 7.app/Contents/Resources/geekbench_aarch64', '--gpu', '$api'],
                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
for line in p.stdout:
    print(f'[{time.time()-t0:6.2f}s] {line}', end='', flush=True)
sys.exit(p.wait())
PY" > "$OUT/gb7-${api}.log" 2>&1
    grep "GPU Score" "$OUT/gb7-${api}.log" || true
  done
else
  echo "==> [4/4] Skipping Geekbench 7 (pass --with-gb7 to include)"
fi

echo "=== FULL_BENCHMARK_DONE: $OUT ==="
