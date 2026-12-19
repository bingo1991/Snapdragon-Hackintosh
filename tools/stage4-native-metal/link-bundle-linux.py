#!/usr/bin/env python3
"""Link NativeAdrenoMetalV2.bundle on Linux for arm64e macOS.

LLVM 21's ld64.lld cannot resolve arm64e Objective-C metadata relocations, while
the bundled cctools ld can.  cctools ld cannot read SDK TAPI stubs, so this tool
builds link-only arm64e dylibs from the exact system symbols imported by the
bundle, links with cctools, applies the Rust PAC branch rewrite, and refreshes
the ad-hoc CodeDirectory hashes after that post-link code patch.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT.parent
NATIVE = PROJECT / "deps/native-metal"
LLVM_BIN = Path("/usr/lib/llvm-21/bin")
CLANG = LLVM_BIN / "clang"
LD64_LLD = LLVM_BIN / "ld64.lld"
LLVM_LIPO = LLVM_BIN / "llvm-lipo"
SDK = PROJECT / "xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk"
CCTOOLS_LD = (
    PROJECT
    / "xnulinux-dvm/toolchains/linux-aarch64/toolchain/bin/aarch64-apple-darwin-ld"
)
CPU_SUBTYPE_ARM64E = 0x80000002
CS_ADHOC = 0x2
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CSMAGIC_REQUIREMENT = 0xFADE0C01
CSMAGIC_BLOBWRAPPER = 0xFADE0B01

# Exact template emitted by `codesign --sign -` for a bundle with no sealed
# resource files.  macOS' GPU-bundle loader validates the bundle signature
# (including the Info.plist and CodeDirectory special slots) before it will
# instantiate MetalPluginClassName; a linker-only signature is not sufficient.
EMPTY_CODE_RESOURCES = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<key>files</key>
\t<dict/>
\t<key>files2</key>
\t<dict/>
\t<key>rules</key>
\t<dict>
\t\t<key>^Resources/</key>
\t\t<true/>
\t\t<key>^Resources/.*\\.lproj/</key>
\t\t<dict>
\t\t\t<key>optional</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>1000</real>
\t\t</dict>
\t\t<key>^Resources/.*\\.lproj/locversion.plist$</key>
\t\t<dict>
\t\t\t<key>omit</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>1100</real>
\t\t</dict>
\t\t<key>^Resources/Base\\.lproj/</key>
\t\t<dict>
\t\t\t<key>weight</key>
\t\t\t<real>1010</real>
\t\t</dict>
\t\t<key>^version.plist$</key>
\t\t<true/>
\t</dict>
\t<key>rules2</key>
\t<dict>
\t\t<key>.*\\.dSYM($|/)</key>
\t\t<dict>
\t\t\t<key>weight</key>
\t\t\t<real>11</real>
\t\t</dict>
\t\t<key>^(.*/)?\\.DS_Store$</key>
\t\t<dict>
\t\t\t<key>omit</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>2000</real>
\t\t</dict>
\t\t<key>^(Frameworks|SharedFrameworks|PlugIns|Plug-ins|XPCServices|Helpers|MacOS|Library/(Automator|Spotlight|LoginItems))/</key>
\t\t<dict>
\t\t\t<key>nested</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>10</real>
\t\t</dict>
\t\t<key>^.*</key>
\t\t<true/>
\t\t<key>^Info\\.plist$</key>
\t\t<dict>
\t\t\t<key>omit</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>20</real>
\t\t</dict>
\t\t<key>^PkgInfo$</key>
\t\t<dict>
\t\t\t<key>omit</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>20</real>
\t\t</dict>
\t\t<key>^Resources/</key>
\t\t<dict>
\t\t\t<key>weight</key>
\t\t\t<real>20</real>
\t\t</dict>
\t\t<key>^Resources/.*\\.lproj/</key>
\t\t<dict>
\t\t\t<key>optional</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>1000</real>
\t\t</dict>
\t\t<key>^Resources/.*\\.lproj/locversion.plist$</key>
\t\t<dict>
\t\t\t<key>omit</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>1100</real>
\t\t</dict>
\t\t<key>^Resources/Base\\.lproj/</key>
\t\t<dict>
\t\t\t<key>weight</key>
\t\t\t<real>1010</real>
\t\t</dict>
\t\t<key>^[^/]+$</key>
\t\t<dict>
\t\t\t<key>nested</key>
\t\t\t<true/>
\t\t\t<key>weight</key>
\t\t\t<real>10</real>
\t\t</dict>
\t\t<key>^embedded\\.provisionprofile$</key>
\t\t<dict>
\t\t\t<key>weight</key>
\t\t\t<real>20</real>
\t\t</dict>
\t\t<key>^version\\.plist$</key>
\t\t<dict>
\t\t\t<key>weight</key>
\t\t\t<real>20</real>
\t\t</dict>
\t</dict>
</dict>
</plist>
"""

