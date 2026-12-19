#!/usr/bin/env python3
"""Link x1e-absentd as an arm64e macOS executable on Linux.

LLVM 21's ld64.lld cannot resolve the arm64e Objective-C metadata relocations
used by Foundation, while cctools ld can.  cctools cannot read the SDK's TAPI
stubs directly, so this helper creates link-only dylibs for the exact symbols
imported by the objects.  The link-only dylibs keep the real Apple install
names, so the resulting executable still binds to the macOS shared cache.
"""

from __future__ import annotations

import argparse
import platform
import re
import struct
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT.parent
LLVM_BIN = Path("/usr/lib/llvm-21/bin")
CLANG = LLVM_BIN / "clang"
LD64_LLD = LLVM_BIN / "ld64.lld"
LLVM_NM = LLVM_BIN / "llvm-nm"
SDK = PROJECT / "xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk"

if platform.machine() == "aarch64":
    CCTOOLS_LD = (
        PROJECT
        / "xnulinux-dvm/toolchains/linux-aarch64/toolchain/bin/aarch64-apple-darwin-ld"
    )
else:
    CCTOOLS_LD = (
        PROJECT
        / "xnulinux-dvm/toolchains/linux/toolchain/bin/aarch64-apple-darwin-ld"
    )

CPU_SUBTYPE_ARM64E = 0x80000002

# Foundation must be checked before libobjc because it re-exports NSObject and
# the related Objective-C runtime classes.
LIBRARIES = [
    (
        "Foundation",
        "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation",
        "System/Library/Frameworks/Foundation.framework/Foundation.tbd",
    ),
    (
        "CoreFoundation",
        "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
        "System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd",
    ),
    ("libobjc", "/usr/lib/libobjc.A.dylib", "usr/lib/libobjc.tbd"),
    ("libSystem", "/usr/lib/libSystem.B.dylib", "usr/lib/libSystem.tbd"),
]


def run(argv: list[str | Path], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run([str(arg) for arg in argv], check=True, **kwargs)


def nm_symbols(path: Path, args: list[str]) -> set[str]:
    result = subprocess.run(
        [str(LLVM_NM), *args, str(path)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    symbols = set()
    for line in result.stdout.splitlines():
        fields = line.split()
        if line.strip() and not line.strip().endswith(":") and fields:
            symbols.add(fields[-1])
    return symbols


def parse_tbd(path: Path) -> tuple[str, set[str]]:
    text = path.read_text(errors="replace")
    match = re.search(r"install-name:\s*'([^']+)'", text)
    if not match:
        raise RuntimeError(f"{path}: missing install-name")
    symbols = set(
        re.findall(r"(?<![A-Za-z0-9_$])(_[A-Za-z0-9_.$]+)(?![A-Za-z0-9_$])", text)
    )
    for group in re.findall(r"objc-eh-types:\s*\[([^\]]*)\]", text, re.S):
        for class_name in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", group):
            symbols.add(f"_OBJC_EHTYPE_$_{class_name}")
    return match.group(1), symbols


def patch_arm64e_subtype(path: Path) -> None:
    data = bytearray(path.read_bytes())
    if struct.unpack_from("<I", data, 0)[0] != 0xFEEDFACF:
        raise RuntimeError(f"{path}: not a thin 64-bit Mach-O")
    struct.pack_into("<I", data, 8, CPU_SUBTYPE_ARM64E)
    path.write_bytes(data)


def build_stub(
    work: Path, index: int, install_name: str, symbols: list[str]
) -> Path:
    assembly = work / f"stub{index}.s"
    obj = work / f"stub{index}.o"
    dylib = work / f"stub{index}.dylib"
    label = f"Lx1e_absentd_stub_{index}"
    lines = [".text", ".p2align 2", f"{label}:", "  ret"]
    for symbol in symbols:
        lines += [f'.globl "{symbol}"', f'.set "{symbol}", {label}']
    assembly.write_text("\n".join(lines) + "\n")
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
            assembly,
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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("objects", nargs="+", type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--work", type=Path, default=None)
    args = parser.parse_args()

    for path in [*args.objects, CCTOOLS_LD, CLANG, LD64_LLD]:
        if not path.exists():
            raise SystemExit(f"missing link input: {path}")
    if not SDK.is_dir():
        raise SystemExit(f"missing SDK directory: {SDK}")

    work = args.work or args.out.parent / "link-stubs"
    work.mkdir(parents=True, exist_ok=True)
    args.out.parent.mkdir(parents=True, exist_ok=True)

    defined: set[str] = set()
    undefined: set[str] = set()
    for obj in args.objects:
        defined |= nm_symbols(obj, ["-g", "--defined-only"])
        undefined |= nm_symbols(obj, ["-u"])
    imports = sorted(
        undefined
        - defined
        - {"___dso_handle", "__mh_execute_header", "__mh_dylib_header"}
    )

    library_symbols: dict[str, set[str]] = {}
    for name, install_name, relative in LIBRARIES:
        tbd_install_name, symbols = parse_tbd(SDK / relative)
        if tbd_install_name != install_name:
            raise RuntimeError(
                f"{name}: TAPI install name {tbd_install_name} != {install_name}"
            )
        library_symbols[name] = symbols

    assigned: dict[str, list[str]] = {}
    unresolved = []
    for symbol in imports:
        library = None
        if symbol.startswith(("_OBJC_CLASS_$_NS", "_OBJC_METACLASS_$_NS")):
            library = "Foundation"
        else:
            for name, _install_name, _relative in LIBRARIES:
                if symbol in library_symbols[name]:
                    library = name
                    break
        if library is None:
            unresolved.append(symbol)
        else:
            assigned.setdefault(library, []).append(symbol)
    if unresolved:
        raise SystemExit(
            "unresolved system imports:\n  " + "\n  ".join(unresolved)
        )

    stubs = []
    for index, (name, install_name, _relative) in enumerate(LIBRARIES):
        symbols = assigned.get(name)
        if not symbols:
            continue
        stubs.append(build_stub(work, index, install_name, sorted(symbols)))
        print(f"stub {name}: {len(symbols)} symbols")

    if args.out.exists():
        args.out.unlink()
    run(
        [
            CCTOOLS_LD,
            "-arch",
            "arm64e",
            "-execute",
            "-platform_version",
            "macos",
            "15.0",
            "26.1",
            "-adhoc_codesign",
            "-e",
            "_main",
            "-o",
            args.out,
            *args.objects,
            *stubs,
        ]
    )
    print(f"linked {args.out} ({args.out.stat().st_size} bytes)")
if __name__ == "__main__":
    main()
