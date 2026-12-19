#!/usr/bin/env python3
"""Build a universal arm64 + arm64e CoreAudio HAL bundle on Linux.

LLVM's ld64.lld cannot link the arm64e authenticated relocations emitted for
the HAL, so the arm64e slice is linked with the Linux-hosted cctools ld and
link-only system stubs.  Both slices are sealed with a codesign-style ad-hoc
CodeDirectory before llvm-lipo combines them; coreaudiod validates the bundle
and its Info.plist/CodeResources special slots.
"""
from __future__ import annotations

import hashlib
import importlib.util
import shutil
import struct
import subprocess
from pathlib import Path


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PROJECT = ROOT.parent
DVM = PROJECT / "xnulinux-dvm"
SDK = DVM / "toolchains/sdks/MacOSX26.1.sdk"
LLVM_BIN = Path("/usr/lib/llvm-21/bin")
CLANG = LLVM_BIN / "clang"
LLVM_NM = LLVM_BIN / "llvm-nm"
LLVM_LIPO = LLVM_BIN / "llvm-lipo"
LD64_LLD = LLVM_BIN / "ld64.lld"
CCTOOLS_LD = (
    DVM / "toolchains/linux-aarch64/toolchain/bin/aarch64-apple-darwin-ld"
)
SOURCE = HERE / "X1EAudioPlugIn.c"
INFO_PLIST = HERE / "Info.plist"
OUT = ROOT / "build/stage5-audio"
DRIVER = OUT / "X1EAudio.driver"
EXECUTABLE = DRIVER / "Contents/MacOS/X1EAudio"
IDENTIFIER = "com.x1e.audio.hal"
CPU_SUBTYPE_ARM64E = 0x80000002

# Real install names are recorded in the final Mach-O, so dyld loads the real
# system libraries.  The link-only stub files never ship.
LIBRARIES = [
    ("libSystem", "/usr/lib/libSystem.B.dylib", "usr/lib/libSystem.tbd"),
    (
        "CoreFoundation",
        "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
        "System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd",
    ),
    (
        "IOKit",
        "/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit",
        "System/Library/Frameworks/IOKit.framework/IOKit.tbd",
    ),
]


