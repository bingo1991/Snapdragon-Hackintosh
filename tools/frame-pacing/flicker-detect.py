#!/usr/bin/env python3
# 手机视频单帧异常检测：找“与前后两帧都不同、而前后两帧彼此相同”的帧（只闪一帧的异常）。
# 不依赖 numpy / PIL，只要 ffmpeg。用法：flicker-detect.py <video.mp4> [top_n]
import subprocess, sys
W, H = 180, 320
video = sys.argv[1]
top = int(sys.argv[2]) if len(sys.argv) > 2 else 15
raw = subprocess.run(["ffmpeg", "-v", "error", "-i", video, "-vf", f"scale={W}:{H},format=gray",
                      "-f", "rawvideo", "-"], check=True, capture_output=True).stdout
dur = float(subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", video],
                           check=True, capture_output=True, text=True).stdout)
N = W * H
F = len(raw) // N
fps = F / dur
res = []
for i in range(1, F - 1):
    p, c, n = raw[(i - 1) * N:i * N], raw[i * N:(i + 1) * N], raw[(i + 1) * N:(i + 2) * N]
    s = 0; x0 = y0 = 10**9; x1 = y1 = -1
    for k in range(N):
        a, b, e = p[k], c[k], n[k]
        if abs(a - e) < 10 and abs(b - a) > 25 and abs(b - e) > 25:
            s += 1; x, y = k % W, k // W
            x0 = min(x0, x); y0 = min(y0, y); x1 = max(x1, x); y1 = max(y1, y)
    if s > 40:
        res.append((s, i, i / fps, (x0, y0, x1, y1)))
print(f"{F} frames, {fps:.2f} fps; score = pixels (of {N}) that differ from both neighbours")
for s, i, t, box in sorted(res, reverse=True)[:top]:
    print(f"score={s:5d} frame(n)={i:4d} t={t:6.2f}s box={box}")
