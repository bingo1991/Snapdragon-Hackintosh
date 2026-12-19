#!/usr/bin/env python3
"""Build the patched XnuCpuMetal bundle on Linux for arm64 + arm64e.

LLVM 21 can link the arm64 slice directly against the macOS 26.1 SDK, but its
Mach-O linker rejects arm64e authenticated-pointer relocations emitted for
Objective-C metadata.  CCTOOLS ld64-711 handles those relocations, while its
TAPI support is unavailable.  For that slice we therefore create link-only
Mach-O stubs for the exact system imports already used by the baseline bundle,
plus any newly referenced SDK symbol, and link against those stubs.  The stubs
carry the real install names, so the output still has normal two-level binds
and loads Apple's libraries at runtime.

Usage:
  tools/build-xnucpu-metal-linux.py [--source PATH] [--bundle PATH] [--out PATH]
"""
import argparse
import hashlib
import platform
import re
import shutil
import struct
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT.parent

LLVM_BIN = Path("/usr/lib/llvm-21/bin")
CLANG = LLVM_BIN / "clang"
CLANGXX = LLVM_BIN / "clang++"
LD64_LLD = LLVM_BIN / "ld64.lld"
LLVM_NM = LLVM_BIN / "llvm-nm"
LLVM_LIPO = LLVM_BIN / "llvm-lipo"

SDK = PROJECT / "xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk"
SRC_ROOT = PROJECT / "refs/xnulinux-proxy/gpu/xnu-cpu-metal"
DEFAULT_BUNDLE = PROJECT / "deps/gpu/XnuCpuMetal.bundle"
DEFAULT_OUT = ROOT / "build/xnucpu-metal-linux"

if platform.machine() == "aarch64":
    CCTOOLS_LD = PROJECT / "xnulinux-dvm/toolchains/linux-aarch64/toolchain/bin/aarch64-apple-darwin-ld"
else:
    CCTOOLS_LD = PROJECT / "xnulinux-dvm/toolchains/linux/toolchain/bin/aarch64-apple-darwin-ld"

LC_LOAD_DYLIB = 0x0C
LC_DYLD_CHAINED_FIXUPS = 0x80000034
CPU_SUBTYPE_ARM64E = 0x80000002


def run(argv, **kwargs):
    print("+", " ".join(str(x) for x in argv))
    subprocess.run([str(x) for x in argv], check=True, **kwargs)


def version32(value: int) -> str:
    return f"{(value >> 16) & 0xffff}.{(value >> 8) & 0xff}.{value & 0xff}"


def load_dylibs(raw: bytes):
    ncmds = struct.unpack_from("<I", raw, 16)[0]
    off = 32
    result = []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", raw, off)
        if cmd == LC_LOAD_DYLIB:
            name_off = struct.unpack_from("<I", raw, off + 8)[0]
            name = raw[off + name_off:].split(b"\0", 1)[0].decode()
            current, compat = struct.unpack_from("<II", raw, off + 16)
            result.append((name, current, compat))
        off += cmdsize
    return result


def chained_imports(raw: bytes):
    ncmds = struct.unpack_from("<I", raw, 16)[0]
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", raw, off)
        if cmd == LC_DYLD_CHAINED_FIXUPS:
            dataoff, datasize = struct.unpack_from("<II", raw, off + 8)
            block = raw[dataoff:dataoff + datasize]
            _, _, imports_off, symbols_off, count, fmt, symbols_fmt = struct.unpack_from("<7I", block, 0)
            if symbols_fmt != 0:
                raise ValueError(f"unsupported chained symbols format {symbols_fmt}")
            imports = []
            for i in range(count):
                if fmt == 1:
                    word = struct.unpack_from("<I", block, imports_off + i * 4)[0]
                elif fmt == 2:
                    word = struct.unpack_from("<I", block, imports_off + i * 8)[0]
                elif fmt == 3:
                    word = struct.unpack_from("<Q", block, imports_off + i * 16)[0] & 0xffffffff
                else:
                    raise ValueError(f"unsupported chained imports format {fmt}")
                ordinal = word & 0xff
                if ordinal >= 0x80:
                    ordinal -= 0x100
                name_off = (word >> 9) & 0x7fffff
                start = symbols_off + name_off
                end = block.find(b"\0", start)
                if end < 0:
                    raise ValueError("unterminated chained import symbol")
                imports.append((ordinal, block[start:end].decode()))
            return imports
        off += cmdsize
    raise ValueError("no LC_DYLD_CHAINED_FIXUPS")


