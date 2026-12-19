#!/usr/bin/env python3
"""Replace ld64.lld's linker-only ad-hoc signature on a thin Mach-O.

AMFI on this target rejects a bare executable whose embedded signature has
only a CodeDirectory.  A standalone macOS ad-hoc signature instead needs an
empty Requirements blob and an empty CMS wrapper.  This tool rewrites the
signature in place and verifies every CodeDirectory page hash on Linux.

The input must be one arm64/arm64e Mach-O with an existing LC_CODE_SIGNATURE
produced by ld64.lld.  No Apple host or `codesign` command is required.
"""

from __future__ import annotations

import argparse
import hashlib
import struct
from pathlib import Path


MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_CODE_SIGNATURE = 0x1D
CS_ADHOC = 0x2
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CSMAGIC_REQUIREMENT = 0xFADE0C01
CSMAGIC_BLOBWRAPPER = 0xFADE0B01


def linkedit_and_signature(data: bytes):
    if len(data) < 32:
        raise RuntimeError("file is too short to be a Mach-O")
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != MH_MAGIC_64:
        raise RuntimeError(f"expected a thin little-endian 64-bit Mach-O, magic={magic:#x}")
    cputype = struct.unpack_from("<I", data, 4)[0]
    if cputype != 0x0100000C:
        raise RuntimeError(f"expected ARM64 Mach-O, cputype={cputype:#x}")

    ncmds = struct.unpack_from("<I", data, 16)[0]
    offset = 32
    signature = None
    signature_cmd = None
    linkedit = None
    linkedit_cmd = None
    for _ in range(ncmds):
        if offset + 8 > len(data):
            raise RuntimeError("truncated load-command table")
        command, size = struct.unpack_from("<II", data, offset)
        if size < 8 or offset + size > len(data):
            raise RuntimeError(f"invalid load command at {offset:#x}")
        if command == LC_SEGMENT_64:
            name = data[offset + 8 : offset + 24].split(b"\0", 1)[0]
            if name == b"__LINKEDIT":
                link_vmsize, link_off, link_size = struct.unpack_from(
                    "<QQQ", data, offset + 32
                )
                linkedit = (link_off, link_size, link_vmsize)
                linkedit_cmd = offset
        elif command == LC_CODE_SIGNATURE:
            signature = struct.unpack_from("<II", data, offset + 8)
            signature_cmd = offset
        offset += size

    if signature is None or signature_cmd is None:
        raise RuntimeError("no LC_CODE_SIGNATURE; link with ld64.lld first")
    if linkedit is None or linkedit_cmd is None:
        raise RuntimeError("no __LINKEDIT segment")
    return signature, signature_cmd, linkedit, linkedit_cmd


def extract_old_code_directory(data: bytes, sig_offset: int, sig_size: int) -> bytes:
    if sig_offset + sig_size != len(data):
        raise RuntimeError(
            "signature is not the final Mach-O region; strip or re-link before signing"
        )
    blob = data[sig_offset : sig_offset + sig_size]
    if len(blob) < 12:
        raise RuntimeError("truncated embedded-signature superblob")
    magic, _length, count = struct.unpack_from(">III", blob, 0)
    if magic != CSMAGIC_EMBEDDED_SIGNATURE:
        raise RuntimeError(f"unexpected signature superblob magic {magic:#x}")
    for index in range(count):
        kind, start = struct.unpack_from(">II", blob, 12 + index * 8)
        if kind != 0:
            continue
        cd_magic, cd_length = struct.unpack_from(">II", blob, start)
        if cd_magic != CSMAGIC_CODEDIRECTORY:
            raise RuntimeError("slot 0 is not a CodeDirectory")
        return blob[start : start + cd_length]
    raise RuntimeError("embedded signature has no CodeDirectory")