MESA_LIBS = [
    "src/freedreno/ir3/libfreedreno_ir3.a",
    "src/freedreno/isa/libir3encode.a",
    "src/freedreno/isa/libir3decode.a",
    "src/compiler/isaspec/libisaspec.a",
    "src/freedreno/common/libfreedreno_common.a",
    "src/compiler/nir/libnir.a",
    "src/compiler/libcompiler.a",
    "src/util/libmesa_util.a",
    "src/c11/impl/libmesa_util_c11.a",
    "src/util/libmesa_util_simd.a",
    "src/util/blake3/libblake3.a",
]

# Priority order matters where a parent dylib reexports symbols from another.
LIBRARIES = [
    ("libSystem", "/usr/lib/libSystem.B.dylib", "usr/lib/libSystem.tbd"),
    ("libobjc", "/usr/lib/libobjc.A.dylib", "usr/lib/libobjc.tbd"),
    ("libc++", "/usr/lib/libc++.1.dylib", "usr/lib/libc++.tbd"),
    ("libz", "/usr/lib/libz.1.dylib", "usr/lib/libz.tbd"),
    (
        "CoreFoundation",
        "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
        "System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd",
    ),
    (
        "Foundation",
        "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation",
        "System/Library/Frameworks/Foundation.framework/Foundation.tbd",
    ),
    (
        "CoreGraphics",
        "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
        "System/Library/Frameworks/CoreGraphics.framework/CoreGraphics.tbd",
    ),
    (
        "CoreVideo",
        "/System/Library/Frameworks/CoreVideo.framework/Versions/A/CoreVideo",
        "System/Library/Frameworks/CoreVideo.framework/CoreVideo.tbd",
    ),
    (
        "IOSurface",
        "/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface",
        "System/Library/Frameworks/IOSurface.framework/IOSurface.tbd",
    ),
    (
        "IOKit",
        "/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit",
        "System/Library/Frameworks/IOKit.framework/IOKit.tbd",
    ),
    (
        "Metal",
        "/System/Library/Frameworks/Metal.framework/Versions/A/Metal",
        "System/Library/Frameworks/Metal.framework/Metal.tbd",
    ),
    (
        "IOGPU",
        "/System/Library/PrivateFrameworks/IOGPU.framework/Versions/A/IOGPU",
        "System/Library/PrivateFrameworks/IOGPU.framework/IOGPU.tbd",
    ),
    ("libc++abi", "/usr/lib/libc++abi.dylib", "usr/lib/libc++abi.tbd"),
]


