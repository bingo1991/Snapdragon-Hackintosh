#!/usr/bin/env python3
"""Assign a fresh APFS container/volume UUID family to an offline raw image.

This is used when a second macOS installation must coexist with an already
bootable APFS container.  The script follows the current checkpoint and its
container object map, verifies both active container-superblock copies and each
active volume superblock with Fletcher-64, rewrites their UUIDs, preserves
volume group relationships, and emits an optional mode-0600 JSON report for
building the matching ADT.  It deliberately does not pattern-scan ordinary
files for valid-looking APFS objects.

The input must be an unmounted raw image.  Linux must never mount the target
APFS filesystem itself; run apfsck and the QEMU helpers after this script.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import struct
import sys
import uuid
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT.parent
APFS_ADD = PROJECT / "xnulinux-dvm/scripts/apfs-add-volumes.py"
NXSB = 0x1
APSB = 0xD
ROLE_SYSTEM = 0x1
ROLE_DATA = 0x40
NULL_UUID = uuid.UUID(int=0)
ROLE_NAMES = {
    0x1: "System",
    0x8: "VM",
    0x10: "Preboot",
    0x40: "Data",
    0xC0: "Update",
}


def load_apfs_add():
    spec = importlib.util.spec_from_file_location("apfs_add_volumes", APFS_ADD)
    if spec is None or spec.loader is None:
        raise SystemExit(f"cannot load {APFS_ADD}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def fletcher64(data: bytes) -> bytes:
    lo = hi = 0
    for (word,) in struct.iter_unpack("<I", data):
        lo = (lo + word) % 0xFFFFFFFF
        hi = (hi + lo) % 0xFFFFFFFF
    c0 = 0xFFFFFFFF - ((lo + hi) % 0xFFFFFFFF)
    c1 = 0xFFFFFFFF - ((lo + c0) % 0xFFFFFFFF)
    return struct.pack("<II", c0, c1)


def read_block(fd: int, block: int, block_size: int) -> bytes:
    data = os.pread(fd, block_size, block * block_size)
    if len(data) != block_size:
        raise EOFError(f"short read at APFS block {block}")
    return data


def valid_block_data(data: bytes, magic: bytes, kind: int) -> bool:
    if len(data) < 4096 or data[32:36] != magic:
        return False
    if fletcher64(data[8:]) != data[:8]:
        return False
    return struct.unpack_from("<I", data, 24)[0] & 0xFFFF == kind


def read_active_volumes(path: Path):
    module = load_apfs_add()
    image = module.Image(str(path))
    try:
        container = module.Container(image)
        container_uuid = uuid.UUID(bytes=bytes(container.sb[72:88]))
        volumes = []
        for index, oid, block, apsb in container.volumes():
            name = bytes(apsb[704:960]).split(b"\0", 1)[0].decode("utf-8", "replace")
            role = struct.unpack_from("<H", apsb, 964)[0]
            vol_uuid = uuid.UUID(bytes=bytes(apsb[240:256]))
            group_uuid = uuid.UUID(bytes=bytes(apsb[1008:1024]))
            volumes.append(
                dict(index=index, oid=oid, block=block, name=name, role=role, uuid=vol_uuid, group=group_uuid)
            )
        return container_uuid, container.cp.sb_block, volumes
    finally:
        image.map.close()
        image.handle.close()


def new_uuid(used: set[uuid.UUID]) -> uuid.UUID:
    while True:
        candidate = uuid.uuid4()
        if candidate not in used:
            used.add(candidate)
            return candidate


def parse_uuid(text: str | None, label: str) -> uuid.UUID | None:
    if text is None:
        return None
    try:
        return uuid.UUID(text)
    except ValueError as exc:
        raise SystemExit(f"invalid {label}: {exc}") from exc


def write_report(path: Path, document: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as stream:
        json.dump(document, stream, indent=2, sort_keys=True)
        stream.write("\n")
    os.replace(temporary, path)
    path.chmod(0o600)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--container-uuid")
    parser.add_argument("--system-uuid")
    parser.add_argument("--data-uuid")
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()

    if not args.image.is_file():
        raise SystemExit(f"not a regular offline image: {args.image}")
    old_container, active_nxsb, old_volumes = read_active_volumes(args.image)
    by_role = {item["role"]: item for item in old_volumes}
    for required in (ROLE_SYSTEM, ROLE_DATA):
        if required not in by_role:
            raise SystemExit(f"missing required APFS role {ROLE_NAMES.get(required, hex(required))}")

    old_identifiers = {old_container}
    for item in old_volumes:
        old_identifiers.add(item["uuid"])
        old_identifiers.add(item["group"])

    used: set[uuid.UUID] = set()

    def explicit(text: str | None, label: str) -> uuid.UUID:
        supplied = parse_uuid(text, label)
        if supplied is None:
            value = new_uuid(used)
        else:
            if supplied in used:
                raise SystemExit(f"duplicate {label}")
            if supplied in old_identifiers:
                raise SystemExit(f"{label} must differ from every old identifier")
            used.add(supplied)
            value = supplied
        return value

    container_new = explicit(args.container_uuid, "container UUID")
    system_new = explicit(args.system_uuid, "System UUID")
    data_new = explicit(args.data_uuid, "Data UUID")

    new_volume_uuids: dict[uuid.UUID, uuid.UUID] = {}
    for item in old_volumes:
        if item["role"] == ROLE_SYSTEM:
            replacement = system_new
        elif item["role"] == ROLE_DATA:
            replacement = data_new
        else:
            replacement = new_uuid(used)
        new_volume_uuids[item["uuid"]] = replacement

    old_data_group = by_role[ROLE_DATA]["group"]
    new_data_group = data_new
    group_replacements: dict[uuid.UUID, uuid.UUID] = {}
    for item in old_volumes:
        old_group = item["group"]
        if old_group in group_replacements:
            continue
        if old_group == NULL_UUID:
            # mkapfs stores an all-zero group id on standalone VM, Preboot
            # and Update volumes.  Turning that into a UUID without setting
            # APFS_FEATURE_VOLGRP_SYSTEM_INO_SPACE makes apfsck (correctly)
            # reject them as malformed volume-group members.
            group_replacements[old_group] = NULL_UUID
        elif old_group == old_data_group:
            group_replacements[old_group] = new_data_group
        else:
            group_replacements[old_group] = new_uuid(used)

    with args.image.open("r+b") as handle:
        block_size_raw = os.pread(handle.fileno(), 4, 36)
        if len(block_size_raw) != 4:
            raise SystemExit("image is too small")
        block_size = struct.unpack("<I", block_size_raw)[0]
        if block_size < 4096 or block_size & (block_size - 1):
            raise SystemExit(f"unsupported APFS block size {block_size}")
        handle.seek(0)
        prefix = handle.read(4096)
        if len(prefix) != 4096 or prefix[32:36] != b"NXSB":
            raise SystemExit("no APFS container superblock at offset 0")

        size = os.fstat(handle.fileno()).st_size
        fd = handle.fileno()
        if active_nxsb * block_size + block_size > size:
            raise SystemExit(f"active NXSB block {active_nxsb} lies outside the image")
        nx_blocks = sorted({0, active_nxsb})
        apsb_blocks = sorted({item["block"] for item in old_volumes})

        # Validate every block before changing the first one.  Older APFS
        # objects elsewhere in the image are intentionally left alone: unlike
        # a blind whole-image pattern scan, this cannot rewrite a valid APFS
        # superblock that happens to be stored inside an ordinary user file.
        for block in nx_blocks:
            data = read_block(fd, block, block_size)
            if not valid_block_data(data, b"NXSB", NXSB) or uuid.UUID(bytes=bytes(data[72:88])) != old_container:
                raise SystemExit(f"block {block}: not the expected active APFS container superblock")
        for block in apsb_blocks:
            data = read_block(fd, block, block_size)
            if not valid_block_data(data, b"APSB", APSB):
                raise SystemExit(f"block {block}: not an active APFS volume superblock")
            if uuid.UUID(bytes=bytes(data[240:256])) not in new_volume_uuids:
                raise SystemExit(f"block {block}: unexpected APFS volume UUID")

        seen_volume_uuids: set[uuid.UUID] = set()
        rewritten_apsb = 0
        for block in nx_blocks:
            data = bytearray(read_block(fd, block, block_size))
            data[72:88] = container_new.bytes
            data[:8] = fletcher64(bytes(data[8:]))
            os.pwrite(fd, data, block * block_size)

        for block in apsb_blocks:
            data = bytearray(read_block(fd, block, block_size))
            old_uuid = uuid.UUID(bytes=bytes(data[240:256]))
            if old_uuid not in new_volume_uuids:
                continue
            old_group = uuid.UUID(bytes=bytes(data[1008:1024]))
            if old_group not in group_replacements:
                raise SystemExit(f"APSB block {block}: unknown old group {old_group}")
            data[240:256] = new_volume_uuids[old_uuid].bytes
            data[1008:1024] = group_replacements[old_group].bytes
            data[:8] = fletcher64(bytes(data[8:]))
            os.pwrite(fd, data, block * block_size)
            seen_volume_uuids.add(old_uuid)
            rewritten_apsb += 1
        os.fsync(fd)

    missing = [item["name"] for item in old_volumes if item["uuid"] not in seen_volume_uuids]
    if missing:
        raise SystemExit("no APSB copy rewritten for volumes: " + ", ".join(missing))

    report_volumes = []
    for item in old_volumes:
        report_volumes.append(
            {
                "index": item["index"],
                "name": item["name"],
                "role": ROLE_NAMES.get(item["role"], f"0x{item['role']:x}"),
                "uuid": str(new_volume_uuids[item["uuid"]]).upper(),
                "group": str(group_replacements[item["group"]]).upper(),
            }
        )
    volume_values = list(new_volume_uuids.values())
    group_values = list(group_replacements.values())
    identifiers_unique = (
        container_new not in set(volume_values)
        and container_new not in set(group_values)
        and len(set(volume_values)) == len(volume_values)
        and len(set(group_values)) == len(group_values)
    )
    report = {
        "image": str(args.image.resolve()),
        "block_size": block_size,
        "container_uuid": str(container_new).upper(),
        "nx_blocks_rewritten": len(nx_blocks),
        "apsb_blocks_rewritten": rewritten_apsb,
        "volumes": report_volumes,
        "all_new_identifiers_unique": identifiers_unique,
    }
    if args.report:
        write_report(args.report.resolve(), report)
    print(
        f"APFS_UUID_REWRITE_OK nx={len(nx_blocks)} apsb={rewritten_apsb} "
        f"volumes={len(old_volumes)} unique={int(report['all_new_identifiers_unique'])}"
    )
    return 0 if report["all_new_identifiers_unique"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
