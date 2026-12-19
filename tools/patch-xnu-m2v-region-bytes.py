#!/usr/bin/env python3
"""Patch libxnu_m2v's region_bytes for two-plane RGB10A8 CPU copies.

Apple's MTLTextureLevelInfo reports two bytes per texel for raw pixel
formats 550 (RGB10A8_2P_XR10) and 551 (RGB10A8_2P_XR10_sRGB).  The
metal2vulkan runtime's HostLayout instead moves plane 0's four-byte color
word once per texel.  region_bytes() used the two-byte allocator value,
so WindowServer's 2880x1615 getBytes() buffer was 5,760 bytes short and
every syncToIOSurface failed with CopyProblem::BufferRange.

This is a guarded binary patch for the pinned libxnu_m2v.dylib shipped in
deps/gpu/XnuCpuMetal.bundle.  It:

* verifies the original instruction sequence and bundle dylib SHA-256;
* patches both the arm64 and arm64e slices in their Mach-O __text section;
* places the short shared helper in verified zero padding between symbols;
* recomputes the existing CodeDirectory page hashes in place;
* verifies every page hash and prints the per-slice CDHashes for trustcache.

Usage:
  tools/patch-xnu-m2v-region-bytes.py \
    --bundle build/xnucpu-metal-linux/XnuCpuMetal.bundle \
    --output build/xnucpu-metal-linux-m2vfix/XnuCpuMetal.bundle
"""
import argparse
import hashlib
import shutil
import struct
from pathlib import Path


SOURCE_DYLIB_SHA256 = "72491a3f7d0d058e1e7f9d33f88593a72e6cdcc7cd514730ad0b78231eda71cd"
EXPECTED_SEQUENCE = (
    0xF94013E8,  # ldr  x8, [sp, #0x20]    ; blocks_down
    0xF94027EA,  # ldr  x10, [sp, #0x48]   ; bytes_per_block
    0xF100051F,  # cmp  x8, #1
    0x9A9F8508,  # csinc x8, x8, xzr, hi
    0x9B097D49,  # mul  x9, x10, x9
    0xF100029F,  # cmp  x20, #0
    0x9A94012A,  # csel x10, x9, x20, eq
)

FAT_MAGIC = 0xCAFEBABE
FAT_MAGIC_64 = 0xCAFEBABF
MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2
LC_CODE_SIGNATURE = 0x1D
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CS_HASHTYPE_SHA256 = 2
CPU_TYPE_ARM64 = 0x0100000C

SUB_X11_X23_550 = 0xD1089AEB
CMP_X11_1 = 0xF100057F
NOP = 0xD503201F
COND_LS = 9


def align_down(value: int, alignment: int) -> int:
    return value & ~(alignment - 1)


def enc_b(pc: int, target: int) -> int:
    delta = target - pc
    if delta % 4:
        raise ValueError(f"unaligned branch {pc:#x} -> {target:#x}")
    imm = delta >> 2
    if not -(1 << 25) <= imm < (1 << 25):
        raise ValueError(f"b out of range {pc:#x} -> {target:#x}")
    return 0x14000000 | (imm & 0x03FFFFFF)


def enc_bcond(pc: int, target: int, cond: int) -> int:
    delta = target - pc
    if delta % 4:
        raise ValueError(f"unaligned conditional branch {pc:#x} -> {target:#x}")
    imm = delta >> 2
    if not -(1 << 18) <= imm < (1 << 18):
        raise ValueError(f"b.cond out of range {pc:#x} -> {target:#x}")
    return 0x54000000 | ((imm & 0x7FFFF) << 5) | cond


def parse_thin(data: bytes | bytearray):
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != MH_MAGIC_64:
        raise ValueError(f"expected thin 64-bit Mach-O, got {magic:#x}")
    ncmds = struct.unpack_from("<I", data, 16)[0]
    off = 32
    text = None
    symtab = None
    signature = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmdsize < 8:
            raise ValueError(f"invalid load command size at {off:#x}")
        if cmd == LC_SEGMENT_64:
            segname = data[off + 8:off + 24].split(b"\0", 1)[0].decode()
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            sec = off + 72
            if segname == "__TEXT":
                for _ in range(nsects):
                    sectname = data[sec:sec + 16].split(b"\0", 1)[0].decode()
                    addr, size = struct.unpack_from("<QQ", data, sec + 32)
                    fileoff = struct.unpack_from("<I", data, sec + 48)[0]
                    if sectname == "__text":
                        text = (addr, size, fileoff)
                    sec += 80
        elif cmd == LC_SYMTAB:
            symtab = struct.unpack_from("<IIII", data, off + 8)
        elif cmd == LC_CODE_SIGNATURE:
            signature = struct.unpack_from("<II", data, off + 8)
        off += cmdsize
    if text is None:
        raise ValueError("no __TEXT,__text section")
    if symtab is None:
        raise ValueError("no LC_SYMTAB")
    if signature is None:
        raise ValueError("no LC_CODE_SIGNATURE")
    return text, symtab, signature


