#!/usr/bin/env python3
"""
Custom synchronized profiler for "Safari Start Page drag within seconds of launching an app".
Captures:
  1. Per-frame CADisplayLink intervals (via /Users/xnu/bench/auto_safari_drag) sliced into 1s buckets
     so spikes in the 0-5s post-launch window are isolated quantitatively.
  2. Synchronized 250ms hardware telemetry: CPU 3-cluster freqs/util, GPU freq/OPP/BwIdx/BusyPct/
     Preempt/ScanoutSync/IrqTimeouts/Contig2mMiB, vm_stat pagefaults/pageins/compressions, top CPU procs.
  3. Kernel X1EFrameTrace (submit->ready->flip) before/after counters.
  4. WindowServer 4s 1ms call-stack sample during the launch+drag window.
"""
import argparse, json, os, re, statistics, subprocess, sys, time
from pathlib import Path

def ssh_cmd(host, key, cmd, timeout=45):
    args = [
        "ssh", "-n", "-i", key,
        "-o", "IdentitiesOnly=yes",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "ConnectTimeout=5",
        host, cmd
    ]
    return subprocess.run(args, capture_output=True, text=True, timeout=timeout)

def scp_from(host, key, remote_path, local_path):
    # Support IPv6 link-local user@fe80::...%enu1 -> user@[fe80::...%enu1]:path
    if "@" in host and ":" in host.split("@", 1)[1]:
        u, h = host.split("@", 1)
        src = f"{u}@[{h}]:{remote_path}"
    else:
        src = f"{host}:{remote_path}"
    args = [
        "scp", "-q", "-i", key,
        "-o", "IdentitiesOnly=yes",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "BatchMode=yes",
        src, str(local_path)
    ]
    subprocess.run(args, check=True, timeout=30)

def analyze_intervals(intervals_ms, bucket_sec=1.0):
    if not intervals_ms:
        return {}
    s = sorted(intervals_ms)
    n = len(s)
    def pct(p):
        idx = min(n - 1, max(0, int(round(p * (n - 1)))))
        return s[idx]
    tot_ms = sum(intervals_ms)
    avg_fps = (n * 1000.0 / tot_ms) if tot_ms > 0 else 0.0
    # 1% low = average of slowest 1% frames
    slow_cnt = max(1, int(round(n * 0.01)))
    one_pct_low_ms = sum(s[-slow_cnt:]) / slow_cnt
    one_pct_low_fps = 1000.0 / one_pct_low_ms if one_pct_low_ms > 0 else 0.0

    # Time-bucket breakdown (0-1s, 1-2s, ...)
    buckets = []
    t_acc = 0.0
    cur = []
    b_idx = 0
    for dt in intervals_ms:
        cur.append(dt)
        t_acc += dt
        while t_acc >= (b_idx + 1) * bucket_sec * 1000.0:
            bs = sorted(cur)
            buckets.append({
                "sec": b_idx,
                "frames": len(cur),
                "avg_fps": round(len(cur) * 1000.0 / sum(cur), 2) if cur else 0.0,
                "p95_ms": round(bs[min(len(bs)-1, int(len(bs)*0.95))], 2),
                "max_ms": round(bs[-1], 2),
                "gt14": sum(1 for x in cur if x > 14.0),
                "gt16": sum(1 for x in cur if x > 16.7),
                "gt22": sum(1 for x in cur if x > 22.2),
            })
            cur = []
            b_idx += 1
    if cur:
        bs = sorted(cur)
        buckets.append({
            "sec": b_idx,
            "frames": len(cur),
            "avg_fps": round(len(cur) * 1000.0 / sum(cur), 2),
            "p95_ms": round(bs[min(len(bs)-1, int(len(bs)*0.95))], 2),
            "max_ms": round(bs[-1], 2),
            "gt14": sum(1 for x in cur if x > 14.0),
            "gt16": sum(1 for x in cur if x > 16.7),
            "gt22": sum(1 for x in cur if x > 22.2),
        })

    return {
        "frames": n,
        "avg_fps": round(avg_fps, 2),
        "one_pct_low_fps": round(one_pct_low_fps, 2),
        "p50_ms": round(pct(0.50), 2),
        "p95_ms": round(pct(0.95), 2),
        "p99_ms": round(pct(0.99), 2),
        "max_ms": round(s[-1], 2),
        "gt14_cnt": sum(1 for x in s if x > 14.0),
        "gt16_cnt": sum(1 for x in s if x > 16.7),
        "gt22_cnt": sum(1 for x in s if x > 22.2),
        "gt16_pct": round(100.0 * sum(1 for x in s if x > 16.7) / n, 2),
        "buckets": buckets,
    }

