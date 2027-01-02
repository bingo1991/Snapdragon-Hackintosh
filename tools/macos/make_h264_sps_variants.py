#!/usr/bin/env python3
"""Rewrite H.264 SPS VUI fields while preserving slice payloads.

Used only to generate controlled ASUS VPU33 test clips. The input and output
are raw Annex-B elementary streams.
"""
import argparse


class Bits:
    def __init__(self, data: bytes):
        self.bits = "".join(f"{b:08b}" for b in data)
        self.pos = 0

    def read(self, n: int) -> int:
        if self.pos + n > len(self.bits):
            raise ValueError("truncated bitstream")
        value = int(self.bits[self.pos:self.pos + n], 2)
        self.pos += n
        return value

    def ue(self) -> int:
        zeros = 0
        while self.read(1) == 0:
            zeros += 1
            if zeros > 31:
                raise ValueError("invalid ue(v)")
        if zeros == 0:
            return 0
        return (1 << zeros) - 1 + self.read(zeros)

    def skip_scaling_list(self, size: int) -> None:
        last = 8
        nxt = 8
        for _ in range(size):
            if nxt:
                nxt = (last + self.se() + 256) % 256
            if nxt:
                last = nxt

    def se(self) -> int:
        v = self.ue()
        return (v + 1) // 2 if v & 1 else -(v // 2)


def unescape_rbsp(n: bytes) -> bytes:
    out = bytearray()
    zeros = 0
    for b in n:
        if zeros >= 2 and b == 3:
            zeros = 0
            continue
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return bytes(out)


def escape_rbsp(data: bytes) -> bytes:
    out = bytearray()
    zeros = 0
    for b in data:
        if zeros >= 2 and b <= 3:
            out.append(3)
            zeros = 0
        out.append(b)
        zeros = zeros + 1 if b == 0 else 0
    return bytes(out)


def parse_hrd(b: Bits) -> None:
    cpb_cnt = b.ue() + 1
    b.read(4)
    b.read(4)
    for _ in range(cpb_cnt):
        b.ue()
        b.ue()
        b.read(1)
    b.read(5)
    b.read(5)
    b.read(5)
    b.read(5)


def parse_sps_prefix(b: Bits) -> dict:
    profile = b.read(8)
    b.read(8)
    b.read(8)
    b.ue()
    if profile in {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135}:
        chroma = b.ue()
        if chroma == 3:
            b.read(1)
        b.ue()
        b.ue()
        b.read(1)
        if b.read(1):
            for i in range(8 if chroma != 3 else 12):
                if b.read(1):
                    b.skip_scaling_list(16 if i < 6 else 64)
    b.ue()
    poc_type = b.ue()
    if poc_type == 0:
        b.ue()
    elif poc_type == 1:
        b.read(1)
        b.se()
        b.se()
        for _ in range(b.ue()):
            b.se()
    b.ue()
    b.read(1)
    b.ue()
    b.ue()
    if b.read(1) == 0:
        b.read(1)
    b.read(1)
    if b.read(1):
        for _ in range(4):
            b.ue()
    return {"vui_flag_pos": b.pos}


def parse_vui_prefix(b: Bits) -> dict:
    out = {"video_signal_pos": None}
    if b.read(1):
        ar = b.read(8)
        if ar == 255:
            b.read(16)
            b.read(16)
    if b.read(1):
        b.read(1)
    if b.read(1):
        out["video_signal_pos"] = b.pos
        b.read(3)
        b.read(1)
        if b.read(1):
            b.read(8)
            b.read(8)
            b.read(8)
    if b.read(1):
        b.ue()
        b.ue()
    if b.read(1):
        b.read(32)
        b.read(32)
        b.read(1)
    out["prefix_end"] = b.pos
    return out


def rewrite_sps(nal: bytes, mode: str) -> bytes:
    if not nal or (nal[0] & 31) != 7:
        return nal
    header = nal[:1]
    rbsp = unescape_rbsp(nal[1:])
    bits = "".join(f"{x:08b}" for x in rbsp)
    b = Bits(rbsp)
    parse_sps_prefix(b)
    vui_pos = b.pos
    has_vui = b.read(1)

    if mode == "novui":
        rewritten = bits[:vui_pos] + "0" + "1"
    else:
        if not has_vui:
            return nal
        vp = parse_vui_prefix(b)
        if mode == "videoformat5":
            if vp["video_signal_pos"] is None:
                return nal
            p = vp["video_signal_pos"]
            rewritten = bits[:p] + "101" + bits[p + 3:]
        elif mode == "nohrd":
            nal_pos = b.pos
            has_nal = b.read(1)
            if has_nal:
                parse_hrd(b)
            vcl_pos = b.pos
            has_vcl = b.read(1)
            if has_vcl:
                parse_hrd(b)
            if has_nal or has_vcl:
                b.read(1)
            suffix_pos = b.pos
            rewritten = (
                bits[:vui_pos] + "1" +
                bits[vui_pos + 1:nal_pos] +
                "0" + "0" +
                bits[suffix_pos:]
            )
        else:
            raise ValueError(mode)

    rewritten += "0" * ((8 - len(rewritten) % 8) % 8)
    return header + escape_rbsp(bytes(int(rewritten[i:i + 8], 2) for i in range(0, len(rewritten), 8)))


def split_annexb(data: bytes):
    starts = []
    i = 0
    while i + 3 <= len(data):
        if data[i:i + 3] == b"\x00\x00\x01":
            starts.append((i, 3))
            i += 3
        elif i + 4 <= len(data) and data[i:i + 4] == b"\x00\x00\x00\x01":
            starts.append((i, 4))
            i += 4
        else:
            i += 1
    out = []
    for idx, (pos, sc) in enumerate(starts):
        end = starts[idx + 1][0] if idx + 1 < len(starts) else len(data)
        out.append((data[pos:pos + sc], data[pos + sc:end]))
    return out


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=("novui", "nohrd", "videoformat5"))
    ap.add_argument("input")
    ap.add_argument("output")
    args = ap.parse_args()
    data = open(args.input, "rb").read()
    out = bytearray()
    changed = 0
    for start, nal in split_annexb(data):
        if nal and (nal[0] & 31) == 7:
            new = rewrite_sps(nal, args.mode)
            changed += new != nal
            nal = new
        out += start + nal
    if not changed:
        raise SystemExit("no matching SPS was changed")
    open(args.output, "wb").write(out)
    print(f"changed {changed} SPS NAL(s): {args.mode}")


if __name__ == "__main__":
    main()
