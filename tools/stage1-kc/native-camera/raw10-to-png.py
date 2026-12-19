#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Preview a level-3 frame (sysctl -b debug.x1e_camera_frame): MIPI RAW10, 1928x1092, stride 2416.

Takes the high 8 bits of each pixel (bytes 0-3 of every 5) and folds each 2x2 Bayer quad into one RGB pixel, so the PNG is
half size (964x546). No demosaic, no white balance: enough to see colour bars or a scene. Pure Python, no numpy.

  raw10-to-png.py frame.raw out.png [--order grbg|rggb|bggr|gbrg] [--stretch] [--width 1928 --height 1092 --stride 2416]

--stretch subtracts the black level (16 in the high byte) and scales the 99.5th percentile to 255, for dark frames.
"""
import argparse
import struct
import zlib


def unpack_row(buf, off, width):
    row = bytearray(width)
    for x in range(width):
        row[x] = buf[off + (x // 4) * 5 + (x % 4)]
    return row


def write_png(path, width, height, rgb_rows):
    raw = b"".join(b"\0" + bytes(r) for r in rgb_rows)

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 6)))
        f.write(chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("raw")
    ap.add_argument("png")
    ap.add_argument("--order", default="grbg", choices=["grbg", "rggb", "bggr", "gbrg"])
    ap.add_argument("--width", type=int, default=1928)
    ap.add_argument("--height", type=int, default=1092)
    ap.add_argument("--stride", type=int, default=2416)
    ap.add_argument("--stretch", action="store_true")
    a = ap.parse_args()
    buf = open(a.raw, "rb").read()
    if len(buf) < a.stride * a.height:
        raise SystemExit(f"{a.raw}: {len(buf)} bytes, want {a.stride * a.height}")
    # position of R, B and the two Gs inside the quad: index = 2 * row + column
    pos = {c: [i for i, ch in enumerate(a.order) if ch == c] for c in "rgb"}
    out = []
    for y in range(0, a.height - 1, 2):
        rows = (unpack_row(buf, y * a.stride, a.width), unpack_row(buf, (y + 1) * a.stride, a.width))
        line = bytearray()
        for x in range(0, a.width - 1, 2):
            q = (rows[0][x], rows[0][x + 1], rows[1][x], rows[1][x + 1])
            g = (q[pos["g"][0]] + q[pos["g"][1]]) // 2
            line += bytes((q[pos["r"][0]], g, q[pos["b"][0]]))
        out.append(line)
    if a.stretch:
        hist = [0] * 256
        for line in out:
            for v in line:
                hist[v] += 1
        total, acc, top = sum(hist), 0, 255
        for v in range(256):
            acc += hist[v]
            if acc >= total * 0.995:
                top = v
                break
        black = 16
        scale = 255.0 / max(1, top - black)
        lut = bytes(min(255, max(0, int((v - black) * scale))) for v in range(256))
        out = [line.translate(lut) for line in out]
        print(f"stretch: black {black}, 99.5% at {top}, x{scale:.1f}")
    write_png(a.png, a.width // 2, a.height // 2, out)
    print(f"wrote {a.png} ({a.width // 2}x{a.height // 2}, order {a.order})")


if __name__ == "__main__":
    main()