def symbols(data: bytes | bytearray, symtab) -> list[tuple[int, str]]:
    symoff, nsyms, stroff, strsize = symtab
    result = []
    for i in range(nsyms):
        n_strx, n_type, n_sect, _n_desc, n_value = struct.unpack_from(
            "<IBBHQ", data, symoff + i * 16
        )
        if n_strx >= strsize:
            continue
        end = data.find(b"\0", stroff + n_strx, stroff + strsize)
        if end < 0:
            continue
        name = data[stroff + n_strx:end].decode(errors="replace")
        if (n_type & 0x0E) == 0x0E:
            result.append((n_value, name))
    result.sort()
    return result


def text_offset(text, vmaddr: int, size: int = 4) -> int:
    text_addr, text_size, text_fileoff = text
    if not text_addr <= vmaddr or vmaddr + size > text_addr + text_size:
        raise ValueError(f"{vmaddr:#x} is outside __TEXT,__text")
    if (vmaddr - text_addr) % 4:
        raise ValueError(f"unaligned text address {vmaddr:#x}")
    return text_fileoff + (vmaddr - text_addr)


def find_region_bytes(data, text, syms) -> tuple[int, int]:
    candidates = [
        (addr, size)
        for addr, size in syms
        if size.endswith("7xnu_m2v12region_bytes")
    ]
    if len(candidates) != 1:
        raise ValueError(f"expected one xnu_m2v region_bytes symbol, got {candidates}")
    region_addr = candidates[0][0]
    all_addrs = sorted({addr for addr, _ in syms})
    next_addr = next((addr for addr in all_addrs if addr > region_addr), region_addr + 0x200)
    region_end = next_addr
    matches = []
    for pc in range(region_addr, region_end - 28 + 1, 4):
        off = text_offset(text, pc, 28)
        seq = struct.unpack_from("<7I", data, off)
        if seq == EXPECTED_SEQUENCE:
            matches.append(pc)
    if len(matches) != 1:
        raise ValueError(f"expected one region_bytes layout sequence, got {matches}")
    return region_addr, matches[0]


def find_code_cave(data, text, syms, replace_addr: int, branch_pc: int, needed: int) -> int:
    addrs = sorted({addr for addr, _ in syms})
    try:
        index = addrs.index(replace_addr)
    except ValueError as exc:
        raise ValueError(f"replace-region symbol absent at {replace_addr:#x}") from exc
    for offset, start in enumerate(addrs[index:]):
        if start >= replace_addr + 0x100000:
            break
        next_index = index + offset + 1
        next_addr = addrs[next_index] if next_index < len(addrs) else None
        if next_addr is None or next_addr - start < needed:
            continue
        # Only use trailing zero padding between two symbols.  This rules
        # out zero constants or data inside an executable function.
        end_off = text_offset(text, next_addr, 0)
        start_off = text_offset(text, start, 0)
        cursor = end_off
        while cursor >= start_off + needed and data[cursor - 4:cursor] == b"\0\0\0\0":
            cursor -= 4
        zero_start = cursor
        zero_len = end_off - zero_start
        if zero_len < needed:
            continue
        cave = next_addr - align_down(zero_len, 4)
        if not -(1 << 18) <= ((cave - branch_pc) >> 2) < (1 << 18):
            continue
        return cave
    raise ValueError(f"no verified code cave within b.cond range of {branch_pc:#x}")


