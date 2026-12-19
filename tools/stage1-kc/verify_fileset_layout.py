#!/usr/bin/env python3
"""Verify structural invariants of a rebuilt MH_FILESET kernel collection.

The ASUS KC is assembled on Linux from a source-built kernel plus separately
linked native kexts.  Correctness must therefore be checked by structural
invariants, not by requiring source changes to reproduce one historical set of
kext addresses.

Checks:
* top-level and fileset segments are non-overlapping and correctly file-backed;
* every fileset Mach-O header is covered by its advertised top-level segment;
* every child segment is contained in a compatible top-level segment;
* non-shared child segments do not overlap another fileset member;
* every chained-fixup target lands in a real fileset segment;
* DATA/DATA_CONST contains no unchained absolute pointer into the collection;
* kmod_info, prelink load addresses, and native start/stop fixups are coherent.
"""

import argparse
import plistlib
import struct
import sys
from pathlib import Path

PAGE = 0x4000
MASK64 = (1 << 64) - 1
LC_SEGMENT_64 = 0x19
LC_FILESET_ENTRY = 0x80000035


def fail(message):
    raise SystemExit(f"[FAIL] {message}")


def cstr(raw):
    return raw.split(b"\0", 1)[0].decode(errors="replace")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kc", type=Path)
    parser.add_argument("--dvm", type=Path, required=True)
    args = parser.parse_args()

    sys.path.insert(0, str(args.dvm / "scripts"))
    import fileset_kc

    data = args.kc.read_bytes()
    kc = fileset_kc.Kernelcache(data)
    base = kc.base
    top = [s for s in kc.segments if s["size"]]
    top.sort(key=lambda s: s["va"])

    for segment in top:
        if segment["fileoff"] + segment["filesize"] > len(data):
            fail(f"top-level {segment['name']} exceeds the KC file")
    for left, right in zip(top, top[1:]):
        if right["va"] < left["va"] + left["size"]:
            fail(f"top-level segments overlap: {left['name']} / {right['name']}")

    # Re-read LC_FILESET_ENTRY commands instead of trusting the parser's dict:
    # duplicate bundle IDs would otherwise silently overwrite one another.
    raw_entries = []
    off = 32
    for _ in range(struct.unpack_from("<I", data, 16)[0]):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == LC_FILESET_ENTRY:
            va, fileoff, name_off, _ = struct.unpack_from("<QQII", data, off + 8)
            if name_off < 32 or name_off >= cmdsize:
                fail("LC_FILESET_ENTRY has an invalid name offset")
            raw_entries.append((cstr(data[off + name_off:off + cmdsize]), va, fileoff))
        off += cmdsize
    names = [name for name, _, _ in raw_entries]
    if len(names) != len(set(names)):
        duplicates = sorted({name for name in names if names.count(name) > 1})
        fail(f"duplicate LC_FILESET_ENTRY identifiers: {duplicates}")
    if set(names) != set(kc.entries):
        fail("LC_FILESET_ENTRY set does not match parsed entries")

    def parent_for(va, size, fileoff, filesize):
        hits = []
        for segment in top:
            if not (segment["va"] <= va and va + size <= segment["va"] + segment["size"]):
                continue
            if filesize:
                relative = va - segment["va"]
                if relative > segment["filesize"]:
                    continue
                if filesize > segment["filesize"] - relative:
                    continue
                if fileoff != segment["fileoff"] + relative:
                    continue
            hits.append(segment)
        return hits

    child_ranges = []
    for name, entry_va, entry_fileoff in raw_entries:
        if entry_va & 7:
            fail(f"{name}: fileset header VA is not 8-byte aligned")
        if entry_fileoff != entry_va - base:
            fail(f"{name}: flat image file offset does not match its VM address")
        header_at = entry_fileoff
        if header_at + 32 > len(data):
            fail(f"{name}: Mach-O header lies past end of file")
        magic, cpu, subtype, filetype, ncmds, sizeofcmds, _, _ = struct.unpack_from("<8I", data, header_at)
        if magic != 0xFEEDFACF or cpu != 0x0100000C:
            fail(f"{name}: bad arm64 Mach-O header")
        expected_type = 2 if name == "com.apple.kernel" else 0xB
        if filetype != expected_type:
            fail(f"{name}: unexpected Mach-O file type {filetype:#x}")

        member = kc.macho(name)
        if member["header_va"] != entry_va or member["header_at"] != entry_fileoff:
            fail(f"{name}: fileset entry and child header disagree")
        for segment in member["segments"]:
            if not segment["size"]:
                continue
            # Fileset child __DATA_CONST segments may legitimately have a
            # broader maxprot than the collection's top-level load command;
            # XNU reads both levels separately.  DarwinBoot likewise checks
            # containment/mapping here rather than requiring equal maxprot.
            hits = parent_for(segment["va"], segment["size"],
                              segment["fileoff"], segment["filesize"])
            if not hits:
                fail(f"{name}: segment {segment['name']} is not covered by a compatible top-level segment")
            if segment["name"] not in ("__LINKEDIT", "__LINKINFO"):
                child_ranges.append((segment["va"], segment["va"] + segment["size"], name, segment["name"]))

    child_ranges.sort()
    for left, right in zip(child_ranges, child_ranges[1:]):
        if right[0] < left[1]:
            fail(f"child segments overlap: {left[2]}:{left[3]} / {right[2]}:{right[3]}")

    sites = {}
    for site_va, _raw, target, *_ in kc.chained_sites():
        # Format-8 chains step in 4-byte units and kernel structures may place
        # pointers in packed objects, so 4-byte alignment is valid.
        if site_va & 3:
            fail(f"chained pointer at {site_va:#x} is not 4-byte aligned")
        sites[site_va] = target
        if not any(lo <= target < hi for lo, hi, _, _ in child_ranges):
            fail(f"chained pointer at {site_va:#x} targets unmapped address {target:#x}")

    # All absolute collection pointers must have been rewritten as chain sites.
    # Scan only writable data, where raw kernel pointers are meaningful; headers
    # and the serialized __PRELINK_INFO XML legitimately contain raw addresses.
    lo, hi = base, base + len(data)
    for segment in top:
        if segment["name"] not in ("__DATA_CONST", "__DATA"):
            continue
        start = (segment["va"] + 7) & ~7
        end = segment["va"] + segment["filesize"]
        for va in range(start, end - 7, 8):
            if va in sites:
                continue
            value = struct.unpack_from("<Q", data, va - base)[0]
            if lo <= value < hi:
                fail(f"unchained absolute collection pointer at {va:#x} -> {value:#x}")

    # Cross-check native kext kmod metadata and start/stop chained pointers.
    prelink = next(s for s in kc.segments if s["name"] == "__PRELINK_INFO")
    section = prelink["sections"][0]
    info = plistlib.loads(data[section["fileoff"]:section["fileoff"] + section["size"]].split(b"\0", 1)[0])
    by_id = {entry["CFBundleIdentifier"]: entry for entry in info["_PrelinkInfoDictionary"]}
    native_count = 0
    for name, entry_va, _ in raw_entries:
        if not name.startswith("com.x1e.driver."):
            continue
        native_count += 1
        entry = by_id.get(name)
        if entry is None:
            fail(f"{name}: missing __PRELINK_INFO entry")
        if (entry.get("_PrelinkExecutableLoadAddr", 0) & MASK64) != entry_va:
            fail(f"{name}: _PrelinkExecutableLoadAddr does not match the fileset entry")
        kmod_va = entry.get("_PrelinkKmodInfo", 0) & MASK64
        if not lo <= kmod_va < hi:
            fail(f"{name}: invalid _PrelinkKmodInfo {kmod_va:#x}")
        kmod_at = kmod_va - base
        fields = struct.unpack_from("<iQQQQQQ", data, kmod_at + 144)
        address, size, _hdr_size, _start_raw, _stop_raw = fields[2:7]
        if address != entry_va:
            fail(f"{name}: kmod_info.address {address:#x} != entry {entry_va:#x}")
        text = next(s for s in kc.macho(name)["segments"] if s["name"] == "__TEXT")
        if size != text["size"]:
            fail(f"{name}: kmod_info.size {size:#x} != __TEXT size {text['size']:#x}")

        executable = [(s["va"], s["va"] + s["size"]) for s in kc.macho(name)["segments"]
                      if s["size"] and s["maxprot"] & 4]
        for field, label in ((kmod_va + 180, "start"), (kmod_va + 188, "stop")):
            target = sites.get(field)
            if target is None:
                fail(f"{name}: kmod_info.{label} is not a chained pointer")
            if not any(low <= target < high for low, high in executable):
                fail(f"{name}: kmod_info.{label} targets {target:#x}, outside executable segments")

    if native_count < 2:
        fail("KC contains too few native X1E kexts")
    print(f"verify_fileset_layout: PASS ({len(raw_entries)} members, {native_count} native kexts, {len(sites)} chained pointers)")


if __name__ == "__main__":
    main()
