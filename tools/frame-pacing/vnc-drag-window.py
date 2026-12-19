#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Drive real WindowServer HID mouse-drag via macOS Screen Sharing VNC without fetching frames."""
import argparse
import os
import importlib.util
import math
import pathlib
import time


def load_vnc_client():
    lab_vnc = pathlib.Path(__file__).resolve().parents[1] / "lab" / "vnc-capture.py"
    spec = importlib.util.spec_from_file_location("vnc_capture", lab_vnc)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.VncClient


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="asus.local")
    ap.add_argument("--port", type=int, default=5900)
    ap.add_argument("--user", default="xnu")
    ap.add_argument("--password", default=os.environ.get("X1E_VNC_PASS", ""))
    ap.add_argument("--seconds", type=float, default=15.0)
    ap.add_argument("--hz", type=float, default=120.0)
    ap.add_argument("--pt-x", type=float, required=True, help="Start X in macOS points")
    ap.add_argument("--pt-y", type=float, required=True, help="Start Y in macOS points")
    ap.add_argument("--amp-x", type=float, default=110.0, help="X amplitude in macOS points")
    ap.add_argument("--amp-y", type=float, default=55.0, help="Y amplitude in macOS points")
    ap.add_argument("--coord-scale", type=float, default=0.0, help="Override point->VNC scale (0=auto w/1472)")
    args = ap.parse_args()

    VncClient = load_vnc_client()
    cli = VncClient(args.host, args.port, args.user, args.password)
    scale = args.coord_scale if args.coord_scale > 0 else (cli.w / 1472.0)

    sx = int(round(args.pt_x * scale))
    sy = int(round(args.pt_y * scale))
    ax = args.amp_x * scale
    ay = args.amp_y * scale

    # Move, slight settle, press left button
    cli.pointer_event(sx, sy, 0)
    time.sleep(0.05)
    cli.pointer_event(sx, sy, 1)
    time.sleep(0.05)

    steps = max(2, int(round(args.seconds * args.hz)))
    t0 = time.monotonic()
    for i in range(steps):
        elapsed = time.monotonic() - t0
        if elapsed >= args.seconds:
            break
        ang = elapsed * 2.8
        cx = int(round(sx + ax * math.sin(ang)))
        cy = int(round(sy + ay * (1.0 - math.cos(ang * 1.25))))
        cli.pointer_event(cx, cy, 1)
        target_t = (i + 1) / args.hz
        dt = target_t - (time.monotonic() - t0)
        if dt > 0:
            time.sleep(dt)

    # Return cleanly to start point and release button
    cli.pointer_event(sx, sy, 1)
    time.sleep(0.03)
    cli.pointer_event(sx, sy, 0)
    time.sleep(0.05)
    cli.close()
    print(f"[vnc-drag] done: {steps} steps over {time.monotonic() - t0:.2f}s scale={scale:.2f} start=({sx},{sy})")


if __name__ == "__main__":
    main()
