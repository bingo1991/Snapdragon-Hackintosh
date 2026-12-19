#!/usr/bin/env python3
"""Inspect and repair the APFS Data volume cloneinfo_xid field.

linux-apfs-rw can write the file data and metadata of an APFS Data volume but
leave apfs_cloneinfo_xid at the value from an older transaction.  macOS 27
then refuses to mount that volume, usually before launchd.  This tool locates
the volume superblocks through the latest APFS checkpoint mappings, checks
their object and Fletcher-64 checksums, and (only with --repair) writes back
the single affected 4 KiB object block.

The expected value is the volume superblock's own object transaction id
(o_xid), the same invariant used for the previous manual repairs on block
14385182 and block 14389322.

Usage:
  tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19
  sudo tools/apfs-repair-cloneinfo.py /dev/nvme0n1p19 --repair
"""

from __future__ import annotations

import argparse
import datetime as dt
import os
import struct
import sys
from dataclasses import dataclass
from pathlib import Path


NX_MAGIC = 0x4253584E
APSB_MAGIC = 0x42535041
OBJ_PHYSICAL = 0x40000000
OBJ_EPHEMERAL = 0x80000000
OBJ_TYPE_MASK = 0x0000FFFF
OBJ_FLAGS_MASK = 0xFFFF0000
OBJ_TYPE_NX_SUPERBLOCK = 0x01
OBJ_TYPE_BTREE = 0x02
OBJ_TYPE_BTREE_NODE = 0x03
OBJ_TYPE_OMAP = 0x0B
OBJ_TYPE_CHECKPOINT_MAP = 0x0C
BTN_ROOT = 0x0001
BTN_LEAF = 0x0002
BTN_FIXED_KV_SIZE = 0x0004
BTREE_INFO_SIZE = 40
OMAP_KEY_SIZE = 16
OMAP_LEAF_VAL_SIZE = 16
OMAP_INTERNAL_VAL_SIZE = 8
VOL_ROLE_DATA = 0x40

DEFAULT_BACKUP_ROOT = (
    Path(__file__).resolve().parents[1] / "build/efi/apfs-backups"
)


class APFSError(RuntimeError):
    pass


def fletcher64(data: bytes) -> int:
    if len(data) % 4:
        raise APFSError("Fletcher-64 input is not a multiple of four bytes")
    words = struct.unpack(f"<{len(data) // 4}I", data)
    sum1 = 0
    sum2 = 0
    for word in words:
        sum1 += word
        sum2 += sum1
    c1 = 0xFFFFFFFF - ((sum1 + sum2) % 0xFFFFFFFF)
    c2 = 0xFFFFFFFF - ((sum1 + c1) % 0xFFFFFFFF)
    return (c2 << 32) | c1


def verify_object(block: bytes, label: str) -> None:
    if len(block) < 32:
        raise APFSError(f"{label}: object is shorter than its header")
    stored = struct.unpack_from("<Q", block, 0)[0]
    actual = fletcher64(block[8:])
    if stored != actual:
        raise APFSError(
            f"{label}: bad Fletcher-64 (stored {stored:#x}, actual {actual:#x})"
        )


def object_header(block: bytes) -> tuple[int, int, int, int]:
    oid, xid, obj_type, subtype = struct.unpack_from("<QQII", block, 8)
    return oid, xid, obj_type & OBJ_TYPE_MASK, subtype


@dataclass
class Volume:
    fs_index: int
    oid: int
    paddr: int
    name: str
    role: int
    xid: int
    clone_epoch: int
    clone_xid: int
    block: bytes


