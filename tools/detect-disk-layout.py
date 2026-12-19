#!/usr/bin/env python3
"""Read the GPT of the Yoga's NVMe (or a disk image) and print the disk values config/machine.env needs.

Read-only: opens the device with O_RDONLY and never writes.

    sudo tools/detect-disk-layout.py                 # /dev/nvme0n1
    sudo tools/detect-disk-layout.py /dev/nvme0n1 --write   # also fill config/machine.env

It finds the Apple APFS (7C3457EF-...) and iSC (69646961-...) partitions you created, the free "safe gap"
that holds them (between the neighbouring non-Apple partitions), the kernel-log ring (last 1 MiB of iSC)
and the APFS container UUID (nx_uuid of the container superblock).
X1E_ROOT_UUID / X1E_BOOT_UUID are APFS *volume* UUIDs: read them with `diskutil apfs list`, see the guide.
"""
import argparse
import struct
import sys
import uuid
from pathlib import Path

APFS = uuid.UUID("7C3457EF-0000-11AA-AA11-00306543ECAC")
ISC = uuid.UUID("69646961-6700-11AA-AA11-00306543ECAC")
SECTOR = 512
ROOT = Path(__file__).resolve().parents[1]


def read(f, lba, count=1):
    f.seek(lba * SECTOR)
    return f.read(count * SECTOR)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("disk", nargs="?", default="/dev/nvme0n1")
    ap.add_argument("--write", action="store_true", help="update the disk fields of config/machine.env")
    args = ap.parse_args()

    with open(args.disk, "rb", buffering=0) as f:
        hdr = read(f, 1)
        if hdr[:8] != b"EFI PART":
            sys.exit("no GPT header at LBA 1 (is this the right disk, and 512-byte sectors?)")
        part_lba, count, esize = struct.unpack_from("<QII", hdr, 72)
        table = read(f, part_lba, (count * esize + SECTOR - 1) // SECTOR)
        parts = []
        for i in range(count):
            e = table[i * esize:(i + 1) * esize]
            ptype = uuid.UUID(bytes_le=e[:16])
            if ptype.int == 0:
                continue
            first, last = struct.unpack_from("<QQ", e, 32)
            name = e[56:128].decode("utf-16-le").rstrip("\0")
            parts.append((first, last, ptype, i + 1, name))
        parts.sort()
        print(f"{'#':>3} {'first LBA':>12} {'last LBA':>12} {'size':>10}  type / name")
        for first, last, ptype, idx, name in parts:
            tag = "APFS" if ptype == APFS else "iSC" if ptype == ISC else str(ptype)
            print(f"{idx:>3} {first:>12} {last:>12} {(last - first + 1) * SECTOR / 2**30:>8.2f}G  {tag} {name}")

        apfs = [p for p in parts if p[2] == APFS]
        isc = [p for p in parts if p[2] == ISC]
        if len(apfs) != 1 or len(isc) != 1:
            sys.exit("\nneed exactly one APFS and one iSC partition (see the install guide, step 3)")
        apple = sorted(apfs + isc)
        lo, hi = apple[0][0], apple[-1][1]
        before = [p for p in parts if p[1] < lo and p[2] not in (APFS, ISC)]
        after = [p for p in parts if p[0] > hi and p[2] not in (APFS, ISC)]
        if any(lo < p[0] < hi for p in parts if p[2] not in (APFS, ISC)):
            sys.exit("a non-Apple partition sits between the APFS and iSC partitions; keep them adjacent")
        safe_first = (max(p[1] for p in before) + 1) if before else lo
        safe_last = (min(p[0] for p in after) - 1) if after else hi
        isc_first, isc_last = isc[0][0], isc[0][1]
        if (isc_last - isc_first + 1) * SECTOR < 501 * 2**20:
            sys.exit("iSC partition must be at least 501 MiB (500 MiB container + 1 MiB log ring)")
        log_lba = isc_last - 2047
        nx = read(f, apfs[0][0], 8)
        container = str(uuid.UUID(bytes=nx[72:88])).upper() if nx[32:36] == b"NXSB" else ""

    values = {
        "X1E_NVME_SAFE_FIRST": str(safe_first),
        "X1E_NVME_SAFE_LAST": str(safe_last),
        "X1E_NVME_LOG_RING_LBA": str(log_lba),
        "X1E_APFS_CONTAINER_UUID": container,
    }
    print()
    for k, v in values.items():
        print(f"{k}={v}")
    if not container:
        print("# APFS partition has no container superblock yet: copy the macOS image first, then rerun", file=sys.stderr)
    if args.write:
        env = ROOT / "config" / "machine.env"
        if not env.exists():
            sys.exit(f"{env} missing: run tools/gen-identity.py first")
        lines = env.read_text().splitlines()
        out = []
        for line in lines:
            key = line.split("=", 1)[0] if "=" in line and not line.lstrip().startswith("#") else None
            out.append(f"{key}={values[key]}" if key in values and values[key] else line)
        env.write_text("\n".join(out) + "\n")
        print(f"updated {env}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
