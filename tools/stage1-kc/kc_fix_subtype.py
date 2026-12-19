#!/usr/bin/env python3
"""Make the MH_FILESET top-level cpusubtype equal the com.apple.kernel member's.

kc-build.py copies the top-level cpusubtype from Apple's source collection (0xc0000002), while
our self-built arm64e kernel member carries 0x80000002. UniXNU DarwinBoot's ParseKernel() requires
the two words to be identical (`U32 (Data + Header + 8) != U32 (Data + 8)` -> EFI_LOAD_ERROR),
which is what stage 1.3 hit on hardware (2026-11-30). Only the 4-byte header word at offset 8 is
rewritten; the kernel member and every other byte stay as built. Idempotent.

Usage: kc_fix_subtype.py <kc.macho>
"""
import struct
import sys
from pathlib import Path

LC_FILESET_ENTRY = 0x80000035


def kernel_member_offset(data: bytes) -> int:
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    off, end = 32, 32 + sizeofcmds
    for _ in range(ncmds):
        if off + 8 > end:
            break
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == LC_FILESET_ENTRY:
            fileoff, name_off = struct.unpack_from("<QI", data, off + 16)
            name = data[off + name_off : off + cmdsize].split(b"\0", 1)[0]
            if name == b"com.apple.kernel":
                return fileoff
        off += cmdsize
    sys.exit("kc_fix_subtype: no com.apple.kernel LC_FILESET_ENTRY")


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = Path(sys.argv[1])
    data = bytearray(path.read_bytes())
    magic, cputype, top_sub, filetype = struct.unpack_from("<4I", data, 0)
    if magic != 0xFEEDFACF or cputype != 0x0100000C or filetype != 12:
        sys.exit("kc_fix_subtype: not an arm64 MH_FILESET")
    k = kernel_member_offset(data)
    kmagic, kcputype, k_sub = struct.unpack_from("<3I", data, k)
    if kmagic != 0xFEEDFACF or kcputype != cputype:
        sys.exit("kc_fix_subtype: kernel member header is not arm64 Mach-O")
    if (k_sub & 0x00FFFFFF) not in (0, 2):
        sys.exit(f"kc_fix_subtype: unexpected kernel cpusubtype {k_sub:#x}")
    if top_sub == k_sub:
        print(f"kc_fix_subtype: cpusubtype already {k_sub:#x}, unchanged")
        return
    struct.pack_into("<I", data, 8, k_sub)
    path.write_bytes(data)
    print(f"kc_fix_subtype: top-level cpusubtype {top_sub:#x} -> {k_sub:#x} (kernel member)")


if __name__ == "__main__":
    main()