def patch_arm64e_subtype(path: Path):
    raw = bytearray(path.read_bytes())
    if struct.unpack_from("<I", raw, 0)[0] != 0xfeedfacf:
        raise ValueError(f"{path}: not a thin 64-bit Mach-O")
    struct.pack_into("<I", raw, 8, CPU_SUBTYPE_ARM64E)
    path.write_bytes(raw)


def verify_adhoc_signature(path: Path) -> str:
    raw = path.read_bytes()
    ncmds = struct.unpack_from("<I", raw, 16)[0]
    off = 32
    signature = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", raw, off)
        if cmd == 0x1d:
            signature = struct.unpack_from("<II", raw, off + 8)
            break
        off += cmdsize
    if signature is None:
        raise ValueError(f"{path}: no LC_CODE_SIGNATURE")
    so, sl = signature
    blob = raw[so:so + sl]
    magic, _, count = struct.unpack_from(">III", blob, 0)
    if magic != 0xfade0cc0:
        raise ValueError(f"{path}: invalid embedded-signature superblob")
    cd = None
    for i in range(count):
        kind, start = struct.unpack_from(">II", blob, 12 + 8 * i)
        cmagic, clen = struct.unpack_from(">II", blob, start)
        if kind == 0 and cmagic == 0xfade0c02:
            cd = blob[start:start + clen]
            break
    if cd is None:
        raise ValueError(f"{path}: no CodeDirectory")
    vals = struct.unpack_from(">9I4B", cd, 0)
    hash_off, n_code = vals[4], vals[7]
    code_limit, hash_size, hash_type, page_log2 = vals[8], vals[9], vals[10], vals[12]
    if hash_type != 2 or hash_size != 32:
        raise ValueError(f"{path}: expected SHA-256 CodeDirectory")
    page = 1 << page_log2
    for i in range(n_code):
        start = i * page
        end = min(start + page, code_limit)
        digest = hashlib.sha256(raw[start:end]).digest()
        stored = cd[hash_off + i * hash_size:hash_off + (i + 1) * hash_size]
        if digest != stored:
            raise ValueError(f"{path}: CodeDirectory page {i} mismatch")
    return hashlib.sha256(cd).digest()[:20].hex()


def exported_symbols(path: Path):
    out = subprocess.check_output([str(LLVM_NM), "-gU", str(path)], text=True)
    return {line.split()[-1] for line in out.splitlines() if line.strip()}