def rewrite_signature(path: Path, identifier: str) -> str:
    data = bytearray(path.read_bytes())
    (sig_offset, sig_size), sig_cmd, (link_off, link_size, link_vmsize), link_cmd = (
        linkedit_and_signature(bytes(data))
    )
    if link_vmsize < link_size or link_vmsize > link_size + 0x100000:
        raise RuntimeError(
            f"suspicious __LINKEDIT vmsize={link_vmsize:#x} "
            f"for filesize={link_size:#x}"
        )
    if link_off + link_size != len(data):
        raise RuntimeError(
            f"__LINKEDIT ends at {link_off + link_size:#x}, file is {len(data):#x}"
        )
    old_cd = extract_old_code_directory(bytes(data), sig_offset, sig_size)
    (
        _magic,
        _length,
        _version,
        _flags,
        _old_hash_offset,
        ident_offset,
        _n_special,
        n_code,
        code_limit,
        hash_size,
        hash_type,
        _platform,
        page_log2,
    ) = struct.unpack_from(">9I4B", old_cd, 0)
    if hash_size != 32 or hash_type != 2:
        raise RuntimeError("expected a SHA-256 CodeDirectory")
    if code_limit > sig_offset:
        raise RuntimeError(
            f"CodeDirectory covers past the signature ({code_limit:#x} > {sig_offset:#x})"
        )
    page = 1 << page_log2
    if page < 4096 or n_code != (code_limit + page - 1) // page:
        raise RuntimeError("CodeDirectory page geometry is inconsistent")

    header = bytearray(old_cd[:ident_offset])
    ident = identifier.encode("utf-8") + b"\0"
    requirements = struct.pack(">III", CSMAGIC_REQUIREMENT, 12, 0)
    cms_wrapper = struct.pack(">II", CSMAGIC_BLOBWRAPPER, 8)

    # Standalone ad-hoc code has no bundled Info.plist or CodeResources slots.
    hash_offset = ident_offset + len(ident)
    new_length = hash_offset + n_code * hash_size
    blob_index_size = 12 + 3 * 8
    blob_len = blob_index_size + new_length + len(requirements) + len(cms_wrapper)
    new_sig_size = (blob_len + 15) & ~15
    new_file_size = sig_offset + new_sig_size
    new_link_size = new_file_size - link_off
    new_link_vmsize = max(link_vmsize, (new_link_size + 0x3FFF) & ~0x3FFF)
    if new_link_size < 0:
        raise RuntimeError("signature starts before __LINKEDIT")

    # The LC_CODE_SIGNATURE size and __LINKEDIT bounds are part of page zero.
    struct.pack_into("<I", data, sig_cmd + 12, new_sig_size)
    struct.pack_into("<Q", data, link_cmd + 32, new_link_vmsize)
    struct.pack_into("<Q", data, link_cmd + 48, new_link_size)

    code_hashes = bytearray()
    for index in range(n_code):
        begin = index * page
        end = min(begin + page, code_limit)
        code_hashes += hashlib.sha256(bytes(data[begin:end])).digest()

    struct.pack_into(">I", header, 4, new_length)
    struct.pack_into(">I", header, 12, CS_ADHOC)
    struct.pack_into(">I", header, 16, hash_offset)
    struct.pack_into(">I", header, 20, ident_offset)
    struct.pack_into(">I", header, 24, 0)
    new_cd = bytes(header) + ident + bytes(code_hashes)
    if len(new_cd) != new_length:
        raise RuntimeError("internal CodeDirectory length mismatch")

    cd_offset = blob_index_size
    requirements_offset = cd_offset + len(new_cd)
    cms_offset = requirements_offset + len(requirements)
    blob = (
        struct.pack(">III", CSMAGIC_EMBEDDED_SIGNATURE, blob_len, 3)
        + struct.pack(">II", 0, cd_offset)
        + struct.pack(">II", 2, requirements_offset)
        + struct.pack(">II", 0x10000, cms_offset)
        + new_cd
        + requirements
        + cms_wrapper
        + b"\0" * (new_sig_size - blob_len)
    )
    if len(blob) != new_sig_size:
        raise RuntimeError("internal embedded-signature length mismatch")
    data[sig_offset:] = blob
    path.write_bytes(data)
    return hashlib.sha256(new_cd).digest()[:20].hex()


