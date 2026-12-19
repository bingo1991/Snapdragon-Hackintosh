#!/usr/bin/env python3
"""生成 VPU33 解码 D0 自检夹具与金样（在 Linux 宿主机运行）。

- AVC：借用 UniXNU-piano PianoVideo/VideoFixture.h 的 320x240 Baseline IDR
  （BSD-2-Clause-Patent，Copyright (c) 2026 Leo Zhang，经用户同意借用并保留版权头）。
- HEVC：本机 ffmpeg/libx265 自编 320x240 Main 单帧 IDR（testsrc2 图样），Annex-B，去掉 SEI。
- 金样：ffmpeg 软解为 NV12 后按“活动像素行”遍历（Y 240 行 x 320 B，UV 120 行 x 320 B），
  计算 SHA-256 与 FNV-1a 64；若本机 Linux 有 /dev/video0（qcom-iris），再用 GStreamer v4l2 硬解交叉核对。
输出：tools/stage1-kc/native-video/X1EVpu33DecFixture.h 与 research/.../d0-fixtures/ 下的原始文件。
"""
import hashlib, os, re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
PIANO = ROOT / "refs/lenzhang_UniXNU-xiaomipad8pro/package/PianoVideo/VideoFixture.h"
OUT_H = ROOT / "tools/stage1-kc/native-video/X1EVpu33DecFixture.h"
OUT_DIR = ROOT / "build/vpu33-d0-fixtures"
W, H = 320, 240


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def active_rows_from_nv12(nv12: bytes) -> bytes:
    # ffmpeg rawvideo nv12 输出无填充：Y W*H，UV W*H/2
    assert len(nv12) == W * H * 3 // 2, len(nv12)
    return nv12


def sw_decode(path: Path, codec: str) -> bytes:
    r = subprocess.run(["ffmpeg", "-v", "error", "-f", codec, "-i", str(path), "-frames:v", "1",
                        "-pix_fmt", "nv12", "-f", "rawvideo", "-"], capture_output=True, check=True)
    return r.stdout


def hw_decode(path: Path, codec: str):
    if not Path("/dev/video0").exists():
        return None
    parser = "h264parse" if codec == "h264" else "h265parse"
    dec = "v4l2h264dec" if codec == "h264" else "v4l2h265dec"
    with tempfile.NamedTemporaryFile(suffix=".nv12", dir="/dev/shm", delete=False) as t:
        out = t.name
    try:
        r = subprocess.run(["timeout", "20", "gst-launch-1.0", "-q", "filesrc", f"location={path}", "!", parser, "!", dec,
                            "!", "videoconvert", "!", f"video/x-raw,format=NV12,width={W},height={H}", "!",
                            "filesink", f"location={out}"], capture_output=True)
        data = Path(out).read_bytes() if r.returncode == 0 else b""
        return data[: W * H * 3 // 2] if len(data) >= W * H * 3 // 2 else None
    finally:
        os.unlink(out)


def piano_avc() -> bytes:
    text = PIANO.read_text()
    body = text[text.index("kAccessUnit[] = {") : text.index("};", text.index("kAccessUnit[] = {"))]
    au = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body))
    want = re.search(r'kAuSha\[\] = "([0-9a-f]{64})"', text).group(1)
    golden = re.search(r'kGolden\[\] = "([0-9a-f]{64})"', text).group(1)
    assert hashlib.sha256(au).hexdigest() == want, "piano AU SHA mismatch"
    return au, golden


def make_hevc() -> bytes:
    with tempfile.TemporaryDirectory(dir="/dev/shm") as d:
        raw = Path(d) / "a.hevc"
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", f"testsrc2=size={W}x{H}:rate=30", "-frames:v", "1",
                        "-pix_fmt", "yuv420p", "-c:v", "libx265", "-x265-params",
                        "keyint=1:bframes=0:repeat-headers=1:info=0:annexb=1:log-level=error",
                        "-profile:v", "main", "-f", "hevc", str(raw)], check=True)
        data = raw.read_bytes()
    # 去掉 SEI（prefix 39 / suffix 40）
    starts = [m.start() for m in re.finditer(b"\x00\x00\x01", data)]
    nals = []
    for i, s in enumerate(starts):
        b = s - 1 if s > 0 and data[s - 1] == 0 else s
        e = (starts[i + 1] - (1 if data[starts[i + 1] - 1] == 0 else 0)) if i + 1 < len(starts) else len(data)
        nals.append(data[b:e])
    keep = []
    for n in nals:
        hdr = n[n.index(b"\x00\x00\x01") + 3]
        t = (hdr >> 1) & 0x3F
        if t not in (39, 40):
            keep.append(b"\x00\x00\x00\x01" + n[n.index(b"\x00\x00\x01") + 3 :])
    return b"".join(keep)