def rehash_code_directory(data: bytearray, signature) -> bytes:
    sig_off, sig_len = signature
    blob = memoryview(data)[sig_off:sig_off + sig_len]
    magic, blob_len, count = struct.unpack_from(">III", blob, 0)
    if magic != CSMAGIC_EMBEDDED_SIGNATURE or blob_len > sig_len:
        raise ValueError("invalid embedded-signature superblob")
    cd_off = None
    for i in range(count):
        kind, start = struct.unpack_from(">II", blob, 12 + 8 * i)
        if kind == 0 and struct.unpack_from(">I", blob, start)[0] == CSMAGIC_CODEDIRECTORY:
            cd_off = start
            break
    if cd_off is None:
        raise ValueError("no CodeDirectory in embedded signature")
    vals = struct.unpack_from(">9I4B", blob, cd_off)
    cd_magic, cd_len, hash_off, n_code = vals[0], vals[1], vals[4], vals[7]
    code_limit, hash_size, hash_type, page_log2 = vals[8], vals[9], vals[10], vals[12]
    if cd_magic != CSMAGIC_CODEDIRECTORY or hash_type != CS_HASHTYPE_SHA256 or hash_size != 32:
        raise ValueError("expected SHA-256 CodeDirectory")
    page = 1 << page_log2
    if code_limit > sig_off:
        raise ValueError(f"codeLimit {code_limit:#x} extends into signature at {sig_off:#x}")
    for i in range(n_code):
        start = i * page
        end = min(start + page, code_limit)
        digest = hashlib.sha256(data[start:end]).digest()
        blob[cd_off + hash_off + i * hash_size:cd_off + hash_off + (i + 1) * hash_size] = digest
    cd = bytes(blob[cd_off:cd_off + cd_len])
    return hashlib.sha256(cd).digest()[:20]


def verify_code_directory(data: bytearray, signature) -> str:
    sig_off, sig_len = signature
    blob = memoryview(data)[sig_off:sig_off + sig_len]
    count = struct.unpack_from(">I", blob, 8)[0]
    for i in range(count):
        kind, start = struct.unpack_from(">II", blob, 12 + 8 * i)
        if kind == 0 and struct.unpack_from(">I", blob, start)[0] == CSMAGIC_CODEDIRECTORY:
            cd_len = struct.unpack_from(">I", blob, start + 4)[0]
            cd = bytes(blob[start:start + cd_len])
            vals = struct.unpack_from(">9I4B", cd, 0)
            hash_off, n_code = vals[4], vals[7]
            code_limit, hash_size, hash_type, page_log2 = vals[8], vals[9], vals[10], vals[12]
            if hash_type != CS_HASHTYPE_SHA256 or hash_size != 32:
                raise ValueError("unsupported CodeDirectory")
            page = 1 << page_log2
            for slot in range(n_code):
                start_off = slot * page
                end_off = min(start_off + page, code_limit)
                want = hashlib.sha256(data[start_off:end_off]).digest()
                got = cd[hash_off + slot * hash_size:hash_off + (slot + 1) * hash_size]
                if got != want:
                    raise ValueError(f"CodeDirectory page {slot} mismatch")
            return hashlib.sha256(cd).digest()[:20].hex()
    raise ValueError("no CodeDirectory")


