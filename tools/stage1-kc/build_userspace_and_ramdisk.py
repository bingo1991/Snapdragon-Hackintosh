#!/usr/bin/env python3
"""Build clean-room EL0 binaries (/sbin/launchd and /probe.bin), ad-hoc sign them with 4K-page
SHA-256 CodeDirectory, bundle their CDHashes + static macOS trustcache into kc-x1e.macho.trustcache,
and pack the N4KROOT RAMDisk image build/efi/ramdisk-x1e.img.
"""
import hashlib
import os
import platform
import struct
import subprocess
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DVM = Path(os.environ.get("DVM_DIR", str(
    ROOT.parent / "xnulinux-dvm"
    if (ROOT.parent / "xnulinux-dvm/out/k27").exists()
    else Path.home() / "Documents/Github/xnulinux-dvm"
)))
USERSPACE_DIR = Path(__file__).resolve().parent / "userspace"
WORK_DIR = ROOT / "build/xnu-x1e/userspace"
OUT_EFI = ROOT / "build/efi"

CLANG = Path(os.environ.get(
    "CLANG",
    "/usr/lib/llvm-21/bin/clang"
    if Path("/usr/lib/llvm-21/bin/clang").exists()
    else "/usr/bin/clang",
))
DARWIN_LD = (
    DVM / "toolchains/linux-aarch64/toolchain/bin/aarch64-apple-darwin-ld"
    if platform.machine() == "aarch64"
    else DVM / "toolchains/linux/toolchain/bin/aarch64-apple-darwin-ld"
)
MAC_TRUSTCACHE = Path("/lib/firmware/xnu/trustcache-mac.bin")

LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x02
LC_CODE_SIGNATURE = 0x1D
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CSSLOT_CODEDIRECTORY = 0
CS_ADHOC = 0x00000002
CS_HASHTYPE_SHA256 = 2
PAGE_SHIFT_4K = 12
PAGE_SIZE_4K = 1 << PAGE_SHIFT_4K


def align_up(val: int, align: int) -> int:
    return (val + align - 1) // align * align