def run(argv: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run([str(x) for x in argv], check=True, **kwargs)


def find_rust_llvm_nm() -> Path:
    candidates = sorted(
        (NATIVE / "tooling/rustup/toolchains").glob("*/lib/rustlib/*/bin/llvm-nm")
    )
    if not candidates:
        raise SystemExit(
            "missing Rust llvm-nm; install the rustup llvm-tools component"
        )
    return candidates[0]


def nm_symbols(nm: Path, path: Path, args: list[str]) -> set[str]:
    result = subprocess.run(
        [str(nm), *args, str(path)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    )
    symbols = set()
    for line in result.stdout.splitlines():
        text = line.strip()
        if not text or text.endswith(":") or "no symbols" in text:
            continue
        fields = text.split()
        if fields:
            symbols.add(fields[-1])
    return symbols


def patch_arm64e_subtype(path: Path) -> None:
    data = bytearray(path.read_bytes())
    if struct.unpack_from("<I", data, 0)[0] != 0xFEEDFACF:
        raise RuntimeError(f"{path}: not a thin 64-bit Mach-O")
    struct.pack_into("<I", data, 8, CPU_SUBTYPE_ARM64E)
    path.write_bytes(data)


def parse_tbd(path: Path) -> tuple[str, set[str]]:
    text = path.read_text(errors="replace")
    match = re.search(r"install-name:\s*'([^']+)'", text)
    if not match:
        raise RuntimeError(f"{path}: missing install-name")
    symbols = set(
        re.findall(r"(?<![A-Za-z0-9_$])(_[A-Za-z0-9_.$]+)(?![A-Za-z0-9_$])", text)
    )
    # TAPI stores ObjC exception type descriptors outside `symbols`.
    # LLVM ld translates `objc-eh-types: [ NSException ]` into
    # `_OBJC_EHTYPE_$_NSException`; mirror that for cctools link stubs.
    for group in re.findall(r"objc-eh-types:\s*\[([^\]]*)\]", text, re.S):
        for class_name in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", group):
            symbols.add(f"_OBJC_EHTYPE_$_{class_name}")
    return match.group(1), symbols


def build_stub(
    work: Path,
    index: int,
    install_name: str,
    symbols: list[str],
) -> Path:
    asm = work / f"stub{index}.s"
    obj = work / f"stub{index}.o"
    dylib = work / f"stub{index}.dylib"
    label = f"Lxnm_stub_{index}"
    lines = [".text", ".p2align 2", f"{label}:", "  ret"]
    for symbol in symbols:
        lines += [f'.globl "{symbol}"', f'.set "{symbol}", {label}']
    asm.write_text("\n".join(lines) + "\n")
    run(
        [
            CLANG,
            "-target",
            "arm64e-apple-macos26.0",
            "-isysroot",
            SDK,
            "-c",
            "-x",
            "assembler",
            asm,
            "-o",
            obj,
        ]
    )
    run(
        [
            LD64_LLD,
            "-arch",
            "arm64e",
            "-platform_version",
            "macos",
            "26.0",
            "26.1",
            "-dylib",
            "-install_name",
            install_name,
            "-current_version",
            "1.0.0",
            "-compatibility_version",
            "1.0.0",
            "-adhoc_codesign",
            "-o",
            dylib,
            obj,
        ]
    )
    patch_arm64e_subtype(dylib)
    return dylib


def refresh_adhoc_bundle_signature(
    path: Path,
    info_plist: Path,
    code_resources: Path,
    identifier: str = "org.x1e.NativeAdrenoMetalV2",
) -> str:
    """Write a macOS-style ad-hoc bundle signature after post-link code edits.

    A bundle signed by macOS `codesign --sign -` includes the standard
    Requirements blob and a CodeDirectory whose special slots pin Info.plist
    and `_CodeSignature/CodeResources`.  Linker-only signatures have
    nSpecialSlots == 0 and are rejected by gpu_bundle_find_trusted, which
    leaves Metal with no suitable device.
    """
    data = bytearray(path.read_bytes())
    ncmds = struct.unpack_from("<I", data, 16)[0]
    offset = 32
    signature = None
    signature_command_offset = None
    linkedit_command_offset = None
    linkedit_fileoff = None
    linkedit_vmsize = None
    for _ in range(ncmds):
        command, size = struct.unpack_from("<II", data, offset)
        if command == 0x19:
            segname = bytes(data[offset + 8 : offset + 24]).split(b"\0", 1)[0]
            if segname == b"__LINKEDIT":
                (foff, fsize, vmsize) = (
                    struct.unpack_from("<Q", data, offset + 40)[0],
                    struct.unpack_from("<Q", data, offset + 48)[0],
                    struct.unpack_from("<Q", data, offset + 32)[0],
                )
                linkedit_command_offset = offset
                linkedit_fileoff = foff
                linkedit_vmsize = vmsize
                if foff + fsize != len(data):
                    raise RuntimeError(
                        f"{path}: __LINKEDIT ends at {foff + fsize:#x}, "
                        f"file is {len(data):#x}"
                    )
        if command == 0x1D:
            signature = struct.unpack_from("<II", data, offset + 8)
            signature_command_offset = offset
        offset += size
    if signature is None or signature_command_offset is None:
        raise RuntimeError(f"{path}: no LC_CODE_SIGNATURE to refresh")
    if linkedit_command_offset is None or linkedit_fileoff is None or linkedit_vmsize is None:
        raise RuntimeError(f"{path}: no __LINKEDIT segment")
    sig_offset, sig_size = signature
    blob = data[sig_offset : sig_offset + sig_size]
    magic, _, count = struct.unpack_from(">III", blob, 0)
    if magic != CSMAGIC_EMBEDDED_SIGNATURE:
        raise RuntimeError(f"{path}: invalid signature superblob")

    old_cd = None
    for i in range(count):
        kind, start = struct.unpack_from(">II", blob, 12 + 8 * i)
        cd_magic, cd_len = struct.unpack_from(">II", blob, start)
        if kind != 0 or cd_magic != CSMAGIC_CODEDIRECTORY:
            continue
        old_cd = bytes(blob[start : start + cd_len])
        break
    if old_cd is None:
        raise RuntimeError(f"{path}: no CodeDirectory found")

    (
        _magic,
        _length,
        _version,
        _flags,
        old_hash_offset,
        old_ident_offset,
        n_special,
        n_code,
        code_limit,
        hash_size,
        hash_type,
        _platform,
        page_log2,
    ) = struct.unpack_from(">9I4B", old_cd, 0)
    if hash_type != 2 or hash_size != 32:
        raise RuntimeError(f"{path}: expected SHA-256 CodeDirectory")
    if code_limit > sig_offset:
        raise RuntimeError(
            f"{path}: CodeDirectory signs past signature offset "
            f"({code_limit:#x} > {sig_offset:#x})"
        )

    page = 1 << page_log2
    if n_code != (code_limit + page - 1) // page:
        raise RuntimeError(
            f"{path}: CodeDirectory page count {n_code} does not cover "
            f"codeLimit {code_limit:#x} at page size {page:#x}"
        )
    if sig_offset + sig_size != len(data):
        raise RuntimeError(
            f"{path}: signature is not the final Mach-O region "
            f"({sig_offset:#x}+{sig_size:#x} != {len(data):#x})"
        )

    header = bytearray(old_cd[:old_ident_offset])
    ident = identifier.encode("utf-8") + b"\0"
    n_special = 3
    requirements = struct.pack(">III", CSMAGIC_REQUIREMENT, 12, 0)
    cms_wrapper = struct.pack(">II", CSMAGIC_BLOBWRAPPER, 8)
    # Special slots are physically stored in reverse order: -3, -2, -1.
    special = b"".join(
        (
            hashlib.sha256(code_resources.read_bytes()).digest(),
            hashlib.sha256(requirements).digest(),
            hashlib.sha256(info_plist.read_bytes()).digest(),
        )
    )
    special_offset = old_ident_offset + len(ident)
    hash_offset = special_offset + len(special)
    new_length = hash_offset + n_code * hash_size
    cd_and_wrappers_len = new_length + len(requirements) + len(cms_wrapper)
    blob_index_size = 12 + 3 * 8
    new_blob_len = blob_index_size + cd_and_wrappers_len
    new_sig_size = (new_blob_len + 15) & ~15
    new_file_size = sig_offset + new_sig_size
    new_linkedit_filesize = new_file_size - linkedit_fileoff
    new_linkedit_vmsize = max(
        linkedit_vmsize, (new_linkedit_filesize + 0x3FFF) & ~0x3FFF
    )
    if new_linkedit_filesize < 0:
        raise RuntimeError(f"{path}: signature starts before __LINKEDIT")
    # Update the signature size before hashing page zero, which contains the
    # load commands and LC_CODE_SIGNATURE itself.  The custom signed bundle can
    # be slightly larger than the linker's signature, so extend __LINKEDIT to
    # cover the new LC_CODE_SIGNATURE end; dyld rejects a LINKEDIT section whose
    # content lies beyond the segment.
    struct.pack_into("<I", data, signature_command_offset + 12, new_sig_size)
    struct.pack_into("<Q", data, linkedit_command_offset + 32, new_linkedit_vmsize)
    struct.pack_into("<Q", data, linkedit_command_offset + 48, new_linkedit_filesize)

    code_hashes = bytearray()
    for page_index in range(n_code):
        begin = page_index * page
        end = min(begin + page, code_limit)
        chunk = bytes(data[begin:end])
        # XNU's cs_validate_hash() hashes only the bytes up to codeLimit for
        # the final partial page (matching macOS codesign).  Zero-padding that
        # page here makes the signature self-check pass while AMFI rejects the
        # page at load time.  Keep this exact for both 4 KiB and 16 KiB pages.
        code_hashes += hashlib.sha256(chunk).digest()

    struct.pack_into(">I", header, 4, new_length)
    struct.pack_into(">I", header, 12, CS_ADHOC)  # clear CS_LINKER_SIGNED
    struct.pack_into(">I", header, 16, hash_offset)
    struct.pack_into(">I", header, 20, old_ident_offset)
    struct.pack_into(">I", header, 24, n_special)
    new_cd = (
        bytes(header)
        + ident
        + special
        + bytes(code_hashes)
    )
    if len(new_cd) != new_length:
        raise RuntimeError("internal CodeDirectory size mismatch")

    cd_offset = blob_index_size
    requirements_offset = cd_offset + len(new_cd)
    cms_offset = requirements_offset + len(requirements)
    new_blob = (
        struct.pack(">III", CSMAGIC_EMBEDDED_SIGNATURE, new_blob_len, 3)
        + struct.pack(">II", 0, cd_offset)
        + struct.pack(">II", 2, requirements_offset)
        + struct.pack(">II", 0x10000, cms_offset)
        + new_cd
        + requirements
        + cms_wrapper
        + b"\0" * (new_sig_size - new_blob_len)
    )
    if len(new_blob) != new_sig_size:
        raise RuntimeError("internal embedded-signature size mismatch")
    data[sig_offset:] = new_blob
    path.write_bytes(data)
    cdhash = hashlib.sha256(new_cd).digest()[:20].hex()
    return cdhash


def verify_bundle_structure(bundle: Path) -> None:
    """Fail closed if the bundle cannot be sealed by EMPTY_CODE_RESOURCES."""
    contents = bundle / "Contents"
    allowed = {
        "Info.plist",
        "MacOS",
        "Resources",
        "_CodeSignature",
    }
    unexpected = sorted(p.name for p in contents.iterdir() if p.name not in allowed)
    if unexpected:
        raise RuntimeError(
            f"{bundle}: unsealed top-level bundle entries: {', '.join(unexpected)}"
        )
    resources = contents / "Resources"
    if resources.exists():
        files = [p for p in resources.rglob("*") if p.is_file()]
        if files:
            raise RuntimeError(
                f"{bundle}: non-empty Resources is not supported by the strict "
                "empty-resource CodeResources signer"
            )


def verify_adhoc_bundle_signature(
    path: Path, info_plist: Path, code_resources: Path
) -> str:
    """Verify the emitted bundle signature and every sealed page/special slot."""
    data = path.read_bytes()
    ncmds = struct.unpack_from("<I", data, 16)[0]
    offset = 32
    signature = None
    linkedit = None
    for _ in range(ncmds):
        command, size = struct.unpack_from("<II", data, offset)
        if command == 0x19:
            segname = data[offset + 8 : offset + 24].split(b"\0", 1)[0]
            if segname == b"__LINKEDIT":
                linkedit = (
                    struct.unpack_from("<Q", data, offset + 40)[0],
                    struct.unpack_from("<Q", data, offset + 48)[0],
                    struct.unpack_from("<Q", data, offset + 32)[0],
                )
        if command == 0x1D:
            signature = struct.unpack_from("<II", data, offset + 8)
        offset += size
    if signature is None:
        raise RuntimeError(f"{path}: missing LC_CODE_SIGNATURE")
    if linkedit is None:
        raise RuntimeError(f"{path}: missing __LINKEDIT segment")
    sig_offset, sig_size = signature
    linkedit_fileoff, linkedit_filesize, linkedit_vmsize = linkedit
    if sig_offset + sig_size != len(data):
        raise RuntimeError(f"{path}: signature is not the final file region")
    if sig_offset + sig_size > linkedit_fileoff + linkedit_filesize:
        raise RuntimeError(
            f"{path}: LC_CODE_SIGNATURE extends beyond __LINKEDIT "
            f"({sig_offset + sig_size:#x} > {linkedit_fileoff + linkedit_filesize:#x})"
        )
    if linkedit_vmsize < linkedit_filesize:
        raise RuntimeError(f"{path}: __LINKEDIT vmsize is smaller than filesize")
    blob = data[sig_offset : sig_offset + sig_size]
    magic, blob_len, count = struct.unpack_from(">III", blob, 0)
    if magic != CSMAGIC_EMBEDDED_SIGNATURE or count != 3:
        raise RuntimeError(f"{path}: unexpected signature superblob header")
    indexes = {
        kind: start
        for kind, start in (
            struct.unpack_from(">II", blob, 12 + 8 * index)
            for index in range(count)
        )
    }
    if set(indexes) != {0, 2, 0x10000}:
        raise RuntimeError(f"{path}: missing bundle signature slots: {sorted(indexes)}")
    cd = blob[indexes[0] : indexes[2]]
    requirements = blob[indexes[2] : indexes[0x10000]]
    cms = blob[indexes[0x10000] : blob_len]
    (
        cd_magic,
        cd_len,
        _version,
        flags,
        hash_offset,
        ident_offset,
        n_special,
        n_code,
        code_limit,
        hash_size,
        hash_type,
        _platform,
        page_log2,
    ) = struct.unpack_from(">9I4B", cd, 0)
    if cd_magic != CSMAGIC_CODEDIRECTORY or len(cd) != cd_len:
        raise RuntimeError(f"{path}: invalid CodeDirectory")
    if flags != CS_ADHOC or n_special != 3 or hash_type != 2 or hash_size != 32:
        raise RuntimeError(
            f"{path}: invalid CodeDirectory properties "
            f"flags={flags:#x} nSpecial={n_special} hash={hash_size}/{hash_type}"
        )
    if code_limit != sig_offset:
        raise RuntimeError(f"{path}: codeLimit does not end at the signature")
    page = 1 << page_log2
    if n_code != (code_limit + page - 1) // page:
        raise RuntimeError(f"{path}: CodeDirectory page count mismatch")
    specials = cd[hash_offset - n_special * hash_size : hash_offset]
    expected_specials = (
        hashlib.sha256(code_resources.read_bytes()).digest(),
        hashlib.sha256(requirements).digest(),
        hashlib.sha256(info_plist.read_bytes()).digest(),
    )
    if len(specials) != hash_size * n_special or any(
        specials[index * hash_size : (index + 1) * hash_size] != expected
        for index, expected in enumerate(expected_specials)
    ):
        raise RuntimeError(f"{path}: CodeDirectory special-slot mismatch")
    if cms != struct.pack(">II", CSMAGIC_BLOBWRAPPER, 8):
        raise RuntimeError(f"{path}: invalid ad-hoc CMS wrapper")
    for index in range(n_code):
        begin = index * page
        end = min(begin + page, code_limit)
        chunk = data[begin:end]
        if hashlib.sha256(chunk).digest() != cd[
            hash_offset + index * hash_size : hash_offset + (index + 1) * hash_size
        ]:
            raise RuntimeError(f"{path}: CodeDirectory page hash mismatch at {index}")
    return hashlib.sha256(cd).digest()[:20].hex()


def write_bundle_metadata(
    bundle: Path, executable: Path, identifier: str = "org.x1e.NativeAdrenoMetalV2"
) -> tuple[Path, Path]:
    info_plist = bundle / "Contents/Info.plist"
    info_plist.write_text(
        f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>{identifier}</string>
  <key>CFBundleExecutable</key><string>{executable.name}</string>
  <key>CFBundlePackageType</key><string>BNDL</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>CFBundleShortVersionString</key><string>1</string>
  <key>NSPrincipalClass</key><string>NativeAdrenoMetalDevice</string>
  <key>LSMinimumSystemVersion</key><string>27.0</string>
</dict>
</plist>
"""
    )
    verify_bundle_structure(bundle)
    code_signature = bundle / "Contents/_CodeSignature"
    code_signature.mkdir(parents=True, exist_ok=True)
    code_resources = code_signature / "CodeResources"
    code_resources.write_text(EMPTY_CODE_RESOURCES)
    return info_plist, code_resources


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, default=NATIVE / "build-bundle")
    parser.add_argument("--mesa-build", type=Path, default=NATIVE / "build-mesa-arm64e")
    parser.add_argument("--nm", type=Path, default=None)
    parser.add_argument(
        "--out",
        type=Path,
        default=NATIVE
        / "build-bundle/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2",
    )
    args = parser.parse_args()

    nm = args.nm or find_rust_llvm_nm()
    obj_dir = args.build_dir / "obj"
    objects = [
        obj_dir / "NativeAdrenoMetalV2.o",
        obj_dir / "RustPacBoundary.o",
        *sorted(obj_dir.glob("air_*.o")),
        *sorted(obj_dir.glob("pm4_*.o")),
    ]
    rust_archive = obj_dir / "libnative_metal_v2_ffi_pac.a"
    archives = [rust_archive, *[args.mesa_build / rel for rel in MESA_LIBS]]
    for path in [*objects, *archives, CCTOOLS_LD, CLANG, LD64_LLD]:
        if not path.exists():
            raise SystemExit(f"missing link input: {path}")

    defined: set[str] = set()
    undefined: set[str] = set()
    for path in [*objects, *archives]:
        defined |= nm_symbols(nm, path, ["-g", "--defined-only"])
        undefined |= nm_symbols(nm, path, ["-u"])
    imports = sorted(
        undefined
        - defined
        - {
            "___dso_handle",
            "__mh_bundle_header",
            "__mh_dylib_header",
        }
    )

    library_symbols: dict[str, set[str]] = {}
    for name, install, rel in LIBRARIES:
        tbd_install, symbols = parse_tbd(SDK / rel)
        if tbd_install != install:
            raise RuntimeError(
                f"{name}: TAPI install name {tbd_install} != {install}"
            )
        library_symbols[name] = symbols

    assigned: dict[str, list[str]] = {}
    unresolved = []
    for symbol in imports:
        library = None
        if symbol.startswith(("_OBJC_CLASS_$_MTL", "_OBJC_METACLASS_$_MTL")):
            library = "Metal"
        elif "IOGPUMetalDevice" in symbol:
            library = "IOGPU"
        elif symbol.startswith(("_OBJC_CLASS_$_NS", "_OBJC_METACLASS_$_NS")):
            library = "Foundation"
        else:
            for name, _, _ in LIBRARIES:
                if symbol in library_symbols[name]:
                    library = name
                    break
        if library is None:
            unresolved.append(symbol)
        else:
            assigned.setdefault(library, []).append(symbol)
    if unresolved:
        print("unresolved system imports:")
        for symbol in unresolved:
            print(f"  {symbol}")
        raise SystemExit(f"cannot assign {len(unresolved)} system imports")

    stub_dir = args.build_dir / "link-stubs"
    if stub_dir.exists():
        shutil.rmtree(stub_dir)
    stub_dir.mkdir(parents=True)
    stubs = []
    index = 0
    for name, install, _ in LIBRARIES:
        symbols = assigned.get(name)
        if not symbols:
            continue
        stubs.append(build_stub(stub_dir, index, install, sorted(symbols)))
        print(f"stub {name}: {len(symbols)} symbols")
        index += 1

    args.out.parent.mkdir(parents=True, exist_ok=True)
    link_map = args.build_dir / "NativeAdrenoMetalV2.map"
    if args.out.exists():
        args.out.unlink()
    command = [
        CCTOOLS_LD,
        "-arch",
        "arm64e",
        "-bundle",
        "-platform_version",
        "macos",
        "26.0",
        "26.1",
        "-adhoc_codesign",
        "-headerpad_max_install_names",
        "-map",
        link_map,
        "-dead_strip",
        "-o",
        args.out,
        *objects,
        *archives,
        *stubs,
    ]
    print(f"linking {len(objects)} objects, {len(archives)} archives, {len(stubs)} stubs")
    run(command)
    if not link_map.exists():
        raise RuntimeError("cctools ld did not write the requested link map")

    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/rust-pac-rewrite.py",
            args.out,
            link_map,
            rust_archive.name,
        ]
    )
    bundle = args.out.parents[2]
    info_plist, code_resources = write_bundle_metadata(bundle, args.out)
    cdhash = refresh_adhoc_bundle_signature(args.out, info_plist, code_resources)
    verified_cdhash = verify_adhoc_bundle_signature(args.out, info_plist, code_resources)
    if verified_cdhash != cdhash:
        raise RuntimeError(
            f"signature self-check mismatch: wrote {cdhash}, verified {verified_cdhash}"
        )
    verify_bundle_structure(bundle)
    print(f"built {args.out} ({args.out.stat().st_size} bytes)")
    print(
        f"signed bundle: Info.plist={hashlib.sha256(info_plist.read_bytes()).hexdigest()} "
        f"CodeResources={hashlib.sha256(code_resources.read_bytes()).hexdigest()}"
    )
    print(f"refreshed ad-hoc bundle signature cdhash={cdhash}")


if __name__ == "__main__":
    main()
