#!/usr/bin/env python3
"""
ui_smoothness_6layer.py — 六层联合 UI 流畅度诊断与“拖动帧时间 + 冷启动争抢”压测工具

严格遵守无凭据落盘原则：
- 仅使用 SSH 公钥认证；
- 靶机 sudo 密码仅从环境变量 X1E_SUDO_PASS 读取并通过 stdin 管道传递，绝不写入脚本、命令行参数、日志或报告。

测量覆盖六个层面：
  L1 合成路径与 WindowServer 优先级（X1EGpuPreempt r0/r1/trig/comp/lastUs, WindowServer PRI）
  L2 命令提交流水线与“交换早于 GPU 完成”竞态（X1EFrameTrace submit/program/ready/present/gpuWaitUs, X1EScanoutSync）
  L3 CPU 侧资源争抢（200ms 采样 3 簇频率/利用率 + launchservicesd/syspolicyd/kernel_task/Maps/WS CPU% + WS 1ms 调用栈）
  L4 Adreno 命令提交序列化等待与锁争用（X1EGpuIrqTimeouts/IrqFence/Submits + WS 栈内同步提交/IOKit 热点）
  L5 内存带宽与页大小/TLB 压力（X1EGpuTlb vaCalls/all/syncPolls/maxPoll, PtL2Blocks, vm_stat faults/pageins）
  L6 GPU DVFS 与实时性（每帧 X1EFrameTrace gpuMHz 分布, DcvsChanges/WakeBoosts/FailedVotes, DpuIrqLatMaxUs/Underrun）
"""
import argparse
import base64
import json
import os
import plistlib
import re
import statistics
import struct
import subprocess
import sys
import time
from collections import Counter
from pathlib import Path


def ssh_run(host, key, script, sudo_pass=None, timeout=60):
    b64 = base64.b64encode(script.encode("utf-8")).decode("ascii")
    remote_cmd = f"bash -c 'eval \"$(printf %s {b64} | base64 -d)\"'"
    args = [
        "ssh", "-i", key,
        "-o", "IdentitiesOnly=yes",
        "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=no",
        "-o", "UserKnownHostsFile=/dev/null",
        "-o", "ConnectTimeout=5",
        host, remote_cmd
    ]
    # Pass sudo password via stdin ONLY (never in argv, script text, or files)
    payload = (sudo_pass + "\n") if sudo_pass is not None else ""
    return subprocess.run(args, input=payload, capture_output=True, text=True, timeout=timeout)


def scp_from(host, key, remote_path, local_path):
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


def parse_ftrace_plist(plist_path):
    """Decode X1EFrameTrace v2 binary blob from ioreg -a plist."""
    raw = Path(plist_path).read_bytes()
    if not raw.strip():
        return None
    obj = plistlib.loads(raw)

    def find_blob(node):
        if isinstance(node, dict):
            if "X1EFrameTrace" in node and isinstance(node["X1EFrameTrace"], (bytes, bytearray)):
                return bytes(node["X1EFrameTrace"])
            for v in node.values():
                r = find_blob(v)
                if r:
                    return r
        elif isinstance(node, list):
            for v in node:
                r = find_blob(v)
                if r:
                    return r
        return None

    blob = find_blob(obj)
    if not blob or len(blob) < 32:
        return None
    magic, ver, rec_size, refresh_hz, panel_mhz, count, last_seq, merged, _ = struct.unpack_from("<4sHHIIIIII", blob, 0)
    if magic not in (b"TF1X", b"X1FT") or ver != 2 or rec_size != 48:
        return {"error": f"unexpected header magic={magic!r} ver={ver} rec_size={rec_size}"}

    if count > (len(blob) - 32) // rec_size:
        return {"error": "truncated frame trace"}
    records = []
    off = 32
    for _ in range(count):
        (seq, tick, submit_ns, prog_us, ready_us, pres_us,
         hw_frame, vbl_off_us, gpu_wait_us, gpu_mhz, flags, vbl_per_us) = struct.unpack_from("<IIQIIIIIIHHI", blob, off)
        off += 48
        records.append({
            "seq": seq,
            "tick": tick,
            "submit_ns": submit_ns,
            "program_us": prog_us,
            "ready_us": ready_us,
            "present_us": pres_us,
            "hw_frame": hw_frame,
            "vbl_offset_us": vbl_off_us,
            "gpu_wait_us": gpu_wait_us,
            "gpu_mhz": gpu_mhz,
            "flags": flags,
            "flipped": bool(flags & 1),
            "late_work": bool(flags & 2),
            "gpu_timeout": bool(flags & 4),
            "copy_failed": bool(flags & 8),
            "vbl_period_us": vbl_per_us,
        })

    return {
        "refresh_hz": refresh_hz,
        "panel_mhz": panel_mhz,
        "count": len(records),
        "last_seq": last_seq,
        "merged_total": merged,
        "records": records,
    }