def build_stub(assembly: Path, obj: Path, dylib: Path, name: str, current: int, compat: int):
    symbols = []
    for line in assembly.read_text().splitlines():
        if line.startswith(".set \""):
            symbols.append(line.split('"')[1])
    if not symbols:
        raise ValueError(f"{assembly}: no stub symbols")
    run([CLANG, "-target", "arm64e-apple-macos26.0", "-c", assembly, "-o", obj])
    run([
        LD64_LLD, "-arch", "arm64e",
        "-platform_version", "macos", "26.0", "26.5",
        "-dylib", "-install_name", name,
        "-current_version", version32(current),
        "-compatibility_version", version32(compat),
        "-adhoc_codesign", "-o", dylib, obj,
    ])
    # ld64.lld 21 emits CPU_SUBTYPE_ARM64_ALL even with -arch arm64e.  CCTOOLS
    # ld64 rejects that for an arm64e link, so mark the link-only stub as E.
    patch_arm64e_subtype(dylib)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", type=Path, default=SRC_ROOT / "src/xnu-cpu-metal-bundle/XnuCpuMetalPlugin.mm")
    ap.add_argument("--bundle", type=Path, default=DEFAULT_BUNDLE)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    args = ap.parse_args()

    for path in (args.source, args.bundle, CCTOOLS_LD, SDK, LLVM_BIN / "ld64.lld"):
        if not path.exists():
            raise SystemExit(f"missing build input: {path}")

    work = args.out / "work"
    bundle_out = args.out / "XnuCpuMetal.bundle"
    if work.exists():
        shutil.rmtree(work)
    if bundle_out.exists():
        shutil.rmtree(bundle_out)
    work.mkdir(parents=True)
    shutil.copytree(args.bundle, bundle_out, symlinks=True)

    baseline_universal = args.bundle / "Contents/MacOS/XnuCpuMetal"
    baseline_e = work / "XnuCpuMetal.baseline.arm64e"
    run([LLVM_LIPO, "-thin", "arm64e", baseline_universal, "-output", baseline_e])
    baseline = baseline_e.read_bytes()
    libs = load_dylibs(baseline)
    import_map = {}
    for ordinal, symbol in chained_imports(baseline):
        # Negative ordinals are weak/flat lookups.  They are not tied to one
        # library; any symbol the new object still needs is resolved from the
        # SDK TBDs below.
        if 1 <= ordinal <= len(libs):
            import_map[symbol] = libs[ordinal - 1][0]

    include_dirs = [
        SRC_ROOT / "src/xnu-m2v-bridge/include",
        SRC_ROOT / "src/xnu-cpu-metal-bundle",
    ]
    common_compile = [
        "-target", "arm64e-apple-macos26.0", "-O2", "-std=c++20", "-fobjc-arc",
        "-isysroot", SDK,
        f"-F{SDK}/System/Library/Frameworks",
        f"-F{SDK}/System/Library/PrivateFrameworks",
        *[f"-I{p}" for p in include_dirs],
        "-c", args.source,
    ]
    obj_e = work / "XnuCpuMetal.arm64e.o"
    run([CLANGXX, *common_compile, "-o", obj_e])

    arm64_compile = list(common_compile)
    arm64_compile[1] = "arm64-apple-macos26.0"
    obj_64 = work / "XnuCpuMetal.arm64.o"
    run([CLANGXX, *arm64_compile, "-o", obj_64])

    # Undefined symbols of the new arm64e object.  The baseline map covers all
    # pre-existing imports; the few new ones are located in the SDK TBDs.
    undef_text = subprocess.check_output([str(LLVM_NM), "-u", str(obj_e)], text=True)
    undefined = {line.split()[-1] for line in undef_text.splitlines() if line.strip()}
    xnu_exports = exported_symbols(args.bundle / "Contents/Frameworks/libxnu_m2v.dylib")
    tbd_paths = {}
    for name, _, _ in libs[1:]:
        if name.startswith("/System/Library/Frameworks/"):
            rel = name[len("/System/Library/Frameworks/"):].split(".framework/", 1)[0]
            tbd_paths[name] = SDK / f"System/Library/Frameworks/{rel}.framework/{rel}.tbd"
        elif name.startswith("/System/Library/PrivateFrameworks/"):
            rel = name[len("/System/Library/PrivateFrameworks/"):].split(".framework/", 1)[0]
            tbd_paths[name] = SDK / f"System/Library/PrivateFrameworks/{rel}.framework/{rel}.tbd"
        elif name.startswith("/usr/lib/"):
            stem = Path(name).name.removesuffix(".dylib")
            tbd_paths[name] = SDK / "usr/lib" / (stem + ".tbd")
        else:
            raise ValueError(f"no TBD mapping rule for {name}")

    tbd_tokens = {}
    for name, tbd in tbd_paths.items():
        if not tbd.exists():
            raise SystemExit(f"missing TBD for {name}: {tbd}")
        text = tbd.read_text(errors="replace")
        tbd_tokens[name] = set(re.findall(r"[A-Za-z0-9_.$]+", text))

    unresolved = []
    for symbol in sorted(undefined):
        if symbol == "___dso_handle":
            continue
        if symbol in xnu_exports:
            continue
        if symbol in import_map:
            continue
        matches = [name for name, tokens in tbd_tokens.items() if symbol in tokens]
        if len(matches) == 1:
            import_map[symbol] = matches[0]
        else:
            unresolved.append((symbol, matches))
    if unresolved:
        for symbol, matches in unresolved:
            print(f"unresolved {symbol}: {matches or 'no TBD match'}")
        raise SystemExit("cannot map every arm64e import to a real dylib")

    by_lib = {}
    for symbol in sorted(undefined):
        name = import_map.get(symbol)
        if name is not None and name != libs[0][0]:
            by_lib.setdefault(name, []).append(symbol)

    stubs = []
    for index, (name, current, compat) in enumerate(libs[1:], 1):
        syms = by_lib.get(name, [])
        if not syms:
            raise SystemExit(f"no imports assigned to {name}")
        asm = work / f"stub{index}.s"
        obj = work / f"stub{index}.o"
        dylib = work / f"stub{index}.dylib"
        lines = [".text", ".p2align 2", f"Lxcm_stub_{index}:", "  ret"]
        for symbol in syms:
            lines += [f'.globl "{symbol}"', f'.set "{symbol}", Lxcm_stub_{index}']
        asm.write_text("\n".join(lines) + "\n")
        build_stub(asm, obj, dylib, name, current, compat)
        stubs.append(dylib)
        print(f"stub {index}: {len(syms)} symbols -> {name}")

    arm64e_out = work / "XnuCpuMetal.arm64e"
    run([
        CCTOOLS_LD, "-arch", "arm64e", "-bundle",
        "-platform_version", "macos", "26.0", "26.5",
        "-adhoc_codesign", "-headerpad_max_install_names",
        "-rpath", "@loader_path/../Frameworks",
        "-o", arm64e_out, obj_e,
        args.bundle / "Contents/Frameworks/libxnu_m2v.dylib",
        *stubs,
    ])
    cdhash_e = verify_adhoc_signature(arm64e_out)
    print(f"arm64e ad-hoc signature OK cdhash={cdhash_e}")

    arm64_out = work / "XnuCpuMetal.arm64"
    run([
        CLANGXX, "-target", "arm64-apple-macos26.0", "-bundle",
        "-O2", "-std=c++20", "-fobjc-arc",
        "-isysroot", SDK,
        f"-F{SDK}/System/Library/Frameworks",
        f"-F{SDK}/System/Library/PrivateFrameworks",
        obj_64,
        f"-L{bundle_out / 'Contents/Frameworks'}", "-lxnu_m2v",
        "-Wl,-rpath,@loader_path/../Frameworks",
        "-framework", "Foundation", "-framework", "Metal",
        "-framework", "IOKit", "-framework", "IOSurface", "-framework", "IOGPU",
        "-fuse-ld=lld", "-o", arm64_out,
    ])
    cdhash_64 = verify_adhoc_signature(arm64_out)
    print(f"arm64 ad-hoc signature OK cdhash={cdhash_64}")

    # Ensure the arm64e link did not fall back to flat-namespace imports.
    # (-3 is DYLD_CHAINED_IMPORT weak lookup, which the baseline also uses for
    # coalesced C++/weak symbols and is not a missing library dependency.)
    for ordinal, symbol in chained_imports(arm64e_out.read_bytes()):
        if ordinal == -2 or ordinal < -3:
            raise SystemExit(f"arm64e output has flat/weak lookup import: {symbol} ({ordinal})")

    universal = bundle_out / "Contents/MacOS/XnuCpuMetal"
    run([LLVM_LIPO, "-create", arm64_out, arm64e_out, "-output", universal])
    universal.chmod(0o755)

    # The bridge dylib is a large prebuilt Rust universal binary.  Apply the
    # guarded two-plane CPU-copy fix to both slices so every rebuilt bundle
    # carries the WindowServer format-550 getBytes fix and valid page hashes.
    import importlib.util

    patch_path = ROOT / "tools/patch-xnu-m2v-region-bytes.py"
    spec = importlib.util.spec_from_file_location("patch_xnu_m2v_region_bytes", patch_path)
    if spec is None or spec.loader is None:
        raise SystemExit(f"cannot load {patch_path}")
    patch_mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(patch_mod)
    bridge = bundle_out / "Contents/Frameworks/libxnu_m2v.dylib"
    raw_bridge = bridge.read_bytes()
    before = hashlib.sha256(raw_bridge).hexdigest()
    if before != patch_mod.SOURCE_DYLIB_SHA256:
        raise SystemExit(
            f"unexpected input libxnu_m2v.dylib SHA-256: {before}; "
            f"cannot apply region_bytes patch for {patch_mod.SOURCE_DYLIB_SHA256}"
        )
    patched_bridge, patch_results = patch_mod.patch_universal(raw_bridge)
    bridge.write_bytes(patched_bridge)
    bridge.chmod(0o755)

    print(f"built {universal} ({universal.stat().st_size} bytes)")
    print(f"bundle: {bundle_out}")
    print(f"patched libxnu_m2v.dylib sha256={hashlib.sha256(patched_bridge).hexdigest()}")
    for arch, cdhash, info in patch_results:
        print(f"  libxnu_m2v {arch}: region_bytes={info['region_bytes']:#x} cdhash={cdhash}")
    print("next: add trustcache hashes and install the bundle into the APFS Data volume")


if __name__ == "__main__":
    main()
