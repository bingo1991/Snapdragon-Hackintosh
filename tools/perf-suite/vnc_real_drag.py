#!/usr/bin/env python3
"""
True OS-level mouse drag via Apple Screen Sharing (VNC RFB PointerEvent).
Bypasses SSH CGEventPost TCC restrictions because screensharingd injects pointer
events directly into WindowServer. Zero framebuffer polling during drag so GPU
load is 100% authentic; verifies actual Safari window displacement via SSH.
"""
import argparse, importlib.util, json, math, os, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
VNC_MOD_PATH = os.path.join(ROOT, "tools/lab/vnc-capture.py")

def load_vnc_client():
    spec = importlib.util.spec_from_file_location("vnc_capture", VNC_MOD_PATH)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.VncClient

def ssh_mac(host, key, cmd):
    r = subprocess.run(
        ["ssh", "-i", key, "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", host, cmd],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True
    )
    return r.stdout.strip()

def get_safari_bounds(host, key):
    out = ssh_mac(host, key, """swift -e '
import CoreGraphics
import Foundation
let scr = CGDisplayBounds(CGMainDisplayID())
let wins = CGWindowListCopyWindowInfo(.optionOnScreenOnly, kCGNullWindowID) as? [[String: Any]] ?? []
var best: [String: Any]? = nil
for w in wins {
    if ((w["kCGWindowOwnerName"] as? String) ?? "").hasPrefix("Safari"),
       (w["kCGWindowLayer"] as? Int ?? 99) == 0,
       let b = w["kCGWindowBounds"] as? [String: Any],
       (b["Width"] as? Double ?? 0) >= 300, (b["Height"] as? Double ?? 0) >= 200 {
        best = b; break
    }
}
let obj: [String: Any] = ["screen_w": scr.size.width, "screen_h": scr.size.height, "win": best as Any]
if let d = try? JSONSerialization.data(withJSONObject: obj), let s = String(data: d, encoding: .utf8) { print(s) }
'""")
    return json.loads(out)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ssh-host", default="xnu@fe80::1c03:7a86:ca3f:dcc6%enu1")
    ap.add_argument("--ssh-key", default=os.path.expanduser("~/.ssh/id_ed25519"))
    ap.add_argument("--vnc-port", type=int, default=15901)
    ap.add_argument("--vnc-user", default="xnu")
    ap.add_argument("--vnc-pass", default=os.environ.get("X1E_VNC_PASS", ""))
    ap.add_argument("--duration", type=float, default=4.5)
    ap.add_argument("--hz", type=float, default=120.0)
    ap.add_argument("--radius", type=float, default=130.0)
    ap.add_argument("--mid-shot", default="", help="Optional PNG path to capture mid-drag proof (NOT for perf runs)")
    args = ap.parse_args()

    # Ensure SSH local port forward to target VNC 5900
    fwd = subprocess.Popen(
        ["ssh", "-i", args.ssh_key, "-o", "BatchMode=yes", "-o", "ExitOnForwardFailure=yes",
         "-N", "-L", f"{args.vnc_port}:127.0.0.1:5900", args.ssh_host],
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE
    )
    try:
        time.sleep(0.8)
        if fwd.poll() is not None:
            raise RuntimeError(f"SSH port forward failed: {fwd.stderr.read().decode()}")

        info0 = get_safari_bounds(args.ssh_host, args.ssh_key)
        win0 = info0["win"]
        if not win0:
            raise RuntimeError("No visible Safari layer-0 window found!")

        VncClient = load_vnc_client()
        cli = VncClient("127.0.0.1", args.vnc_port, args.vnc_user, args.vnc_pass)
        sx = cli.w / float(info0["screen_w"])
        sy = cli.h / float(info0["screen_h"])

        # Grab empty area of Safari titlebar (center-left, avoiding traffic lights & URL bar)
        gx_pt = win0["X"] + min(260.0, win0["Width"] * 0.25)
        gy_pt = win0["Y"] + 16.0
        # Clamp drag circle so titlebar never hits menu bar (y >= 48) or off-screen
        cx_pt = max(220.0, min(info0["screen_w"] - 220.0, gx_pt))
        cy_pt = max(56.0 + args.radius, min(info0["screen_h"] - 160.0 - args.radius, gy_pt + args.radius))

        gx = int(round(gx_pt * sx))
        gy = int(round(gy_pt * sy))
        print(f"VNC {cli.w}x{cli.h} (scale={sx:.2f}x{sy:.2f}) Safari=({win0['X']},{win0['Y']} {win0['Width']}x{win0['Height']}) grab_pt=({gx_pt:.1f},{gy_pt:.1f}) grab_vnc=({gx},{gy})", flush=True)

        # Click titlebar to focus & grab
        cli.pointer_event(gx, gy, 0)
        time.sleep(0.04)
        cli.pointer_event(gx, gy, 1) # left button down
        time.sleep(0.06)

        steps = int(args.duration * args.hz)
        dt = 1.0 / args.hz
        t0 = time.monotonic()
        mid_checked = False
        max_disp = 0.0
        mid_win = None

        for i in range(1, steps + 1):
            frac = i / float(steps)
            ang = 2.0 * math.pi * 2.5 * frac  # 2.5 full smooth circles
            # Smoothly move from grab point into circle
            dx_pt = args.radius * (1.0 - math.cos(ang)) * (1.0 if gx_pt < info0["screen_w"] * 0.5 else -1.0)
            dy_pt = args.radius * math.sin(ang) + args.radius * 0.65
            px_pt = max(80.0, min(info0["screen_w"] - 80.0, gx_pt + dx_pt))
            py_pt = max(52.0, min(info0["screen_h"] - 80.0, gy_pt + dy_pt))
            cli.pointer_event(int(round(px_pt * sx)), int(round(py_pt * sy)), 1)

            if not mid_checked and i == steps // 2:
                mid_checked = True
                # Only sample window bounds if mid_shot requested, otherwise check at end-of-drag before release
                if args.mid_shot:
                    info_m = get_safari_bounds(args.ssh_host, args.ssh_key)
                    mid_win = info_m["win"]
                    cli.request_frame(False)
                    from PIL import Image
                    Image.frombytes("RGB", (cli.w, cli.h), bytes(cli.fb), "raw", "BGRX").save(args.mid_shot)

            target = t0 + i * dt
            rem = target - time.monotonic()
            if rem > 0.0005:
                time.sleep(rem)

        # Hold at offset position briefly and verify window ACTUALLY MOVED before releasing!
        info1 = get_safari_bounds(args.ssh_host, args.ssh_key)
        win1 = info1["win"]
        cli.pointer_event(int(round(px_pt * sx)), int(round(py_pt * sy)), 0) # release
        time.sleep(0.05)
        cli.sock.close()

        disp = math.hypot(win1["X"] - win0["X"], win1["Y"] - win0["Y"]) if win1 else 0.0
        if mid_win:
            disp = max(disp, math.hypot(mid_win["X"] - win0["X"], mid_win["Y"] - win0["Y"]))
        print(f"DRAG_DONE steps={steps} start=({win0['X']},{win0['Y']}) end=({win1['X'] if win1 else None},{win1['Y'] if win1 else None}) disp={disp:.1f}pt", flush=True)
        if disp < 60.0:
            print("ERROR: Safari window displacement < 60pt! Drag did NOT move the window!", file=sys.stderr)
            sys.exit(2)
    finally:
        fwd.terminate()
        try:
            fwd.wait(timeout=3)
        except Exception:
            fwd.kill()

if __name__ == "__main__":
    main()
