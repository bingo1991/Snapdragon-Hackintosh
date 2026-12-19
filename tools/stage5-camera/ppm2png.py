#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Binary PPM (P6, 8-bit) to PNG, pure Python: ppm2png.py in.ppm out.png [--half]"""
import struct
import sys
import zlib


def main():
    src, dst = sys.argv[1], sys.argv[2]
    half = "--half" in sys.argv
    data = open(src, "rb").read()
    fields, pos = [], 0
    while len(fields) < 4:
        while data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            pos = data.index(b"\n", pos) + 1
            continue
        end = pos
        while not data[end:end + 1].isspace():
            end += 1
        fields.append(data[pos:end])
        pos = end
    pos += 1
    assert fields[0] == b"P6" and fields[3] == b"255"
    w, h = int(fields[1]), int(fields[2])
    px = data[pos:pos + w * h * 3]
    rows = []
    for y in range(0, h, 2 if half else 1):
        row = px[y * w * 3:(y + 1) * w * 3]
        if half:
            row = b"".join(row[x * 3:x * 3 + 3] for x in range(0, w, 2))
        rows.append(b"\0" + row)
    ow, oh = (w + 1) // 2 if half else w, len(rows)

    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    with open(dst, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", ow, oh, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(b"".join(rows), 6)))
        f.write(chunk(b"IEND", b""))


if __name__ == "__main__":
    main()
