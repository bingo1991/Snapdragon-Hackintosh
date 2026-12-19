#!/usr/bin/env python3
"""Add all Mach-O slice CDHashes of a GPU plugin bundle to a UniXNU trustcache bundle.

Usage:
  add-gpu-bundle-trustcache.py --bundle /path/XnuCpuMetal.bundle \
      --original /path/kc-x1e.macho.trustcache --output /path/out.trustcache

The output keeps every original trustcache module and prepends one owner
module containing the bundle's arm64 and arm64e CodeDirectory hashes.
"""
import argparse
import hashlib
import struct
import uuid
from pathlib import Path

LC_CODE_SIGNATURE = 0x1D
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CSSLOT_CODEDIRECTORY = 0
CS_HASHTYPE_SHA256 = 2


def thin_cdhash(data: bytes):
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != 0xFEEDFACF:
        return None
    ncmds = struct.unpack_from("<I", data, 16)[0]
    at = 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", data, at)
        if size < 8:
            raise ValueError("invalid Mach-O load command size")
        if cmd == LC_CODE_SIGNATURE:
            off, length = struct.unpack_from("<II", data, at + 8)
            blob = data[off:off + length]
            magic, _, count = struct.unpack_from(">III", blob, 0)
            if magic != CSMAGIC_EMBEDDED_SIGNATURE:
                raise ValueError("invalid embedded signature superblob")
            for i in range(count):
                kind, start = struct.unpack_from(">II", blob, 12 + 8 * i)
                cd_magic, cd_len = struct.unpack_from(">II", blob, start)
                hash_type = blob[start + 37]
                if kind == CSSLOT_CODEDIRECTORY and cd_magic == CSMAGIC_CODEDIRECTORY:
                    if hash_type != CS_HASHTYPE_SHA256:
                        raise ValueError(f"unsupported CodeDirectory hash type {hash_type}")
                    return hashlib.sha256(blob[start:start + cd_len]).digest()[:20]
            raise ValueError("no SHA-256 CodeDirectory in Mach-O signature")
        at += size
    return None


def macho_cdhashes(path: Path):
    data = path.read_bytes()
    if len(data) < 8:
        return []
    raw = data[:4]
    if raw == b"\xca\xfe\xba\xbe":  # FAT_MAGIC (big-endian header)
        count = struct.unpack_from(">I", data, 4)[0]
        out = []
        for i in range(count):
            cputype, cpusubtype, off, size, align = struct.unpack_from(">IIIII", data, 8 + 20 * i)
            h = thin_cdhash(data[off:off + size])
            if h is not None:
                out.append((cputype, cpusubtype, h))
        return out
    if raw == b"\xca\xfe\xba\xbf":  # FAT_MAGIC_64
        count = struct.unpack_from(">I", data, 4)[0]
        out = []
        for i in range(count):
            cputype, cpusubtype, off, size, align, _ = struct.unpack_from(">IIIIII", data, 8 + 32 * i)
            h = thin_cdhash(data[off:off + size])
            if h is not None:
                out.append((cputype, cpusubtype, h))
        return out
    h = thin_cdhash(data)
    return [(0, 0, h)] if h is not None else []


def trust_bundle(hashes, original: bytes) -> bytes:
    count = struct.unpack_from("<I", original, 0)[0]
    starts = struct.unpack_from(f"<{count}I", original, 4)
    originals = [original[start:end] for start, end in
                 zip(starts, list(starts[1:]) + [len(original)])]
    hashes = sorted(set(hashes))
    identifier = uuid.uuid5(uuid.NAMESPACE_URL,
                            "droidvm-macos-gpu:" + "".join(h.hex() for h in hashes))
    own = (struct.pack("<I16sI", 2, identifier.bytes, len(hashes)) +
           b"".join(h + bytes([2, 0, 0, 0]) for h in hashes))
    modules = [own, *originals]
    header = 4 + 4 * len(modules)
    offsets = []
    cursor = header
    for module in modules:
        offsets.append(cursor)
        cursor += len(module)
    return struct.pack(f"<{len(modules) + 1}I", len(modules), *offsets) + b"".join(modules)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bundle", required=True, type=Path)
    ap.add_argument("--original", required=True, type=Path)
    ap.add_argument("--output", required=True, type=Path)
    args = ap.parse_args()

    found = []
    for p in sorted(args.bundle.rglob("*")):
        if not p.is_file():
            continue
        for cputype, cpusubtype, h in macho_cdhashes(p):
            found.append(h)
            print(f"{p.relative_to(args.bundle)} cpu={cputype:#x}/{cpusubtype:#x} cdhash={h.hex()}")
    if not found:
        raise SystemExit("no signed Mach-O files found in bundle")

    original = args.original.read_bytes()
    if all(h + b"\x02\x00\x00\x00" in original for h in found):
        print("all GPU bundle CDHashes already present; preserving original trustcache")
        args.output.write_bytes(original)
    else:
        args.output.write_bytes(trust_bundle(found, original))
        print(f"prepended owner module with {len(set(found))} CDHashes -> {args.output} "
              f"({len(original)} -> {args.output.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