class APFSContainer:
    def __init__(self, fd: int):
        self.fd = fd
        first = os.pread(fd, 4096, 0)
        if len(first) != 4096:
            raise APFSError("cannot read APFS block zero")
        magic = struct.unpack_from("<I", first, 0x20)[0]
        if magic != NX_MAGIC:
            raise APFSError(f"block zero is not APFS NXSB (magic {magic:#x})")
        self.block_size = struct.unpack_from("<I", first, 0x24)[0]
        if self.block_size < 4096 or self.block_size > 65536:
            raise APFSError(f"unsupported APFS block size {self.block_size}")
        if self.block_size != 4096:
            first = self.read_block(0)
        verify_object(first, "block zero")
        self.block_zero = first
        self.desc_blocks = struct.unpack_from("<I", first, 0x68)[0] & 0x7FFFFFFF
        self.data_blocks = struct.unpack_from("<I", first, 0x6C)[0]
        self.desc_base = struct.unpack_from("<Q", first, 0x70)[0]
        self.data_base = struct.unpack_from("<Q", first, 0x78)[0]
        if self.desc_blocks == 0 or self.desc_blocks > 10000:
            raise APFSError(f"unreasonable checkpoint descriptor count {self.desc_blocks}")
        if self.desc_base >> 63:
            raise APFSError("checkpoint descriptor tree is not supported")

    def read_block(self, block: int) -> bytes:
        data = os.pread(self.fd, self.block_size, block * self.block_size)
        if len(data) != self.block_size:
            raise APFSError(
                f"short read at block {block}: got {len(data)}, expected {self.block_size}"
            )
        return data

    def latest_checkpoint(self) -> tuple[int, int, bytes]:
        """Return (descriptor index, xid, superblock block)."""
        best: tuple[int, int, bytes] | None = None
        for index in range(self.desc_blocks):
            block_no = self.desc_base + index
            block = self.read_block(block_no)
            if struct.unpack_from("<I", block, 0x20)[0] != NX_MAGIC:
                continue
            try:
                verify_object(block, f"checkpoint descriptor {index}")
            except APFSError:
                continue
            _, xid, obj_type, _ = object_header(block)
            if obj_type != OBJ_TYPE_NX_SUPERBLOCK:
                continue
            if best is None or xid > best[1]:
                best = (index, xid, block)
        if best is None:
            raise APFSError("no valid checkpoint superblock in descriptor area")
        return best

    def checkpoint_mappings(
        self, desc_index: int, checkpoint_block: bytes
    ) -> dict[int, tuple[int, int, int]]:
        """Return oid -> (paddr, type, subtype) for the latest checkpoint."""
        desc_len = struct.unpack_from("<I", checkpoint_block, 0x8C)[0]
        if desc_len < 2 or desc_len > self.desc_blocks:
            raise APFSError(f"invalid checkpoint descriptor length {desc_len}")

        mappings: dict[int, tuple[int, int, int]] = {}
        for offset in range(desc_len - 1):
            index = (desc_index + offset) % self.desc_blocks
            bno = self.desc_base + index
            block = self.read_block(bno)
            verify_object(block, f"checkpoint mapping block {bno}")
            oid, _, obj_type, subtype = object_header(block)
            if oid != bno:
                raise APFSError(
                    f"checkpoint map block {bno} has mismatched object id {oid}"
                )
            if obj_type != OBJ_TYPE_CHECKPOINT_MAP or subtype != 0:
                raise APFSError(
                    f"checkpoint map block {bno} has type {obj_type:#x}/{subtype:#x}"
                )

            flags, count = struct.unpack_from("<II", block, 0x20)
            if 0x28 + count * 40 > self.block_size:
                raise APFSError(f"checkpoint map block {bno} has too many entries")
            for entry in range(count):
                (
                    cpm_type,
                    cpm_subtype,
                    cpm_size,
                    cpm_pad,
                    cpm_fs_oid,
                    cpm_oid,
                    cpm_paddr,
                ) = struct.unpack_from("<IIIIQQQ", block, 0x28 + entry * 40)
                if cpm_pad:
                    raise APFSError(f"checkpoint map {bno}[{entry}] has nonzero padding")
                if cpm_fs_oid:
                    raise APFSError(
                        f"checkpoint map {bno}[{entry}] belongs to a volume"
                    )
                if cpm_size == 0 or cpm_size % self.block_size:
                    raise APFSError(
                        f"checkpoint map {bno}[{entry}] has invalid size {cpm_size}"
                    )
                if not cpm_paddr:
                    raise APFSError(f"checkpoint map {bno}[{entry}] has zero paddr")
                if cpm_oid in mappings:
                    raise APFSError(
                        f"checkpoint maps expose duplicate oid {cpm_oid}"
                    )
                mappings[cpm_oid] = (cpm_paddr, cpm_type, cpm_subtype)

            # The final mapping block is marked LAST.  The parser is explicit
            # about flags so an unmarked block cannot be silently ignored.
            if flags & ~0x1:
                raise APFSError(f"checkpoint map block {bno} has flags {flags:#x}")
            if flags & 0x1:
                expected = desc_len - 1
                if offset + 1 != expected:
                    raise APFSError(
                        f"checkpoint map ends after {offset + 1} blocks, "
                        f"expected {expected}"
                    )
        return mappings

    def container_omap_lookup(
        self,
        checkpoint: bytes,
        checkpoint_xid: int,
        wanted_oids: set[int],
    ) -> dict[int, int]:
        """Resolve virtual volume OIDs through the container object map."""
        omap_oid = struct.unpack_from("<Q", checkpoint, 0xA0)[0]
        if not omap_oid:
            raise APFSError("checkpoint has no container object map")
        omap = self.read_block(omap_oid)
        verify_object(omap, f"container omap {omap_oid}")
        omap_header_oid, _, obj_type, subtype = object_header(omap)
        if omap_header_oid != omap_oid:
            raise APFSError(
                f"container omap block {omap_oid} has object id {omap_header_oid}"
            )
        if obj_type != OBJ_TYPE_OMAP or subtype != 0:
            raise APFSError(
                f"container omap {omap_oid} has unexpected type "
                f"{obj_type:#x}/{subtype:#x}"
            )

        tree_root = struct.unpack_from("<Q", omap, 0x30)[0]
        if not tree_root:
            raise APFSError("container omap has no tree root")

        candidates: dict[int, list[tuple[int, int]]] = {
            oid: [] for oid in wanted_oids
        }
        visited: set[int] = set()
        node_count = 0

        def walk(node_oid: int, expected_level: int | None) -> None:
            nonlocal node_count
            if node_oid in visited:
                raise APFSError(f"container omap tree contains cycle at {node_oid}")
            visited.add(node_oid)
            node_count += 1
            if node_count > 100_000:
                raise APFSError("container omap tree is unreasonably large")

            block = self.read_block(node_oid)
            verify_object(block, f"container omap node {node_oid}")
            header_oid, _, obj_type, subtype = object_header(block)
            if header_oid != node_oid:
                raise APFSError(
                    f"container omap node {node_oid} has object id {header_oid}"
                )
            if subtype != OBJ_TYPE_OMAP:
                raise APFSError(
                    f"container omap node {node_oid} has subtype {subtype:#x}"
                )

            flags, level, nkeys = struct.unpack_from("<HHI", block, 0x20)
            is_root = bool(flags & BTN_ROOT)
            is_leaf = bool(flags & BTN_LEAF)
            if not flags & BTN_FIXED_KV_SIZE:
                raise APFSError(
                    f"container omap node {node_oid} is not fixed-KV"
                )
            if expected_level is None:
                if not is_root:
                    raise APFSError(
                        f"container omap root {node_oid} is not marked root"
                    )
            else:
                if is_root:
                    raise APFSError(
                        f"container omap child {node_oid} is marked root"
                    )
                if level != expected_level:
                    raise APFSError(
                        f"container omap node {node_oid} level {level}, "
                        f"expected {expected_level}"
                    )
            if is_leaf != (level == 0):
                raise APFSError(
                    f"container omap node {node_oid} leaf/level mismatch "
                    f"(flags={flags:#x}, level={level})"
                )
            expected_type = OBJ_TYPE_BTREE if is_root else OBJ_TYPE_BTREE_NODE
            if obj_type != expected_type:
                raise APFSError(
                    f"container omap node {node_oid} type {obj_type:#x}, "
                    f"expected {expected_type:#x}"
                )

            table_off, table_len = struct.unpack_from("<HH", block, 0x28)
            free_off, _free_len = struct.unpack_from("<HH", block, 0x2C)
            toc = 56 + table_off
            key_area = toc + table_len
            free_area = key_area + free_off
            data_area = free_area + struct.unpack_from("<H", block, 0x2E)[0]
            if toc + nkeys * 4 > key_area or key_area > free_area > data_area:
                raise APFSError(
                    f"container omap node {node_oid} has invalid area layout"
                )
            value_area_len = (
                self.block_size
                - data_area
                - (BTREE_INFO_SIZE if is_root else 0)
            )
            if value_area_len < 0:
                raise APFSError(
                    f"container omap node {node_oid} data area exceeds block"
                )

            children = []
            for i in range(nkeys):
                key_rel, val_rel = struct.unpack_from("<HH", block, toc + i * 4)
                key_off = key_area + key_rel
                val_off = data_area + value_area_len - val_rel
                if (
                    key_off < key_area
                    or key_off + OMAP_KEY_SIZE > free_area
                    or val_off < data_area
                    or val_off >= data_area + value_area_len
                ):
                    raise APFSError(
                        f"container omap node {node_oid} record {i} is out of bounds"
                    )
                key_oid, key_xid = struct.unpack_from("<QQ", block, key_off)
                if is_leaf:
                    if val_off + OMAP_LEAF_VAL_SIZE > data_area + value_area_len:
                        raise APFSError(
                            f"container omap node {node_oid} value {i} is truncated"
                        )
                    _val_flags, _val_size, paddr = struct.unpack_from(
                        "<IIQ", block, val_off
                    )
                    if key_oid in candidates and key_xid <= checkpoint_xid:
                        candidates[key_oid].append((key_xid, paddr))
                else:
                    if val_off + OMAP_INTERNAL_VAL_SIZE > data_area + value_area_len:
                        raise APFSError(
                            f"container omap node {node_oid} child {i} is truncated"
                        )
                    child_oid = struct.unpack_from("<Q", block, val_off)[0]
                    children.append(child_oid)

            for child_oid in children:
                walk(child_oid, level - 1)

        walk(tree_root, None)
        result = {}
        for oid in sorted(wanted_oids):
            if not candidates[oid]:
                raise APFSError(
                    f"container omap has no mapping for volume oid {oid} "
                    f"at or before xid {checkpoint_xid}"
                )
            result[oid] = max(candidates[oid])[1]
        return result

    def volumes(self) -> list[Volume]:
        _superblock_index, container_xid, checkpoint = self.latest_checkpoint()
        checkpoint_desc_index = struct.unpack_from("<I", checkpoint, 0x88)[0]
        mappings = self.checkpoint_mappings(checkpoint_desc_index, checkpoint)
        max_volumes = struct.unpack_from("<I", checkpoint, 0xB4)[0]
        max_volumes = min(max_volumes, 100)
        fs_oids = struct.unpack_from(f"<{max_volumes}Q", checkpoint, 0xB8)
        present_oids = {oid for oid in fs_oids if oid}
        volume_paddrs = self.container_omap_lookup(
            checkpoint, container_xid, present_oids
        )

        result = []
        for fs_index, oid in enumerate(fs_oids):
            if not oid:
                continue
            paddr = volume_paddrs[oid]
            block = self.read_block(paddr)
            verify_object(block, f"volume superblock at block {paddr}")
            obj_oid, xid, _, _ = object_header(block)
            if obj_oid != oid:
                raise APFSError(
                    f"volume at block {paddr} has oid {obj_oid}, expected {oid}"
                )
            magic = struct.unpack_from("<I", block, 0x20)[0]
            if magic != APSB_MAGIC:
                raise APFSError(
                    f"volume at block {paddr} has magic {magic:#x}, expected APSB"
                )
            raw_name = block[0x2C0:0x3C0].split(b"\0", 1)[0]
            name = raw_name.decode("utf-8", "replace")
            role = struct.unpack_from("<H", block, 0x3C4)[0]
            clone_epoch, clone_xid = struct.unpack_from("<QQ", block, 0x3D8)
            result.append(
                Volume(
                    fs_index=fs_index,
                    oid=oid,
                    paddr=paddr,
                    name=name,
                    role=role,
                    xid=xid,
                    clone_epoch=clone_epoch,
                    clone_xid=clone_xid,
                    block=block,
                )
            )
        return result