def run(argv: list[str | Path], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run([str(x) for x in argv], check=True, **kwargs)


def load_bundle_helpers():
    path = ROOT / "tools/stage4-native-metal/link-bundle-linux.py"
    spec = importlib.util.spec_from_file_location("x1e_link_bundle_linux", path)
    if spec is None or spec.loader is None:
        raise SystemExit(f"cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def undefined_symbols(obj: Path) -> set[str]:
    out = run([LLVM_NM, "-u", obj], text=True, stdout=subprocess.PIPE).stdout
    symbols = set()
    for line in out.splitlines():
        fields = line.strip().split()
        if fields:
            symbols.add(fields[-1])
    return symbols


def build_stub(
    work: Path,
    index: int,
    install_name: str,
    symbols: list[str],
) -> Path:
    asm = work / f"stub{index}.s"
    obj = work / f"stub{index}.o"
    dylib = work / f"stub{index}.dylib"
    label = f"Lx1e_audio_stub_{index}"
    lines = [".text", ".p2align 2", f"{label}:", "  ret"]
    for symbol in symbols:
        lines += [f'.globl "{symbol}"', f'.set "{symbol}", {label}']
    asm.write_text("\n".join(lines) + "\n")
    run([
        CLANG,
        "-target",
        "arm64e-apple-macos15.0",
        "-isysroot",
        SDK,
        "-c",
        "-x",
        "assembler",
        asm,
        "-o",
        obj,
    ])
    run([
        LD64_LLD,
        "-arch",
        "arm64e",
        "-platform_version",
        "macos",
        "15.0",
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
    ])
    data = bytearray(dylib.read_bytes())
    if struct.unpack_from("<I", data, 0)[0] != 0xFEEDFACF:
        raise RuntimeError(f"{dylib}: not a thin 64-bit Mach-O")
    struct.pack_into("<I", data, 8, CPU_SUBTYPE_ARM64E)
    dylib.write_bytes(data)
    return dylib


def main() -> None:
    for path in (SDK, SOURCE, INFO_PLIST, CCTOOLS_LD, CLANG, LLVM_LIPO):
        if not path.exists():
            raise SystemExit(f"missing build input: {path}")

    helpers = load_bundle_helpers()
    work_root = OUT / "build-hal-universal"
    if work_root.exists():
        shutil.rmtree(work_root)
    work_root.mkdir(parents=True)
    contents = DRIVER / "Contents"
    macos_dir = contents / "MacOS"
    signature_dir = contents / "_CodeSignature"
    macos_dir.mkdir(parents=True, exist_ok=True)
    signature_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(INFO_PLIST, contents / "Info.plist")
    code_resources = signature_dir / "CodeResources"
    code_resources.write_text(helpers.EMPTY_CODE_RESOURCES)
    helpers.verify_bundle_structure(DRIVER)

    objects: dict[str, Path] = {}
    for arch in ("arm64", "arm64e"):
        obj = work_root / f"X1EAudioPlugIn.{arch}.o"
        run([
            CLANG,
            f"--target={arch}-apple-macos15.0",
            "-isysroot",
            SDK,
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-c",
            SOURCE,
            "-o",
            obj,
        ])
        objects[arch] = obj

    imports = undefined_symbols(objects["arm64e"])
    imports -= {
        "___dso_handle",
        "__mh_bundle_header",
        "__mh_dylib_header",
    }
    library_symbols: dict[str, set[str]] = {}
    for name, _install, rel in LIBRARIES:
        tbd_install, symbols = helpers.parse_tbd(SDK / rel)
        if not tbd_install:
            raise RuntimeError(f"{name}: missing TBD install name")
        library_symbols[name] = symbols

    assigned: dict[str, list[str]] = {}
    unresolved = []
    for symbol in sorted(imports):
        owner = next(
            (name for name, _, _ in LIBRARIES if symbol in library_symbols[name]),
            None,
        )
        if owner is None:
            unresolved.append(symbol)
        else:
            assigned.setdefault(owner, []).append(symbol)
    if unresolved:
        raise SystemExit("unresolved HAL imports: " + " ".join(unresolved))

    stubs = []
    for index, (name, install, _rel) in enumerate(LIBRARIES):
        symbols = assigned.get(name)
        if not symbols:
            continue
        stubs.append(build_stub(work_root, index, install, symbols))
        print(f"stub {name}: {len(symbols)} symbols")

    arm64_thin = work_root / "X1EAudio.arm64"
    run([
        LD64_LLD,
        "-arch",
        "arm64",
        "-platform_version",
        "macos",
        "15.0",
        "26.1",
        "-syslibroot",
        SDK,
        "-bundle",
        "-framework",
        "CoreAudio",
        "-framework",
        "CoreFoundation",
        "-framework",
        "IOKit",
        "-lSystem",
        "-o",
        arm64_thin,
        objects["arm64"],
    ])

    arm64e_thin = work_root / "X1EAudio.arm64e"
    run([
        CCTOOLS_LD,
        "-arch",
        "arm64e",
        "-bundle",
        "-platform_version",
        "macos",
        "15.0",
        "26.1",
        "-adhoc_codesign",
        "-headerpad_max_install_names",
        "-o",
        arm64e_thin,
        objects["arm64e"],
        *stubs,
    ])

    for label, thin in (("arm64", arm64_thin), ("arm64e", arm64e_thin)):
        cdhash = helpers.refresh_adhoc_bundle_signature(
            thin,
            contents / "Info.plist",
            code_resources,
            identifier=IDENTIFIER,
        )
        checked = helpers.verify_adhoc_bundle_signature(
            thin, contents / "Info.plist", code_resources
        )
        if checked != cdhash:
            raise RuntimeError(f"{label}: signature self-check mismatch")
        print(f"signed {label}: cdhash={cdhash}")

    if EXECUTABLE.exists():
        EXECUTABLE.unlink()
    run([
        LLVM_LIPO,
        "-create",
        arm64_thin,
        arm64e_thin,
        "-output",
        EXECUTABLE,
    ])
    EXECUTABLE.chmod(0o755)

    info = run([LLVM_LIPO, "-info", EXECUTABLE], text=True, stdout=subprocess.PIPE).stdout
    print(info.strip())
    print(f"built {EXECUTABLE} ({EXECUTABLE.stat().st_size} bytes)")
    print(
        "sealed bundle: "
        f"Info.plist={hashlib.sha256((contents / 'Info.plist').read_bytes()).hexdigest()} "
        f"CodeResources={hashlib.sha256(code_resources.read_bytes()).hexdigest()}"
    )


if __name__ == "__main__":
    main()