def pct(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    n = len(sorted_vals)
    idx = min(n - 1, max(0, int(round(p * (n - 1)))))
    return sorted_vals[idx]


def analyze_ftrace(ft, window_start_ns=None, window_end_ns=None):
    if ft and "error" in ft:
        return {"error": ft["error"]}
    if not ft or "records" not in ft:
        return {"error": "no ftrace records"}
    if window_start_ns is not None and window_end_ns is not None and window_end_ns <= window_start_ns:
        return {"error": "invalid frame trace window"}
    recs = []
    for record in ft["records"]:
        timestamp = record["submit_ns"] + record["present_us"] * 1000
        if window_start_ns is not None and timestamp < window_start_ns:
            continue
        if window_end_ns is not None and timestamp > window_end_ns:
            continue
        recs.append(record)
    failures = {
        "gpu_timeout_cnt": sum(1 for record in recs if record["gpu_timeout"]),
        "copy_failed_cnt": sum(1 for record in recs if record.get("copy_failed")),
    }
    pres = [r for r in recs if r["present_us"] > 0]
    minimum = 10 if window_start_ns is not None or window_end_ns is not None else 2
    if len(pres) < minimum:
        return {"error": f"too few presented frames ({len(pres)})", "hw_pacing": failures}

    # Frame-to-frame present intervals
    intervals_ms = []
    hw_deltas = []
    t_first_ns = pres[0]["submit_ns"] + pres[0]["present_us"] * 1000
    bucket_map = {}

    for i in range(1, len(pres)):
        p0 = pres[i - 1]["submit_ns"] + pres[i - 1]["present_us"] * 1000
        p1 = pres[i]["submit_ns"] + pres[i]["present_us"] * 1000
        dt_ms = (p1 - p0) / 1e6
        if dt_ms <= 0:
            return {"error": "non-monotonic presentation timestamps"}
        intervals_ms.append(dt_ms)
        dhw = (pres[i]["hw_frame"] - pres[i - 1]["hw_frame"]) & 0xffffffff
        if dhw < 0x80000000 and (pres[i]["hw_frame"] or pres[i - 1]["hw_frame"]):
            hw_deltas.append(dhw)
        sec = int((p1 - t_first_ns) / 1e9)
        bucket_map.setdefault(sec, []).append((dt_ms, pres[i]))

    if not intervals_ms:
        return {"error": "no valid intervals"}

    s_dt = sorted(intervals_ms)
    n = len(s_dt)
    tot_ms = sum(intervals_ms)
    avg_fps = (n * 1000.0 / tot_ms) if tot_ms > 0 else 0.0
    slow_cnt = max(1, int(round(n * 0.01)))
    one_pct_low_fps = 1000.0 / (sum(s_dt[-slow_cnt:]) / slow_cnt)

    vbl_us = pres[-1]["vbl_period_us"] or 11111
    vbl_ms = vbl_us / 1000.0
    thresh_1_5x = round(vbl_ms * 1.5, 2)  # 16.67 ms @ 90Hz

    ready_ms = sorted(r["ready_us"] / 1000.0 for r in pres if r["ready_us"] > 0)
    present_lat_ms = sorted(r["present_us"] / 1000.0 for r in pres)
    gpu_wait_ms = sorted(r["gpu_wait_us"] / 1000.0 for r in pres)
    vbl_off_ms = sorted(r["vbl_offset_us"] / 1000.0 for r in pres)
    mhz_list = sorted(r["gpu_mhz"] for r in pres if r["gpu_mhz"] > 0)

    one_to_one = sum(1 for d in hw_deltas if d == 1)
    missed = sum(1 for d in hw_deltas if d > 1)
    late_cnt = sum(1 for r in pres if r["late_work"])

    buckets = []
    for sec in sorted(bucket_map.keys()):
        items = bucket_map[sec]
        dts = sorted(x[0] for x in items)
        gws = sorted(x[1]["gpu_wait_us"] / 1000.0 for x in items)
        rds = sorted(x[1]["ready_us"] / 1000.0 for x in items if x[1]["ready_us"] > 0)
        mhzs = [x[1]["gpu_mhz"] for x in items if x[1]["gpu_mhz"] > 0]
        btot = sum(dts)
        buckets.append({
            "sec": sec,
            "frames": len(dts),
            "avg_fps": round(len(dts) * 1000.0 / btot, 2) if btot > 0 else 0.0,
            "p50_ms": round(pct(dts, 0.50), 2),
            "p95_ms": round(pct(dts, 0.95), 2),
            "p99_ms": round(pct(dts, 0.99), 2),
            "max_ms": round(dts[-1], 2),
            "gt_1_5x": sum(1 for x in dts if x > thresh_1_5x),
            "gpu_wait_p95_ms": round(pct(gws, 0.95), 2) if gws else 0.0,
            "ready_p95_ms": round(pct(rds, 0.95), 2) if rds else 0.0,
            "gpu_mhz_min": min(mhzs) if mhzs else 0,
            "gpu_mhz_p50": int(pct(sorted(mhzs), 0.50)) if mhzs else 0,
        })

    return {
        "refresh_hz": ft["refresh_hz"],
        "vbl_ms": round(vbl_ms, 2),
        "thresh_1_5x_ms": thresh_1_5x,
        "frames": n,
        "avg_fps": round(avg_fps, 2),
        "one_pct_low_fps": round(one_pct_low_fps, 2),
        "interval_ms": {
            "p50": round(pct(s_dt, 0.50), 2),
            "p95": round(pct(s_dt, 0.95), 2),
            "p99": round(pct(s_dt, 0.99), 2),
            "max": round(s_dt[-1], 2),
            "gt_1_5x_cnt": sum(1 for x in s_dt if x > thresh_1_5x),
            "gt_1_5x_pct": round(100.0 * sum(1 for x in s_dt if x > thresh_1_5x) / n, 2),
            "gt_2x_cnt": sum(1 for x in s_dt if x > vbl_ms * 2.0),
        },
        "hw_pacing": {
            "one_to_one_pct": round(100.0 * one_to_one / len(hw_deltas), 2) if hw_deltas else 0.0,
            "missed_vblank_pct": round(100.0 * missed / len(hw_deltas), 2) if hw_deltas else 0.0,
            "late_work_cnt": late_cnt,
            **failures,
        },
        "pipeline_ms": {
            "ready_p50": round(pct(ready_ms, 0.50), 2) if ready_ms else 0.0,
            "ready_p95": round(pct(ready_ms, 0.95), 2) if ready_ms else 0.0,
            "ready_p99": round(pct(ready_ms, 0.99), 2) if ready_ms else 0.0,
            "ready_max": round(ready_ms[-1], 2) if ready_ms else 0.0,
            "present_p50": round(pct(present_lat_ms, 0.50), 2),
            "present_p95": round(pct(present_lat_ms, 0.95), 2),
            "present_p99": round(pct(present_lat_ms, 0.99), 2),
            "gpu_wait_p50": round(pct(gpu_wait_ms, 0.50), 2),
            "gpu_wait_p95": round(pct(gpu_wait_ms, 0.95), 2),
            "gpu_wait_p99": round(pct(gpu_wait_ms, 0.99), 2),
            "gpu_wait_max": round(gpu_wait_ms[-1], 2),
            "vbl_offset_p50": round(pct(vbl_off_ms, 0.50), 2),
            "vbl_offset_p95": round(pct(vbl_off_ms, 0.95), 2),
        },
        "gpu_dvfs_mhz": {
            "min": mhz_list[0] if mhz_list else 0,
            "p10": pct(mhz_list, 0.10) if mhz_list else 0,
            "p50": pct(mhz_list, 0.50) if mhz_list else 0,
            "p95": pct(mhz_list, 0.95) if mhz_list else 0,
            "max": mhz_list[-1] if mhz_list else 0,
            "below_1250_pct": round(100.0 * sum(1 for m in mhz_list if m < 1250) / len(mhz_list), 2) if mhz_list else 0.0,
        },
        "buckets": buckets,
    }


def parse_kv_counters(text):
    out = {}
    for line in text.splitlines():
        m = re.search(r'"(X1E\w+)"\s*=\s*(.+)$', line)
        if m:
            k, v = m.group(1), m.group(2).strip().strip('"')
            if v.isdigit():
                out[k] = int(v)
            else:
                out[k] = v
    # Parse nested key=val strings
    for sk in ("X1EGpuPreempt", "X1EGpuTlb", "X1EScanoutSync"):
        if sk in out and isinstance(out[sk], str):
            for km in re.finditer(r'(\w+)=(\d+)', out[sk]):
                out[f"{sk}.{km.group(1)}"] = int(km.group(2))
    # Parse vm_stat lines
    for line in text.splitlines():
        vm = re.match(r'^([^:]+):\s+(\d+)\.$', line.strip())
        if vm:
            out[f"vm.{vm.group(1).strip()}"] = int(vm.group(2))
    return out


def diff_counters(pre, post):
    d = {}
    for k, v in post.items():
        if isinstance(v, int) and isinstance(pre.get(k), int):
            d[k] = v - pre[k]
    return d


def parse_ws_sample(sample_path):
    """Extract top hotspots & blocking frames on WindowServer main / submit threads."""
    if not Path(sample_path).exists():
        return {}
    text = Path(sample_path).read_text(errors="replace")
    # Split into thread sections
    threads = re.split(r'\n\s{4}(\d+)\s+Thread_', text)
    res = {"total_threads": (len(threads) - 1) // 2, "hot_threads": []}
    for i in range(1, len(threads) - 1, 2):
        samples = int(threads[i])
        body = threads[i + 1]
        first_line = body.splitlines()[0] if body else ""
        # Check key signatures in this thread
        sigs = {
            "ws_main": "ws_main_thread" in first_line or "CGXRunOneServicesPass" in body,
            "CGXUpdateDisplay": len(re.findall(r'CGXUpdateDisplay', body)),
            "IOConnectCallMethod": sum(int(m) for m in re.findall(r'(\d+)\s+IOConnectCallMethod', body)),
            "mach_msg2_trap": sum(int(m) for m in re.findall(r'(\d+)\s+mach_msg2_trap', body)),
            "psynch_mutexwait": sum(int(m) for m in re.findall(r'(\d+)\s+__psynch_mutexwait', body)),
            "psynch_cvwait": sum(int(m) for m in re.findall(r'(\d+)\s+__psynch_cvwait', body)),
            "semaphore_wait": sum(int(m) for m in re.findall(r'(\d+)\s+semaphore_wait_trap', body)),
            "nm_v2_commit": sum(int(m) for m in re.findall(r'(\d+)\s+.*nm_v2_batch_commit', body)),
            "waitUntil": sum(int(m) for m in re.findall(r'(\d+)\s+.*waitUntil(?:Scheduled|Completed)', body)),
            "air_compile": sum(int(m) for m in re.findall(r'(\d+)\s+.*(?:air_to_nir|ir3_compile|nm_air)', body)),
            "LaunchServices": sum(int(m) for m in re.findall(r'(\d+)\s+.*(?:LS|LaunchServices)', body)),
            "CARender": sum(int(m) for m in re.findall(r'(\d+)\s+.*CARender', body)),
            "WSSharing": sum(int(m) for m in re.findall(r'(\d+)\s+.*WSSelectiveSharing', body)),
        }
        if sigs["ws_main"] or samples >= 100 or sigs["nm_v2_commit"] > 0 or sigs["IOConnectCallMethod"] > 0:
            # Extract top leaf symbols (lines with count at deepest indent or "Total number in stack")
            res["hot_threads"].append({
                "header": first_line[:120],
                "samples": samples,
                "sigs": {k: v for k, v in sigs.items() if v},
            })
    # Also parse "Sort by top of stack" section at end of sample
    m_sort = re.search(r'Sort by top of stack.*?\n(.*?)\n\n', text, re.S)
    if m_sort:
        res["top_of_stack"] = [ln.strip() for ln in m_sort.group(1).splitlines()[:15] if ln.strip()]
    return res


def run_scenario(host, key, sudo_pass, out_dir, name, launch_apps, dur=6.0, launch_offset=0.5, drag_target="Safari", sample_ws=True, no_telem=False, drag_bin="/Users/xnu/bench/real_mouse_drag", drag_hz=120):
    sdir = Path(out_dir) / name
    sdir.mkdir(parents=True, exist_ok=True)
    r_prefix = f"/tmp/x1e_6l_{name}"
    r_pre = f"{r_prefix}_pre.txt"
    r_post = f"{r_prefix}_post.txt"
    r_telem = f"{r_prefix}_telem.log"
    r_ws = f"{r_prefix}_ws.sample"
    r_ft = f"{r_prefix}_ft.plist"
    r_drag = f"{r_prefix}_drag.log"
    r_dmesg = f"{r_prefix}_dmesg.log"

    kill_cmds = []
    open_cmds = []
    for app in launch_apps:
        kill_cmds.append(f'osascript -e \'tell application "{app}" to quit\' 2>/dev/null || true')
        kill_cmds.append(f'pkill -9 -x "{app}" 2>/dev/null || true')
        # Launch Maps/Photos genuinely in foreground/normal mode or background (-g keeps Safari draggable on top!)
        open_cmds.append(f'open -g -a "{app}" &')
    kill_block = "\n".join(kill_cmds) if kill_cmds else ":"
    open_block = "\n".join(open_cmds) if open_cmds else ":"

    # Script reads sudo password from line 1 of stdin (never printed, never echoed)
    script = f"""
IFS= read -r SUDO_PW
sudo_cmd() {{
    printf '%s\\n' "$SUDO_PW" | sudo -S -p '' "$@"
}}
set -u
rm -f "{r_pre}" "{r_post}" "{r_telem}" "{r_ws}" "{r_ft}" "{r_drag}" "{r_dmesg}"

# Ensure Safari is open on Start Page and positioned consistently (y=160 avoids macOS top-edge Window Tiling snap at y<=37)
osascript -e 'tell application "Safari"
  activate
  if (count of windows) is 0 then make new document
  set bounds of window 1 to {{160, 160, 1280, 860}}
end tell' 2>/dev/null || true

{kill_block}
sleep 1.5
osascript -e 'tell application "Safari" to activate' 2>/dev/null || true
sleep 0.6

# Snapshot MenuBarAgent before
MB_PRE=$(pgrep -x MenuBarAgent | head -n1)
MB_PRE=${{MB_PRE:-DEAD}}

# Pre counters (L1/L2/L4/L5/L6)
{{
  echo "=== MENUBAR_PRE=$MB_PRE ==="
  ioreg -lw0 -r -c NativeAdrenoGpuPublished 2>/dev/null | grep -E "X1EGpu|X1EScanoutSync" || true
  ioreg -lw0 -r -c AppleParavirtDisplay 2>/dev/null | grep -E "X1EDpuIrqLatMaxUs|X1EDpuUnderrunCount|X1EDpuFlip" || true
  vm_stat
}} > "{r_pre}"

# Enable kernel X1EFrameTrace (zero-observer 90Hz hardware flip timing)
sudo_cmd sysctl -w debug.x1e_ftrace_enable=1 >/dev/null 2>&1 || true
sleep 0.05

# Record drag start uptime_ns
T_START_NS=$(python3 -c 'import ctypes, time; print(time.clock_gettime_ns(time.CLOCK_UPTIME_RAW))')

# L3 + L6 synchronized lightweight telemetry sampler (runs ONLY during drag, killed immediately after)
TELEM_PID=""
if [ "{1 if not no_telem else 0}" = "1" ]; then
(
  i=0
  while true; do
    i=$((i + 1))
    cpu=$(sysctl -n debug.x1e_cpufreq_clusters 2>/dev/null || echo NA)
    procs=$(ps -Ao pid,pcpu,comm -r | awk 'NR>1 && (NR<=7 || $3 ~ /WindowServer|kernel_task|launchservicesd|syspolicyd|Maps|Photos|Safari|WebKit|MenuBarAgent/) {{printf "%s(%s%%) ", $3, $2}}')
    echo "TICK=$i CPU=[$cpu] PROCS=[$procs]" >> "{r_telem}"
    sleep 0.25
  done
) &
TELEM_PID=$!
fi

# Schedule cold app launch at T+{launch_offset}s
(
  sleep {launch_offset}
  echo "=== LAUNCH_AT_OFFSET={launch_offset}s ===" >> "{r_telem}"
  {open_block}
) &
LAUNCH_PID=$!

# WindowServer 1ms call-stack sample (optional; note sample(1) suspends target briefly)
WS_PID_S=""
if [ "{1 if sample_ws else 0}" = "1" ]; then
  (
    sleep {max(0.1, launch_offset - 0.1):.2f}
    WS_PID=$(pgrep -x WindowServer | head -n1)
    sudo_cmd sample "$WS_PID" 4 1 -f "{r_ws}" >/dev/null 2>&1 || true
  ) &
  WS_PID_S=$!
fi

# Run real mouse drag on Safari titlebar (zero VNC overhead!)
{drag_bin} --seconds {dur} --hz {drag_hz} > "{r_drag}" 2>&1
DRAG_RC=$?
T_END_NS=$(python3 -c 'import time; print(time.clock_gettime_ns(time.CLOCK_UPTIME_RAW))')

# Immediately freeze/publish ftrace BEFORE waiting on anything so 512-entry ring covers 100% of drag window!
sudo_cmd sysctl -w debug.x1e_ftrace_publish=1 >/dev/null 2>&1 || true
sudo_cmd sysctl -w debug.x1e_ftrace_enable=0 >/dev/null 2>&1 || true

[ -n "$TELEM_PID" ] && kill "$TELEM_PID" 2>/dev/null || true
wait "$LAUNCH_PID" 2>/dev/null || true
[ -n "$TELEM_PID" ] && wait "$TELEM_PID" 2>/dev/null || true
[ -n "$WS_PID_S" ] && wait "$WS_PID_S" 2>/dev/null || true

sleep 0.10
ioreg -a -r -c AppleParavirtDisplay -k X1EFrameTrace -d 1 2>/dev/null > "{r_ft}" || true

MB_POST=$(pgrep -x MenuBarAgent | head -n1)
MB_POST=${{MB_POST:-DEAD}}
{{
  echo "=== MENUBAR_POST=$MB_POST ==="
  ioreg -lw0 -r -c NativeAdrenoGpuPublished 2>/dev/null | grep -E "X1EGpu|X1EScanoutSync" || true
  ioreg -lw0 -r -c AppleParavirtDisplay 2>/dev/null | grep -E "X1EDpuIrqLatMaxUs|X1EDpuUnderrunCount|X1EDpuFlip" || true
  vm_stat
}} > "{r_post}"

sudo_cmd dmesg 2>/dev/null | grep -E "x1e-gpu|WaitFence|TIMEOUT|CB0_FSR|Preempt|MenuBar" | tail -n 30 > "{r_dmesg}" || true

echo "DRAG_RC=$DRAG_RC T_START_NS=$T_START_NS T_END_NS=$T_END_NS MB_PRE=$MB_PRE MB_POST=$MB_POST"
cat "{r_drag}"
"""
    res = ssh_run(host, key, script, sudo_pass=sudo_pass, timeout=int(dur + 45))
    (sdir / "runner.log").write_text(res.stdout + "\nSTDERR:\n" + res.stderr)

    m_win = re.search(r'DRAG_RC=(\d+)\s+T_START_NS=(\d+)\s+T_END_NS=(\d+)\s+MB_PRE=(\S+)\s+MB_POST=(\S+)', res.stdout)
    drag_rc = int(m_win.group(1)) if m_win else -1
    t_start_ns = int(m_win.group(2)) if m_win else None
    t_end_ns = int(m_win.group(3)) if m_win else None
    mb_pre = m_win.group(4) if m_win else "?"
    mb_post = m_win.group(5) if m_win else "?"

    for rpath, lpath in [
        (r_pre, sdir / "pre.txt"),
        (r_post, sdir / "post.txt"),
        (r_telem, sdir / "telem.log"),
        (r_ws, sdir / "ws.sample"),
        (r_ft, sdir / "ftrace.plist"),
        (r_dmesg, sdir / "dmesg.log"),
    ]:
        try:
            scp_from(host, key, rpath, lpath)
        except Exception as e:
            print(f"  [{name}] warn: scp {rpath} failed: {e}", file=sys.stderr)

    pre_kv = parse_kv_counters((sdir / "pre.txt").read_text()) if (sdir / "pre.txt").exists() else {}
    post_kv = parse_kv_counters((sdir / "post.txt").read_text()) if (sdir / "post.txt").exists() else {}
    delta = diff_counters(pre_kv, post_kv)

    ft_raw = parse_ftrace_plist(sdir / "ftrace.plist") if (sdir / "ftrace.plist").exists() else None
    ft_summary = analyze_ftrace(ft_raw, t_start_ns, t_end_ns) if ft_raw else {"error": "missing ftrace"}
    ws_summary = parse_ws_sample(sdir / "ws.sample")

    # Parse telemetry CPU peaks for L3 (strictly inside PROCS=[...])
    telem_peaks = {}
    ws_cpus = []
    if (sdir / "telem.log").exists():
        for ln in (sdir / "telem.log").read_text().splitlines():
            mp = re.search(r'PROCS=\[(.*)\]', ln)
            if not mp:
                continue
            for pm in re.finditer(r'([A-Za-z0-9_.\-/]+)\((\d+(?:\.\d+)?)%\)', mp.group(1)):
                cname = os.path.basename(pm.group(1))
                val = float(pm.group(2))
                if val > telem_peaks.get(cname, 0.0):
                    telem_peaks[cname] = val
                if cname == "WindowServer":
                    ws_cpus.append(val)

    m_disp = re.search(r'maxDisp=([\d.]+)px', res.stdout)
    max_disp = float(m_disp.group(1)) if m_disp else 0.0

    summary = {
        "name": name,
        "launch_apps": launch_apps,
        "drag_rc": drag_rc,
        "max_disp_px": max_disp,
        "menubar_ok": (mb_pre.isdecimal() and int(mb_pre) > 0 and mb_pre == mb_post),
        "menubar_pid": f"{mb_pre}->{mb_post}",
        "ftrace": ft_summary,
        "layer1_preempt_delta": {
            "r0_submits": delta.get("X1EGpuPreempt.r0", 0),
            "r1_submits": delta.get("X1EGpuPreempt.r1", 0),
            "preempt_trig": delta.get("X1EGpuPreempt.trig", 0),
            "preempt_comp": delta.get("X1EGpuPreempt.comp", 0),
            "preempt_nudge": delta.get("X1EGpuPreempt.nudge", 0),
            "preempt_tmo": delta.get("X1EGpuPreempt.tmo", 0),
            "last_switch_us": post_kv.get("X1EGpuPreempt.lastUs", 0),
        },
        "layer2_scanout_delta": {
            "flips": delta.get("X1EScanoutSync.flips", 0),
            "known": delta.get("X1EScanoutSync.known", 0),
            "latches": delta.get("X1EScanoutSync.latches", 0),
            "newW": delta.get("X1EScanoutSync.newW", 0),
            "oldW": delta.get("X1EScanoutSync.oldW", 0),
        },
        "layer3_cpu_peaks_pct": dict(sorted(telem_peaks.items(), key=lambda kv: -kv[1])[:12]),
        "layer3_ws_cpu": {
            "avg_pct": round(statistics.mean(ws_cpus), 1) if ws_cpus else 0.0,
            "max_pct": round(max(ws_cpus), 1) if ws_cpus else 0.0,
        },
        "layer4_gpu_sync_delta": {
            "manifest_submits": delta.get("X1EGpuManifestSubmits", 0),
            "irq_fence": delta.get("X1EGpuIrqFence", 0),
            "irq_wakes": delta.get("X1EGpuIrqWakes", 0),
            "irq_timeouts": delta.get("X1EGpuIrqTimeouts", 0),
            "resets": delta.get("X1EGpuResets", 0),
        },
        "layer5_mem_tlb_delta": {
            "tlb_va_calls": delta.get("X1EGpuTlb.vaCalls", 0),
            "tlb_va_pages": delta.get("X1EGpuTlb.vaPages", 0),
            "tlb_all_flushes": delta.get("X1EGpuTlb.all", 0),
            "tlb_sync_polls": delta.get("X1EGpuTlb.syncPolls", 0),
            "tlb_max_poll": post_kv.get("X1EGpuTlb.maxPoll", 0),
            "pt_pages_used_post": post_kv.get("X1EGpuPtPagesUsed", 0),
            "pt_l2_blocks_post": post_kv.get("X1EGpuPtL2Blocks", 0),
            "contig_2m_mib_post": post_kv.get("X1EGpuContig2mMiB", 0),
            "vm_translation_faults": delta.get("vm.Translation faults", 0),
            "vm_pageins": delta.get("vm.Pageins", 0),
            "vm_compressions": delta.get("vm.Compressions", 0),
        },
        "layer6_dvfs_dpu_delta": {
            "dcvs_changes": delta.get("X1EGpuDcvsChanges", 0),
            "dcvs_wake_boosts": delta.get("X1EGpuDcvsWakeBoosts", 0),
            "dcvs_failed_votes": delta.get("X1EGpuDcvsFailedVotes", 0),
            "dpu_irq_lat_max_us": post_kv.get("X1EDpuIrqLatMaxUs", 0),
            "dpu_underruns": delta.get("X1EDpuUnderrunCount", 0),
        },
        "ws_sample": ws_summary,
    }
    (sdir / "summary.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False))
    return summary


def print_summary(r):
    ft = r["ftrace"]
    if "error" in ft:
        print(f"  [{r['name']}] ERROR: {ft['error']} (drag_rc={r['drag_rc']}, disp={r['max_disp_px']}px)")
        return
    iv = ft["interval_ms"]
    pl = ft["pipeline_ms"]
    hw = ft["hw_pacing"]
    dv = ft["gpu_dvfs_mhz"]
    l1 = r["layer1_preempt_delta"]
    l4 = r["layer4_gpu_sync_delta"]
    l5 = r["layer5_mem_tlb_delta"]
    passed = (iv["p99"] <= ft["thresh_1_5x_ms"] and not hw["gpu_timeout_cnt"] and not hw["copy_failed_cnt"]
              and r["menubar_ok"] and r["drag_rc"] == 0 and r["max_disp_px"] > 0)
    status = "PASS" if passed else "FAIL"
    print(
        f"[{r['name']}] {status} | disp={r['max_disp_px']}px MB={r['menubar_pid']} | "
        f"FPS avg={ft['avg_fps']} 1%low={ft['one_pct_low_fps']} | "
        f"dt p50={iv['p50']} p95={iv['p95']} p99={iv['p99']} max={iv['max']}ms (>1.5x:{iv['gt_1_5x_cnt']}/{ft['frames']}={iv['gt_1_5x_pct']}%) | "
        f"1:1={hw['one_to_one_pct']}% miss={hw['missed_vblank_pct']}% late={hw['late_work_cnt']} "
        f"tmo={hw['gpu_timeout_cnt']} copy_fail={hw['copy_failed_cnt']}"
    )
    print(
        f"   L1 preempt: r0={l1['r0_submits']} r1={l1['r1_submits']} trig={l1['preempt_trig']} comp={l1['preempt_comp']} tmo={l1['preempt_tmo']} last={l1['last_switch_us']}us | "
        f"L2 pipe: ready p50/p95/p99={pl['ready_p50']}/{pl['ready_p95']}/{pl['ready_p99']}ms gpuW p50/p95/max={pl['gpu_wait_p50']}/{pl['gpu_wait_p95']}/{pl['gpu_wait_max']}ms"
    )
    print(
        f"   L3 WS_CPU avg/max={r['layer3_ws_cpu']['avg_pct']}%/{r['layer3_ws_cpu']['max_pct']}% peaks={list(r['layer3_cpu_peaks_pct'].items())[:6]}"
    )
    print(
        f"   L4 sync: sub={l4['manifest_submits']} irqTmo={l4['irq_timeouts']} rst={l4['resets']} | "
        f"L5 TLB: va={l5['tlb_va_calls']} all={l5['tlb_all_flushes']} polls={l5['tlb_sync_polls']} vmFaults={l5['vm_translation_faults']} | "
        f"L6 DVFS: min/p50/max={dv['min']}/{dv['p50']}/{dv['max']}MHz (<1250:{dv['below_1250_pct']}%)"
    )
    for b in ft.get("buckets", []):
        if b["gt_1_5x"] > 0 or b["max_ms"] > 14.0:
            print(
                f"     t={b['sec']}..{b['sec']+1}s: fps={b['avg_fps']} p95={b['p95_ms']} p99={b['p99_ms']} max={b['max_ms']}ms "
                f"(>1.5x:{b['gt_1_5x']}) ready95={b['ready_p95_ms']}ms gpuW95={b['gpu_wait_p95_ms']}ms mhz={b['gpu_mhz_min']}..{b['gpu_mhz_p50']}"
            )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="xnu@fe80::1c03:7a86:ca3f:dcc6%enu1")
    ap.add_argument("--key", default=os.path.expanduser("~/.ssh/id_ed25519"))
    ap.add_argument("--out", required=True)
    ap.add_argument("--dur", type=float, default=6.0)
    ap.add_argument("--scenarios", default="steady,maps_cold,maps_photos_cold")
    ap.add_argument("--no-ws-sample", action="store_true")
    ap.add_argument("--no-telem", action="store_true")
    ap.add_argument("--drag-bin", default="/Users/xnu/bench/real_mouse_drag")
    ap.add_argument("--drag-hz", type=int, default=120)
    args = ap.parse_args()

    sudo_pass = os.environ.get("X1E_SUDO_PASS", "")
    if not sudo_pass:
        print("ERROR: X1E_SUDO_PASS environment variable must be set (never hardcode credentials)", file=sys.stderr)
        sys.exit(2)

    scen_map = {
        "steady": [],
        "maps_cold": ["Maps"],
        "maps_photos_cold": ["Maps", "Photos"],
        "heavy_3app": ["Maps", "Photos", "Notes"],
    }

    Path(args.out).mkdir(parents=True, exist_ok=True)
    results = []
    for sc in [s.strip() for s in args.scenarios.split(",") if s.strip()]:
        apps = scen_map.get(sc, [sc])
        print(f"==> Running [{sc}] launch={apps} dur={args.dur}s ...")
        r = run_scenario(
            args.host, args.key, sudo_pass, args.out, sc, apps,
            dur=args.dur, sample_ws=(not args.no_ws_sample), no_telem=args.no_telem,
            drag_bin=args.drag_bin, drag_hz=args.drag_hz
        )
        print_summary(r)
        results.append(r)

    Path(args.out, "all_summary.json").write_text(json.dumps(results, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