def adhoc_sign_macho_4k(macho_path: Path, ident: str) -> bytes:
    """Attach or replace LC_CODE_SIGNATURE (SHA-256, 4 KiB pages, CS_ADHOC) on a thin 64-bit Mach-O
    and return its 20-byte truncated SHA-256 CDHash.
    """
    raw = bytearray(macho_path.read_bytes())
    magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from("<IIIIIIII", raw, 0)
    if magic != 0xFEEDFACF:
        raise ValueError(f"{macho_path}: expected MH_MAGIC_64, got {magic:#x}")

    # Parse load commands; locate __LINKEDIT (or last segment) and check if LC_CODE_SIGNATURE already exists
    off = 32
    linkedit_cmd_off = None
    cs_cmd_off = None
    last_seg_cmd_off = None
    text_seg = (0, 0)

    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", raw, off)
        if cmd == LC_SEGMENT_64:
            segname = raw[off + 8 : off + 24].split(b"\0", 1)[0].decode("ascii", errors="replace")
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<QQQQ", raw, off + 24)
            last_seg_cmd_off = off
            if segname == "__LINKEDIT":
                linkedit_cmd_off = off
            elif segname == "__TEXT":
                text_seg = (fileoff, filesize)
        elif cmd == LC_CODE_SIGNATURE:
            cs_cmd_off = off
        off += cmdsize

    # If ld64 static mode omitted __LINKEDIT, append a __LINKEDIT segment command + LC_CODE_SIGNATURE
    header_end = 32 + sizeofcmds
    first_sect_or_page = PAGE_SIZE_4K
    need_hdr_bytes = (0 if linkedit_cmd_off is not None else 72) + (0 if cs_cmd_off is not None else 16)
    if header_end + need_hdr_bytes > first_sect_or_page:
        raise ValueError(f"{macho_path}: not enough header padding for code signature commands")

    # Align end of Mach-O payload to 16 bytes before appending signature SuperBlob
    if cs_cmd_off is not None:
        sig_dataoff, _ = struct.unpack_from("<II", raw, cs_cmd_off + 8)
        code_limit = sig_dataoff
        raw = raw[:code_limit]
    else:
        code_limit = align_up(len(raw), 16)
        if len(raw) < code_limit:
            raw.extend(b"\0" * (code_limit - len(raw)))

    if linkedit_cmd_off is None:
        # Compute highest VM end across existing segments
        max_vm_end = 0
        scan = 32
        for _ in range(ncmds):
            c, csz = struct.unpack_from("<II", raw, scan)
            if c == LC_SEGMENT_64:
                vma, vmsz = struct.unpack_from("<QQ", raw, scan + 24)
                max_vm_end = max(max_vm_end, align_up(vma + vmsz, PAGE_SIZE_4K))
            scan += csz
        le_fileoff = align_up(code_limit, PAGE_SIZE_4K)
        if code_limit < le_fileoff:
            raw.extend(b"\0" * (le_fileoff - code_limit))
            code_limit = le_fileoff
        linkedit_cmd_off = 32 + sizeofcmds
        le_cmd = struct.pack(
            "<II16sQQQQiiII",
            LC_SEGMENT_64,
            72,
            b"__LINKEDIT\x00\x00\x00\x00\x00\x00",
            max_vm_end,
            PAGE_SIZE_4K,
            le_fileoff,
            0,
            1,  # VM_PROT_READ
            1,  # VM_PROT_READ
            0,
            0,
        )
        raw[linkedit_cmd_off : linkedit_cmd_off + 72] = le_cmd
        ncmds += 1
        sizeofcmds += 72

    if cs_cmd_off is None:
        cs_cmd_off = 32 + sizeofcmds
        raw[cs_cmd_off : cs_cmd_off + 16] = struct.pack("<IIII", LC_CODE_SIGNATURE, 16, code_limit, 0)
        ncmds += 1
        sizeofcmds += 16

    # Write updated header counts BEFORE hashing page 0!
    struct.pack_into("<II", raw, 16, ncmds, sizeofcmds)

    # Tentatively build CodeDirectory to know exact SuperBlob length so __LINKEDIT & LC_CODE_SIGNATURE match
    ident_bytes = ident.encode("ascii") + b"\0"
    n_code_slots = (code_limit + PAGE_SIZE_4K - 1) // PAGE_SIZE_4K
    cd_fixed_size = 88  # CodeDirectory v0x20400 (execSegBase/Limit/Flags included)
    ident_offset = cd_fixed_size
    hashes_offset = ident_offset + len(ident_bytes)
    cd_length = hashes_offset + n_code_slots * 32
    superblob_length = 12 + 8 + cd_length

    # Update __LINKEDIT vmsize/filesize and LC_CODE_SIGNATURE datasize BEFORE hashing page 0!
    le_vma, _, le_foff, _ = struct.unpack_from("<QQQQ", raw, linkedit_cmd_off + 24)
    new_le_filesz = (code_limit + superblob_length) - le_foff
    new_le_vmsz = align_up(new_le_filesz, PAGE_SIZE_4K)
    struct.pack_into("<QQQQ", raw, linkedit_cmd_off + 24, le_vma, new_le_vmsz, le_foff, new_le_filesz)
    struct.pack_into("<IIII", raw, cs_cmd_off, LC_CODE_SIGNATURE, 16, code_limit, superblob_length)

    # Now compute SHA-256 over each 4 KiB page up to code_limit
    hashes = bytearray()
    for page_idx in range(n_code_slots):
        start = page_idx * PAGE_SIZE_4K
        end = min(start + PAGE_SIZE_4K, code_limit)
        hashes.extend(hashlib.sha256(raw[start:end]).digest())

    exec_seg_base, exec_seg_limit = text_seg
    exec_seg_flags = 1  # CS_EXECSEG_MAIN_BINARY

    cd_header = struct.pack(
        ">9I4B4I4Q",
        CSMAGIC_CODEDIRECTORY,
        cd_length,
        0x20400,          # version: supports execSeg
        CS_ADHOC,         # flags
        hashes_offset,
        ident_offset,
        0,                # nSpecialSlots
        n_code_slots,
        code_limit,
        32,               # hashSize
        CS_HASHTYPE_SHA256,
        0,                # platform
        PAGE_SHIFT_4K,    # pageSize (log2 = 12 -> 4096 bytes)
        0,                # spare2
        0,                # scatterOffset
        0,                # teamOffset
        0,                # spare3
        0,                # codeLimit64
        exec_seg_base,
        exec_seg_limit,
        exec_seg_flags,
    )
    assert len(cd_header) == cd_fixed_size, f"unexpected cd_header size {len(cd_header)}"
    cd_blob = cd_header + ident_bytes + bytes(hashes)
    assert len(cd_blob) == cd_length

    superblob = struct.pack(">IIIII", CSMAGIC_EMBEDDED_SIGNATURE, superblob_length, 1, CSSLOT_CODEDIRECTORY, 20) + cd_blob
    assert len(superblob) == superblob_length

    final_macho = bytes(raw) + superblob
    macho_path.write_bytes(final_macho)
    macho_path.chmod(0o755)

    cdhash = hashlib.sha256(cd_blob).digest()[:20]
    return cdhash