def carray(name: str, data: bytes) -> str:
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i : i + 16]) + ",")
    return f"static const uint8_t {name}[{len(data)}] = {{\n" + "\n".join(lines) + "\n};\n"


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    avc, piano_golden = piano_avc()
    hevc = make_hevc()
    (OUT_DIR / "avc-320x240-idr.h264").write_bytes(avc)
    (OUT_DIR / "hevc-320x240-idr.h265").write_bytes(hevc)
    res = {}
    for name, codec, data, path in (("avc", "h264", avc, OUT_DIR / "avc-320x240-idr.h264"),
                                    ("hevc", "hevc", hevc, OUT_DIR / "hevc-320x240-idr.h265")):
        sw = active_rows_from_nv12(sw_decode(path, codec))
        hw = hw_decode(path, "h264" if codec == "h264" else "h265")
        sha = hashlib.sha256(sw).hexdigest()
        res[name] = dict(sha=sha, fnv=fnv1a64(sw), hw=(None if hw is None else hw == sw), au=len(data),
                         au_sha=hashlib.sha256(data).hexdigest())
        (OUT_DIR / f"{name}-320x240-golden.nv12").write_bytes(sw)
    assert res["avc"]["sha"] == piano_golden, f"AVC golden mismatch {res['avc']['sha']} vs piano {piano_golden}"
    for k, v in res.items():
        print(f"{k}: au={v['au']}B auSHA={v['au_sha']} nv12SHA={v['sha']} fnv=0x{v['fnv']:016x} hwMatch={v['hw']}")
    hdr = [
        "/* SPDX-License-Identifier: BSD-2-Clause-Patent",
        " *",
        " * X1EVpu33DecFixture.h — VPU33 解码 D0 自检夹具（由 tools/stage1-kc/native-video/gen-d0-fixtures.py 生成，勿手改）。",
        " *",
        " * kX1EDecAvcAu: 借用自 UniXNU-piano package/PianoVideo/VideoFixture.h",
        " *   Copyright (c) 2026 Leo Zhang. SPDX-License-Identifier: BSD-2-Clause-Patent",
        " *   (Own encode of constant Y/Cb/Cr 64/96/160, Annex-B SPS/PPS/one Baseline IDR, SEI removed.)",
        " * kX1EDecHevcAu: 本项目用 ffmpeg/libx265 自编的 320x240 Main 单帧 IDR（testsrc2），去掉 SEI。",
        " * 金样：活动像素行（Y 240x320、UV 120x320）的 FNV-1a 64，由 ffmpeg 软解得到；"
        + ("Linux qcom-iris 硬解逐位一致。" if all(v["hw"] for v in res.values()) else "Linux 硬解核对见生成日志。"),
        " */",
        "#pragma once",
        "#include <stdint.h>",
        "",
        f"#define X1E_DEC_FIX_WIDTH  {W}u",
        f"#define X1E_DEC_FIX_HEIGHT {H}u",
        f"#define X1E_DEC_FIX_AVC_FNV  0x{res['avc']['fnv']:016x}ull",
        f"#define X1E_DEC_FIX_HEVC_FNV 0x{res['hevc']['fnv']:016x}ull",
        "",
        carray("kX1EDecAvcAu", avc),
        carray("kX1EDecHevcAu", hevc),
    ]
    OUT_H.write_text("\n".join(hdr))
    (OUT_DIR / "README.txt").write_text("\n".join(f"{k}: au={v['au']}B auSHA={v['au_sha']} nv12SHA={v['sha']} fnv=0x{v['fnv']:016x} hwMatch={v['hw']}" for k, v in res.items()) + "\n")
    print("wrote", OUT_H)


if __name__ == "__main__":
    main()
