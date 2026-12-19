#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Set the APFS role (and optionally the name) of an empty volume in a raw container.

Linux-only iBootSystemContainer (iSC) construction needs a volume with the
xART role (0x100), which mkapfs cannot create directly. This script patches the
matching APSB volume superblocks and recomputes their Fletcher-64 checksums.

Usage:
    tools/apfs-set-role.py IMAGE VOLUME_NAME ROLE [--rename NEW_NAME]
"""
import argparse
import mmap
import struct

APSB_NAME = 704
APSB_ROLE = 964
PAGE = 4096


def checksum(block: bytes) -> bytes:
    a = b = 0
    mod = 0xFFFFFFFF
    for (word,) in struct.iter_unpack("<I", block[8:]):
        a = (a + word) % mod
        b = (b + a) % mod
    low = mod - (a + b) % mod
    high = mod - (a + low) % mod
    return struct.pack("<II", low, high)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("volume")
    ap.add_argument("role", type=lambda x: int(x, 0))
    ap.add_argument("--rename")
    args = ap.parse_args()

    with open(args.image, "r+b") as f:
        m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_WRITE)
        changed = 0
        pos = m.find(b"APSB")
        while pos >= 0:
            block_off = pos - 32
            if block_off % PAGE == 0:
                block = bytes(m[block_off:block_off + PAGE])
                if block[:8] == checksum(block):
                    name = block[APSB_NAME:APSB_NAME + 256].split(b"\0", 1)[0].decode(errors="replace")
                    if name == args.volume:
                        out = bytearray(block)
                        struct.pack_into("<H", out, APSB_ROLE, args.role)
                        if args.rename:
                            enc = args.rename.encode()[:255] + b"\0"
                            out[APSB_NAME:APSB_NAME + 256] = enc + bytes(256 - len(enc))
                        out[0:8] = checksum(bytes(out))
                        m[block_off:block_off + PAGE] = out
                        changed += 1
            pos = m.find(b"APSB", pos + 4)
        m.flush()
        m.close()
    print(f"patched {changed} volume superblock copies: {args.volume} -> role {args.role:#x}"
          + (f" name {args.rename!r}" if args.rename else ""))
    return 0 if changed else 1


if __name__ == "__main__":
    raise SystemExit(main())