def run_scenario(host, key, out_dir, name, launch_apps, dur=10, launch_delay=1.0, sample_ws=True):
    sdir = Path(out_dir) / name
    sdir.mkdir(parents=True, exist_ok=True)
    remote_json = f"/tmp/x1e_drag_{name}.json"
    remote_telem = f"/tmp/x1e_telem_{name}.log"
    remote_ws = f"/tmp/x1e_ws_{name}.sample"
    remote_ftrace = f"/tmp/x1e_ftrace_{name}.plist"

    # Build remote script
    kill_cmds = []
    open_cmds = []
    for app in launch_apps:
        kill_cmds.append(f'osascript -e \'tell application "{app}" to quit\' 2>/dev/null || true')
        kill_cmds.append(f'pkill -x "{app}" 2>/dev/null || true')
        open_cmds.append(f'open -g -a "{app}" &')

    kill_block = "\n".join(kill_cmds) if kill_cmds else ":"
    open_block = "\n".join(open_cmds) if open_cmds else ":"

    remote_script = f"""
set -u
rm -f "{remote_json}" "{remote_telem}" "{remote_ws}" "{remote_ftrace}"
# Ensure Safari Start Page window exists, is frontmost and sized consistently
osascript -e 'tell application "Safari"
  activate
  if (count of windows) is 0 then
    make new document
  end if
  set bounds of window 1 to {{160, 80, 1280, 780}}
end tell' 2>/dev/null || true
{kill_block}
sleep 1.2
osascript -e 'tell application "Safari" to activate' 2>/dev/null || true
sleep 0.5

# Snapshot pre-run counters
echo "=== PRE_COUNTERS ===" > "{remote_telem}"
ioreg -lw0 -r -c NativeAdrenoGpuPublished 2>/dev/null | grep -E "X1EGpu(FreqMHz|OppIdx|BwIdx|DcvsBusyPct|DcvsChanges|Preempt|IrqTimeouts|ManifestSubmits|Contig2mMiB|PtPagesUsed|PtL2Blocks|Resets)|X1EScanoutSync" >> "{remote_telem}" || true
vm_stat >> "{remote_telem}"

# Enable ftrace cleanly
sudo -n sysctl -w debug.x1e_ftrace_enable=1 >/dev/null 2>&1 || true

# Start 250ms hardware telemetry sampler
(
  for i in $(seq 1 {int(dur * 4 + 4)}); do
    ts=$(python3 -c 'import time; print(f"{{time.monotonic():.3f}}")')
    cpu=$(sysctl -n debug.x1e_cpufreq_clusters 2>/dev/null || echo NA)
    gpu=$(ioreg -lw0 -r -c NativeAdrenoGpuPublished 2>/dev/null | awk -F= '/X1EGpuFreqMHz|X1EGpuOppIdx|X1EGpuBwIdx|X1EGpuDcvsBusyPct|X1EGpuIrqTimeouts|X1EGpuPreempt|X1EScanoutSync/{{gsub(/^[ \t|"]+/,"",$1); gsub(/"/,"",$1); gsub(/^[ \t]+/,"",$2); printf "%s=%s ",$1,$2}}')
    top3=$(ps -Ao pid,pcpu,comm -r | sed -n '2,6p' | awk '{{printf "%s(%s%%) ", $3, $2}}')
    echo "T=$ts CPU=[$cpu] GPU=[$gpu] TOP=[$top3]" >> "{remote_telem}"
    sleep 0.25
  done
) &
TELEM_PID=$!

# Schedule app launches at T+{launch_delay}s (while Safari is being dragged!)
(
  sleep {launch_delay}
  echo "=== LAUNCH_TRIGGER at $(python3 -c 'import time; print(f"{{time.monotonic():.3f}}")') ===" >> "{remote_telem}"
  {open_block}
  # Keep Safari active/visible if launch stole focus after 0.8s
  sleep 0.8
  osascript -e 'tell application "Safari" to activate' 2>/dev/null || true
) &
LAUNCH_PID=$!

# Optional WindowServer 4s sample covering launch burst
WS_SAMPLE_PID=""
if [ "{1 if sample_ws else 0}" = "1" ]; then
  (
    sleep {max(0.2, launch_delay - 0.2):.2f}
    WS_PID=$(pgrep -x WindowServer | head -n1)
    sudo -n sample "$WS_PID" 4 1 -f "{remote_ws}" >/dev/null 2>&1 || true
  ) &
  WS_SAMPLE_PID=$!
fi

# Run auto_safari_drag for {dur}s
/Users/xnu/bench/auto_safari_drag --seconds {dur} --label "{name}" --out "{remote_json}" > /tmp/x1e_drag_stdout.txt 2>&1
DRAG_RC=$?

wait "$LAUNCH_PID" 2>/dev/null || true
wait "$TELEM_PID" 2>/dev/null || true
[ -n "$WS_SAMPLE_PID" ] && wait "$WS_SAMPLE_PID" 2>/dev/null || true

# Snapshot post-run counters + ftrace
echo "=== POST_COUNTERS ===" >> "{remote_telem}"
ioreg -lw0 -r -c NativeAdrenoGpuPublished 2>/dev/null | grep -E "X1EGpu(FreqMHz|OppIdx|BwIdx|DcvsBusyPct|DcvsChanges|Preempt|IrqTimeouts|ManifestSubmits|Contig2mMiB|PtPagesUsed|PtL2Blocks|Resets)|X1EScanoutSync" >> "{remote_telem}" || true
vm_stat >> "{remote_telem}"
sudo -n sysctl -w debug.x1e_ftrace_publish=1 >/dev/null 2>&1 || true
sleep 0.2
ioreg -a -r -c AppleParavirtDisplay -k X1EFrameTrace -d 1 2>/dev/null > "{remote_ftrace}" || true
sudo -n sysctl -w debug.x1e_ftrace_enable=0 >/dev/null 2>&1 || true

echo "DRAG_RC=$DRAG_RC"
cat /tmp/x1e_drag_stdout.txt
"""
    res = ssh_cmd(host, key, remote_script, timeout=int(dur + 40))
    (sdir / "runner.log").write_text(res.stdout + "\nSTDERR:\n" + res.stderr)
    for rpath, lpath in [(remote_json, sdir / "drag.json"), (remote_telem, sdir / "telemetry.log"), (remote_ws, sdir / "ws.sample"), (remote_ftrace, sdir / "ftrace.plist")]:
        try:
            scp_from(host, key, rpath, lpath)
        except Exception as e:
            print(f"[{name}] warn: failed to fetch {rpath}: {e}", file=sys.stderr)

    summary = {"name": name, "launch_apps": launch_apps}
    if (sdir / "drag.json").exists():
        data = json.loads((sdir / "drag.json").read_text())
        iv = data.get("intervals_ms", [])
        summary.update(analyze_intervals(iv))
    (sdir / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False))
    return summary

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="xnu@fe80::1c03:7a86:ca3f:dcc6%enu1")
    ap.add_argument("--key", default=os.path.expanduser("~/.ssh/id_ed25519"))
    ap.add_argument("--out", required=True)
    ap.add_argument("--dur", type=int, default=10)
    ap.add_argument("--scenarios", default="idle,maps_photos,sys_settings,heavy_multi")
    ap.add_argument("--no-ws-sample", action="store_true")
    args = ap.parse_args()

    scen_map = {
        "idle": [],
        "maps_photos": ["Maps", "Photos"],
        "sys_settings": ["System Settings", "Notes"],
        "heavy_multi": ["Maps", "Photos", "System Settings", "Activity Monitor"],
    }
    results = []
    for sc in args.scenarios.split(","):
        sc = sc.strip()
        if not sc: continue
        apps = scen_map.get(sc, [sc])
        print(f"==> Running scenario '{sc}' (launch={apps}, dur={args.dur}s, sample_ws={not args.no_ws_sample})...")
        r = run_scenario(args.host, args.key, args.out, sc, apps, dur=args.dur, sample_ws=not args.no_ws_sample)
        results.append(r)
        print(f"    avg={r.get('avg_fps')} FPS | 1%low={r.get('one_pct_low_fps')} FPS | "
              f"p95={r.get('p95_ms')}ms p99={r.get('p99_ms')}ms max={r.get('max_ms')}ms | "
              f">16.7ms={r.get('gt16_cnt')} ({r.get('gt16_pct')}%) | >22ms={r.get('gt22_cnt')}")
        for b in r.get("buckets", []):
            if b["gt14"] > 0 or b["max_ms"] > 13.5:
                print(f"      t={b['sec']}s..{b['sec']+1}s: fps={b['avg_fps']} p95={b['p95_ms']}ms max={b['max_ms']}ms (>14:{b['gt14']}, >16.7:{b['gt16']}, >22:{b['gt22']})")
    Path(args.out, "all_summary.json").write_text(json.dumps(results, indent=2, ensure_ascii=False))

if __name__ == "__main__":
    main()