def repair_volume(
    container: APFSContainer, volume: Volume, backup_root: Path
) -> Path:
    if volume.clone_xid == volume.xid:
        raise APFSError("volume is already consistent")
    if volume.clone_xid > volume.xid:
        raise APFSError(
            f"refusing to move cloneinfo_xid backwards ({volume.clone_xid} > {volume.xid})"
        )

    patched = bytearray(volume.block)
    struct.pack_into("<Q", patched, 0x3E0, volume.xid)
    checksum = fletcher64(patched[8:])
    struct.pack_into("<Q", patched, 0, checksum)
    verify_object(patched, "patched volume superblock")

    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    backup_dir = backup_root / stamp
    backup_dir.mkdir(parents=True, exist_ok=True)
    backup_path = backup_dir / f"p{volume.fs_index}-data-vsb-block{volume.paddr}.bin"
    with open(backup_path, "xb") as backup:
        backup.write(volume.block)
        backup.flush()
        os.fsync(backup.fileno())

    written = os.pwrite(container.fd, patched, volume.paddr * container.block_size)
    if written != container.block_size:
        raise APFSError(
            f"short write at block {volume.paddr}: {written}/{container.block_size}"
        )
    os.fsync(container.fd)

    check = container.read_block(volume.paddr)
    verify_object(check, f"re-read block {volume.paddr}")
    new_clone_xid = struct.unpack_from("<Q", check, 0x3E0)[0]
    if new_clone_xid != volume.xid:
        raise APFSError(
            f"write verification failed: cloneinfo_xid={new_clone_xid}, expected {volume.xid}"
        )
    return backup_path


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Check or repair APFS Data volume cloneinfo_xid"
    )
    parser.add_argument("device", type=Path, help="APFS container block device")
    parser.add_argument(
        "--repair",
        action="store_true",
        help="write corrected 4 KiB volume superblock(s)",
    )
    parser.add_argument(
        "--all",
        action="store_true",
        help="consider every unsealed non-system volume, not only role=Data",
    )
    parser.add_argument(
        "--backup-root",
        type=Path,
        default=DEFAULT_BACKUP_ROOT,
        help=f"backup directory (default: {DEFAULT_BACKUP_ROOT})",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    flags = os.O_RDONLY
    if args.repair:
        flags = os.O_RDWR
    try:
        fd = os.open(args.device, flags)
    except OSError as exc:
        print(f"cannot open {args.device}: {exc}", file=sys.stderr)
        return 2

    try:
        container = APFSContainer(fd)
        volumes = container.volumes()
        if not volumes:
            raise APFSError("checkpoint exposes no volumes")

        targets = []
        for volume in volumes:
            is_data = volume.role == VOL_ROLE_DATA or volume.name == "Data"
            if args.all or is_data:
                targets.append(volume)

        print(
            f"APFS block_size={container.block_size} "
            f"checkpoint_desc_base={container.desc_base} "
            f"desc_blocks={container.desc_blocks}"
        )
        for volume in volumes:
            status = "OK" if volume.clone_xid == volume.xid else "MISMATCH"
            selected = "target" if volume in targets else "ignored"
            print(
                f"fs[{volume.fs_index}] name={volume.name!r} role={volume.role:#x} "
                f"oid={volume.oid} paddr={volume.paddr} "
                f"xid={volume.xid} cloneinfo_id_epoch={volume.clone_epoch} "
                f"cloneinfo_xid={volume.clone_xid} [{status}, {selected}]"
            )

        mismatches = [v for v in targets if v.clone_xid != v.xid]
        if not mismatches:
            print("CLONEINFO_OK")
            return 0
        if not args.repair:
            print(f"CLONEINFO_MISMATCH ({len(mismatches)} volume(s))", file=sys.stderr)
            return 1

        for volume in mismatches:
            backup = repair_volume(container, volume, args.backup_root)
            print(
                f"REPAIRED fs[{volume.fs_index}] block={volume.paddr} "
                f"cloneinfo_xid {volume.clone_xid}->{volume.xid} backup={backup}"
            )
        print("CLONEINFO_REPAIRED")
        return 0
    except (APFSError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    finally:
        os.close(fd)


if __name__ == "__main__":
    raise SystemExit(main())