def patch_slice(slice_data: bytes, arch: str) -> tuple[bytes, str, dict]:
    data = bytearray(slice_data)
    text, symtab, signature = parse_thin(data)
    syms = symbols(data, symtab)
    region_addr, seq_addr = find_region_bytes(data, text, syms)
    replace_candidates = [
        addr for addr, name in syms if name == "_xm2v_texture_replace_region"
    ]
    if len(replace_candidates) != 1:
        raise ValueError(f"missing _xm2v_texture_replace_region in {arch}")
    branch_pc = seq_addr + 8
    cave = find_code_cave(data, text, syms, replace_candidates[0], branch_pc, 40)
    common = seq_addr + 0x1C

    # Replace the normal-layout block with a tiny dispatch:
    #   fmt 550/551 -> cave+8 (mov x10, #4), else cave+0 (load bpb)
    # Both paths rejoin at the original pitch/image arithmetic.
    patched_seq = (
        SUB_X11_X23_550,
        CMP_X11_1,
        enc_bcond(branch_pc, cave + 8, COND_LS),
        enc_b(seq_addr + 12, cave),
        NOP,
        NOP,
        NOP,
    )
    seq_off = text_offset(text, seq_addr, 28)
    struct.pack_into("<7I", data, seq_off, *patched_seq)

    cave_words = (
        0xF94027EA,                    # +0x00 normal: ldr x10, [sp, #0x48]
        enc_b(cave + 4, cave + 0x0C),  # +0x04 b compute
        0xD280008A,                    # +0x08 special: mov x10, #4
        0xF94013E8,                    # +0x0c compute: ldr x8, [sp, #0x20]
        0xF100051F,                    # +0x10 cmp x8, #1
        0x9A9F8508,                    # +0x14 csinc x8, x8, xzr, hi
        0x9B097D49,                    # +0x18 mul x9, x10, x9
        0xF100029F,                    # +0x1c cmp x20, #0
        0x9A94012A,                    # +0x20 csel x10, x9, x20, eq
        enc_b(cave + 0x24, common),    # +0x24 b pitch/image tail
    )
    cave_off = text_offset(text, cave, len(cave_words) * 4)
    if data[cave_off:cave_off + len(cave_words) * 4] != bytes(len(cave_words) * 4):
        raise ValueError(f"code cave at {cave:#x} is not empty")
    struct.pack_into(f"<{len(cave_words)}I", data, cave_off, *cave_words)

    cdhash = rehash_code_directory(data, signature).hex()
    verified = verify_code_directory(data, signature)
    if cdhash != verified:
        raise ValueError(f"CDHash verification failed: {cdhash} != {verified}")
    return bytes(data), cdhash, {
        "region_bytes": region_addr,
        "layout_sequence": seq_addr,
        "cave": cave,
        "common": common,
        "cdhash": cdhash,
    }


def patch_universal(raw: bytes) -> tuple[bytes, list[tuple[str, str, dict]]]:
    if len(raw) < 8:
        raise ValueError("short Mach-O")
    magic = struct.unpack_from(">I", raw, 0)[0]
    data = bytearray(raw)
    results = []
    if magic in (FAT_MAGIC, FAT_MAGIC_64):
        count = struct.unpack_from(">I", raw, 4)[0]
        if magic == FAT_MAGIC:
            entry_fmt, stride = ">IIIII", 20
        else:
            entry_fmt, stride = ">IIQQII", 32
        for i in range(count):
            fields = struct.unpack_from(entry_fmt, raw, 8 + i * stride)
            cputype, cpusubtype, off, size = fields[0], fields[1], fields[2], fields[3]
            if cputype != CPU_TYPE_ARM64:
                continue
            arch = "arm64e" if (cpusubtype & 0x00FFFFFF) == 2 else "arm64"
            patched, cdhash, info = patch_slice(raw[off:off + size], arch)
            if len(patched) != size:
                raise ValueError("slice size changed")
            data[off:off + size] = patched
            results.append((arch, cdhash, info))
    else:
        patched, cdhash, info = patch_slice(raw, "thin")
        data[:] = patched
        results.append(("thin", cdhash, info))
    if not results:
        raise ValueError("no arm64 slices found")
    return bytes(data), results


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bundle", required=True, type=Path)
    ap.add_argument("--output", required=True, type=Path)
    args = ap.parse_args()

    source_lib = args.bundle / "Contents/Frameworks/libxnu_m2v.dylib"
    if not source_lib.is_file():
        raise SystemExit(f"missing {source_lib}")
    raw = source_lib.read_bytes()
    digest = hashlib.sha256(raw).hexdigest()
    if digest != SOURCE_DYLIB_SHA256:
        raise SystemExit(
            f"unexpected source libxnu_m2v.dylib SHA-256: {digest}\n"
            f"this guarded patch targets {SOURCE_DYLIB_SHA256}"
        )

    if args.output.exists():
        shutil.rmtree(args.output)
    shutil.copytree(args.bundle, args.output, symlinks=True)
    patched_raw, results = patch_universal(raw)
    dest = args.output / "Contents/Frameworks/libxnu_m2v.dylib"
    dest.write_bytes(patched_raw)
    dest.chmod(0o755)

    print(f"source SHA-256: {digest}")
    print(f"patched SHA-256: {hashlib.sha256(patched_raw).hexdigest()}")
    for arch, cdhash, info in results:
        print(
            f"{arch}: region_bytes={info['region_bytes']:#x} "
            f"seq={info['layout_sequence']:#x} cave={info['cave']:#x} "
            f"common={info['common']:#x} cdhash={cdhash}"
        )
    print(f"output bundle: {args.output}")


if __name__ == "__main__":
    main()