def verify_signature(path: Path) -> str:
    data = path.read_bytes()
    (sig_offset, sig_size), _sig_cmd, (link_off, link_size, link_vmsize), _link_cmd = (
        linkedit_and_signature(data)
    )
    if sig_offset + sig_size != len(data):
        raise RuntimeError("signature is not the final file region")
    if sig_offset + sig_size > link_off + link_size:
        raise RuntimeError("signature extends beyond __LINKEDIT")
    if link_vmsize < link_size:
        raise RuntimeError("__LINKEDIT vmsize is smaller than filesize")
    if link_vmsize > link_size + 0x100000:
        raise RuntimeError(
            f"implausible __LINKEDIT vmsize {link_vmsize:#x} "
            f"for filesize {link_size:#x}"
        )
    if link_off + link_size != len(data):
        raise RuntimeError("__LINKEDIT filesize does not cover the complete Mach-O")
    blob = data[sig_offset : sig_offset + sig_size]
    magic, blob_len, count = struct.unpack_from(">III", blob, 0)
    if magic != CSMAGIC_EMBEDDED_SIGNATURE or count != 3:
        raise RuntimeError("unexpected signature superblob")
    offsets = {
        kind: start
        for kind, start in (
            struct.unpack_from(">II", blob, 12 + index * 8)
            for index in range(count)
        )
    }
    if set(offsets) != {0, 2, 0x10000}:
        raise RuntimeError("signature is missing CodeDirectory, Requirements or CMS")
    cd = blob[offsets[0] : offsets[2]]
    requirements = blob[offsets[2] : offsets[0x10000]]
    cms = blob[offsets[0x10000] : blob_len]
    (
        cd_magic,
        cd_length,
        _version,
        flags,
        hash_offset,
        _ident_offset,
        n_special,
        n_code,
        code_limit,
        hash_size,
        hash_type,
        _platform,
        page_log2,
    ) = struct.unpack_from(">9I4B", cd, 0)
    if cd_magic != CSMAGIC_CODEDIRECTORY or cd_length != len(cd):
        raise RuntimeError("invalid CodeDirectory")
    if flags != CS_ADHOC or n_special != 0 or hash_size != 32 or hash_type != 2:
        raise RuntimeError(
            f"unexpected CodeDirectory properties flags={flags:#x} "
            f"nSpecial={n_special} hash={hash_size}/{hash_type}"
        )
    if code_limit != sig_offset:
        raise RuntimeError("CodeDirectory does not cover the expected code extent")
    if requirements != struct.pack(">III", CSMAGIC_REQUIREMENT, 12, 0):
        raise RuntimeError("invalid empty Requirements blob")
    if cms != struct.pack(">II", CSMAGIC_BLOBWRAPPER, 8):
        raise RuntimeError("invalid empty CMS wrapper")
    page = 1 << page_log2
    if n_code != (code_limit + page - 1) // page:
        raise RuntimeError("CodeDirectory page count mismatch")
    for index in range(n_code):
        begin = index * page
        end = min(begin + page, code_limit)
        expected = hashlib.sha256(data[begin:end]).digest()
        actual = cd[hash_offset + index * hash_size : hash_offset + (index + 1) * hash_size]
        if actual != expected:
            raise RuntimeError(f"CodeDirectory page hash mismatch at {index}")
    return hashlib.sha256(cd).digest()[:20].hex()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("macho", type=Path)
    parser.add_argument(
        "--identifier",
        default="org.x1e.standalone",
        help="CodeDirectory identifier (no bundle lookup is required)",
    )
    parser.add_argument("--verify-only", action="store_true")
    args = parser.parse_args()
    if not args.macho.is_file():
        raise SystemExit(f"missing Mach-O: {args.macho}")
    if args.verify_only:
        print(f"verified {args.macho} cdhash={verify_signature(args.macho)}")
    else:
        cdhash = rewrite_signature(args.macho, args.identifier)
        checked = verify_signature(args.macho)
        if checked != cdhash:
            raise SystemExit(
                f"signature verification mismatch: {checked} != {cdhash}"
            )
        print(f"signed {args.macho} identifier={args.identifier} cdhash={cdhash}")


if __name__ == "__main__":
    main()