def compile_and_link_el0(name: str, src_file: Path, ident: str) -> tuple[Path, bytes]:
    WORK_DIR.mkdir(parents=True, exist_ok=True)
    obj_path = WORK_DIR / f"{name}.o"
    bin_path = WORK_DIR / name

    subprocess.run(
        [
            str(CLANG),
            "-target", "arm64-apple-macos15.0",
            "-ffreestanding",
            "-fno-builtin",
            "-fno-stack-protector",
            "-fno-PIC",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-c", str(src_file),
            "-o", str(obj_path),
        ],
        check=True,
    )

    subprocess.run(
        [
            str(DARWIN_LD),
            "-arch", "arm64",
            "-static",
            "-e", "_start",
            "-segalign", "0x4000",
            # No -image_base: with -static it moved __PAGEZERO to 0x100000000..0x200000000, and XNU's
            # load_machfile requires an arm64 hard page zero over 0..4 GiB (mach_loader.c, LOAD_BADMACHO).
            # The default layout is __PAGEZERO 0..0x100000000, __TEXT at 0x100000000.
            "-o", str(bin_path),
            str(obj_path),
        ],
        check=True,
    )

    cdhash = adhoc_sign_macho_4k(bin_path, ident)
    print(f"Built & signed {name}: {bin_path.stat().st_size} bytes, CDHash={cdhash.hex()}")
    return bin_path, cdhash


def build_trustcache_bundle(extra_cdhashes: list[bytes], out_path: Path):
    """Build DarwinBoot .trustcache bundle containing our EL0 binaries' CDHashes module + macOS static module."""
    unique_sorted = sorted(set(extra_cdhashes))
    mod_uuid = uuid.uuid5(uuid.NAMESPACE_URL, "x1e-stage1-userspace:" + "".join(h.hex() for h in unique_sorted))
    # TrustCache v2 module: u32 version(2), 16B uuid, u32 count, count * (20B hash + u8 hash_type(2) + u8 flags(0) + u16 pad(0))
    x1e_mod = struct.pack("<I16sI", 2, mod_uuid.bytes, len(unique_sorted)) + b"".join(
        h + struct.pack("<BBH", CS_HASHTYPE_SHA256, 0, 0) for h in unique_sorted
    )

    modules = [x1e_mod]
    if MAC_TRUSTCACHE.is_file():
        mac_mod = MAC_TRUSTCACHE.read_bytes()
        ver, = struct.unpack_from("<I", mac_mod, 0)
        cnt, = struct.unpack_from("<I", mac_mod, 20)
        if ver != 2 or len(mac_mod) != 24 + cnt * 24:
            raise ValueError(f"{MAC_TRUSTCACHE}: unexpected trustcache format")
        modules.append(mac_mod)

    hdr_len = 4 + 4 * len(modules)
    offsets = []
    cur = hdr_len
    for m in modules:
        offsets.append(cur)
        cur += len(m)

    bundle = struct.pack(f"<{1 + len(modules)}I", len(modules), *offsets) + b"".join(modules)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(bundle)
    print(f"Built TrustCache bundle: {out_path} ({len(bundle)} bytes, {len(modules)} modules)")


def build_n4kroot_ramdisk(launchd_path: Path, probe_path: Path, out_path: Path):
    """Pack N4KROOT container expected by mockfs_mountroot (4 KiB aligned)."""
    launchd_bytes = launchd_path.read_bytes()
    probe_bytes = probe_path.read_bytes()

    launch_off = PAGE_SIZE_4K
    probe_off = launch_off + align_up(len(launchd_bytes), PAGE_SIZE_4K)
    total_size = probe_off + align_up(len(probe_bytes), PAGE_SIZE_4K)

    img = bytearray(total_size)
    # struct mockfs_test_header { char magic[8]; uint32_t version, count; uint64_t launch_offset, launch_size, test_offset, test_size; };
    struct.pack_into(
        "<8sIIQQQQ",
        img,
        0,
        b"N4KROOT\x00",
        1,
        2,
        launch_off,
        len(launchd_bytes),
        probe_off,
        len(probe_bytes),
    )
    img[launch_off : launch_off + len(launchd_bytes)] = launchd_bytes
    img[probe_off : probe_off + len(probe_bytes)] = probe_bytes

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(bytes(img))
    print(
        f"Built N4KROOT RAMDisk: {out_path} ({len(img)} bytes; "
        f"launchd={len(launchd_bytes)}B @{launch_off:#x}, probe={len(probe_bytes)}B @{probe_off:#x})"
    )


def main():
    launchd_bin, h1 = compile_and_link_el0("x1e_launchd", USERSPACE_DIR / "x1e_launchd.c", "com.x1e.launchd")
    probe_bin, h2 = compile_and_link_el0("x1e_probe", USERSPACE_DIR / "x1e_probe.c", "com.x1e.probe")
    build_trustcache_bundle([h1, h2], OUT_EFI / "kc-x1e.macho.trustcache")
    build_n4kroot_ramdisk(launchd_bin, probe_bin, OUT_EFI / "ramdisk-x1e.img")


if __name__ == "__main__":
    main()
