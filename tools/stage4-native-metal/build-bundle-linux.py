#!/usr/bin/env python3
"""Build NativeAdrenoMetalV2.bundle on Linux from the NativeMetal source tree.

Regenerates the upstream AIR, PM4 and Objective-C++ frontend sources from the
merged NativeMetal tree (including the AIR compiler pool, pack shader cache,
dynamic threadgroup specialization and A740 blit/UCHE source patches), rebuilds
the arm64e native-metal-v2-ffi Rust archive from the patched sources via the
Linux Rust toolchain, compiles the C/C++/ObjC++ units with the Linux
arm64e-capable clang and links the final arm64e bundle with the pinned Mesa
static archives via link-bundle-linux.py.

With ``--photos-xr`` the upstream Photos Color XR patch is applied to the
newly generated frontend; it is pinned to the known-good generated frontend
hash and fails closed on any source change that alters it.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT.parent
DEFAULT_NATIVE = PROJECT / "deps/native-metal"
DEFAULT_SDK = PROJECT / "xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk"
LLVM_BIN = Path("/usr/lib/llvm-21/bin")
CLANG = LLVM_BIN / "clang"
CLANGXX = LLVM_BIN / "clang++"

# This is the generated frontend for the known-good ASUS v59 bundle after the
# upstream AIR compiler pool / pack cache / threadgroup / A740 changes.
# Pinning it keeps the Photos patch fail-closed.
FRONTEND_BASE_SHA256 = (
    "77510bcda14448f3c557326f7edcacb9fe80399c02d910f88646f695d4d2c08d"
)

HEADERS = (
    "X1EMetalPackCache.hpp",
    "X1EAirCompilerPool.hpp",
    "X1ENpuOffload.hpp",
    "X1EMpsGraphNpuCompiler.hpp",
    "X1EMpsGraphNpuProfile.hpp",
    "X1ESurfaceFence.hpp",
    "X1EThreadgroup.hpp",
)
PHOTOS_HEADERS = (
    "Gallery.hpp",
    "Target.hpp",
    "Policy.hpp",
    "Packing.hpp",
    "Ticket.hpp",
    "Receipt.hpp",
    "Trace.hpp",
)
AIR_UNITS = (
    "air_cache.cpp",
    "air_metadata.cpp",
    "air_to_nir.cpp",
    "air_to_nir_cabi.cpp",
    "bitcode_reader.cpp",
    "ir3_pipeline.cpp",
    "mtlb_parser.cpp",
)
PM4_UNITS = (
    "descriptors_a740.cpp",
    "emitter.cpp",
    "gmem_a740.cpp",
    "ib_writer.cpp",
    "sysmem_3d.cpp",
    "ubwc_a740.cpp",
)


def run(argv: list[str | Path], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run([str(x) for x in argv], check=True, **kwargs)


def common_flags(sdk: Path) -> list[str]:
    return [
        "-target",
        "arm64e-apple-macos27.0",
        "-isysroot",
        str(sdk),
        "-O2",
        "-g",
        "-fPIC",
        "-fstack-protector-strong",
    ]


def build_rust_archive(native: Path, native_src: Path, out_archive: Path) -> None:
    """Build the arm64e NativeMetal Rust archive from the patched sources."""
    tooling = native / "tooling"
    cargo_bin = tooling / "cargo/bin/cargo"
    rustup_home = tooling / "rustup"
    cargo_home = tooling / "cargo"
    if not cargo_bin.is_file():
        raise SystemExit(
            f"missing cargo wrapper: {cargo_bin}\n"
            "expected the Linux tooling cache under deps/native-metal/tooling"
        )
    objcopy = LLVM_BIN / "llvm-objcopy"
    if not objcopy.is_file():
        raise SystemExit(f"missing llvm-objcopy: {objcopy}")
    channel = os.environ.get("X1E_RUST_CHANNEL", "nightly-2026-09-05")
    env = os.environ.copy()
    env.setdefault("RUSTUP_HOME", str(rustup_home))
    env.setdefault("CARGO_HOME", str(cargo_home))
    env["PATH"] = str(cargo_bin.parent) + os.pathsep + env.get("PATH", "")
    env.setdefault("RUSTFLAGS", "-C opt-level=3")
    print(f"==> building Rust archive (native-metal-v2-ffi, arm64e-apple-darwin, {channel})")
    run(
        [
            str(cargo_bin),
            f"+{channel}",
            "build",
            "-p",
            "native-metal-v2-ffi",
            "--release",
            "--target",
            "arm64e-apple-darwin",
            "-Z",
            "build-std=std,panic_unwind",
        ],
        cwd=native_src,
        env=env,
    )
    rust_lib = native_src / "target/arm64e-apple-darwin/release/libnative_metal_v2_ffi.a"
    if not rust_lib.is_file():
        raise SystemExit(f"cargo did not produce {rust_lib}")
    redefine = [
        "--redefine-sym=_pthread_create=_nmb_pac_pthread_create",
        "--redefine-sym=__tlv_atexit=_nmb_pac_tlv_atexit",
        "--redefine-sym=_atexit=_nmb_pac_atexit",
        "--redefine-sym=___cxa_atexit=_nmb_pac_cxa_atexit",
        "--redefine-sym=__dyld_register_func_for_add_image=_nmb_pac_dyld_register_func_for_add_image",
        "--redefine-sym=__Unwind_Backtrace=_nmb_pac_Unwind_Backtrace",
        "--redefine-sym=_dlsym=_nmb_pac_dlsym",
    ]
    run([str(objcopy), *redefine, str(rust_lib), str(out_archive)])


def main() -> None:
    trace_raw = os.environ.get("X1E_PHOTOS_XR_TRACE", "0")
    if trace_raw not in ("0", "1"):
        raise SystemExit("X1E_PHOTOS_XR_TRACE must be 0 or 1")

    parser = argparse.ArgumentParser()
    parser.add_argument("--native-root", type=Path, default=DEFAULT_NATIVE)
    parser.add_argument("--sdk", type=Path, default=DEFAULT_SDK)
    parser.add_argument("--work-dir", type=Path, default=None)
    parser.add_argument("--out-root", type=Path, default=None)
    parser.add_argument(
        "--photos-xr",
        action="store_true",
        help="apply tools/stage4-native-metal/photos/frontend.patch",
    )
    args = parser.parse_args()

    native = args.native_root.resolve()
    native_src = native / "NativeMetal"
    mesa_src = native / "mesa"
    mesa_bld = native / "build-mesa-arm64e"
    if not native_src.is_dir():
        raise SystemExit(f"missing NativeMetal source tree: {native_src}")
    if not mesa_src.is_dir() or not mesa_bld.is_dir():
        raise SystemExit(f"missing Mesa source/build tree under {native}")
    if not CLANG.is_file() or not CLANGXX.is_file():
        raise SystemExit(f"missing clang/clang++ under {LLVM_BIN}")
    if not args.sdk.is_dir():
        raise SystemExit(f"missing macOS SDK: {args.sdk}")

    mode = "photos-xr" if args.photos_xr else "frontend"
    work = (args.work_dir or ROOT / "build/stage4-native-metal" / mode).resolve()
    if work == ROOT or ROOT not in work.parents:
        raise SystemExit(f"refusing to clean work directory outside the repo: {work}")
    if work.exists():
        shutil.rmtree(work)
    obj = work / "obj"
    air = obj / "air"
    pm4 = obj / "pm4"
    photos = obj / "photos"
    air.mkdir(parents=True)
    pm4.mkdir(parents=True)

    print("==> generating AIR, PM4 and frontend sources")
    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/prepare-air-sources.py",
            native_src / "cpp/air-to-nir/src",
            air,
        ]
    )
    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/prepare-pm4-sources.py",
            native_src / "cpp/pm4-a740/src",
            pm4,
        ]
    )
    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/prepare-frontend.py",
            native_src / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm",
            obj / "NativeAdrenoMetalV2.mm",
        ]
    )

    tools = ROOT / "tools/stage4-native-metal"
    for name in HEADERS:
        src = tools / name
        if not src.is_file():
            raise SystemExit(f"missing source header: {src}")
        shutil.copy2(src, obj / name)
    shutil.copy2(tools / "X1EAirDigest.hpp", air / "X1EAirDigest.hpp")

    frontend = obj / "NativeAdrenoMetalV2.mm"
    base_digest = hashlib.sha256(frontend.read_bytes()).hexdigest()
    if args.photos_xr:
        if base_digest != FRONTEND_BASE_SHA256:
            raise SystemExit(
                "frontend snapshot mismatch: Photos XR patch is pinned to "
                f"{FRONTEND_BASE_SHA256}, got {base_digest}. "
                "Review and regenerate photos/frontend.patch before building."
            )
        photos.mkdir(parents=True)
        for name in PHOTOS_HEADERS:
            src = tools / "photos" / name
            if not src.is_file():
                raise SystemExit(f"missing Photos header: {src}")
            shutil.copy2(src, photos / name)
        patch_path = tools / "photos/frontend.patch"
        if not patch_path.is_file():
            raise SystemExit(f"missing Photos XR patch: {patch_path}")
        with patch_path.open("rb") as patch_file:
            run(
                ["patch", "-p1", "--batch", "--forward"],
                cwd=obj,
                stdin=patch_file,
            )

    common = common_flags(args.sdk)
    air_flags = common + [
        "-std=c++20",
        "-DNM_AIR_HAS_MESA=1",
        "-DNDEBUG",
        "-DHAVE_FUNC_ATTRIBUTE_PACKED=1",
        "-DUTIL_ARCH_LITTLE_ENDIAN=1",
        "-DUTIL_ARCH_BIG_ENDIAN=0",
        "-DHAVE_PTHREAD=1",
        "-DHAVE_TIMESPEC_GET=1",
        "-DHAVE_STRUCT_TIMESPEC=1",
        f"-I{air}",
        f"-I{native_src / 'cpp/air-to-nir/include'}",
        f"-I{native_src / 'cpp/air-to-nir/src'}",
        "-isystem",
        str(mesa_src / "include"),
        "-isystem",
        str(mesa_src / "src"),
        "-isystem",
        str(mesa_src / "src/compiler"),
        "-isystem",
        str(mesa_src / "src/compiler/nir"),
        "-isystem",
        str(mesa_src / "src/freedreno"),
        "-isystem",
        str(mesa_src / "src/freedreno/common"),
        "-isystem",
        str(mesa_src / "src/freedreno/ir3"),
        "-isystem",
        str(mesa_bld / "src"),
        "-isystem",
        str(mesa_bld / "src/compiler"),
        "-isystem",
        str(mesa_bld / "src/compiler/nir"),
        "-isystem",
        str(mesa_bld / "src/freedreno"),
        "-isystem",
        str(mesa_bld / "src/freedreno/common"),
        "-isystem",
        str(mesa_bld / "src/freedreno/ir3"),
        "-isystem",
        str(mesa_bld / "src/freedreno/isa"),
        "-isystem",
        str(mesa_bld / "src/util"),
    ]
    pm4_flags = common + [
        "-std=c++20",
        "-DNDEBUG",
        f"-I{native_src / 'schema/include'}",
        f"-I{native_src / 'cpp/pm4-a740/include'}",
        f"-I{native_src / 'cpp/pm4-a740/third_party/mesa-registers'}",
        f"-I{native_src / 'cpp/pm4-a740/third_party/mesa-registers/generated'}",
        f"-I{native_src / 'cpp/pm4-a740/src'}",
    ]
    frontend_flags = common + [
        "-std=c++20",
        f"-DX1E_PHOTOS_XR_TRACE={trace_raw}",
        "-fobjc-arc",
        "-Wno-deprecated-declarations",
        f"-I{obj}",
        f"-I{air}",
        f"-I{native_src / 'objc/NativeAdrenoMetalV2'}",
        f"-I{native_src / 'schema/include'}",
        f"-I{native_src / 'cpp/pm4-a740/include'}",
        f"-I{native_src / 'cpp/air-to-nir/include'}",
        f"-I{tools}",
    ]

    jobs: list[tuple[list[str], Path]] = []
    for name in AIR_UNITS:
        unit = air / name
        if not unit.is_file():
            unit = native_src / "cpp/air-to-nir/src" / name
        jobs.append(
            (
                [str(CLANGXX), *air_flags, "-c", str(unit), "-o", str(obj / f"air_{name[:-4]}.o")],
                obj / f"air_{name[:-4]}.o",
            )
        )
    for name in PM4_UNITS:
        unit = pm4 / name
        if not unit.is_file():
            unit = native_src / "cpp/pm4-a740/src" / name
        jobs.append(
            (
                [str(CLANGXX), *pm4_flags, "-c", str(unit), "-o", str(obj / f"pm4_{name[:-4]}.o")],
                obj / f"pm4_{name[:-4]}.o",
            )
        )
    jobs.append(
        (
            [
                str(CLANG),
                *common,
                "-std=c11",
                "-c",
                str(native_src / "objc/NativeAdrenoMetalV2/RustPacBoundary.c"),
                "-o",
                str(obj / "RustPacBoundary.o"),
            ],
            obj / "RustPacBoundary.o",
        )
    )
    jobs.append(
        (
            [
                str(CLANGXX),
                *frontend_flags,
                "-c",
                "-x",
                "objective-c++",
                str(frontend),
                "-o",
                str(obj / "NativeAdrenoMetalV2.o"),
            ],
            obj / "NativeAdrenoMetalV2.o",
        )
    )

    print(f"==> compiling {len(jobs)} translation units")
    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as pool:
        futures = [pool.submit(run, cmd) for cmd, _ in jobs]
        for future in futures:
            future.result()
    for _, output in jobs:
        if not output.is_file():
            raise SystemExit(f"compiler did not create {output}")

    build_rust_archive(native, native_src, obj / "libnative_metal_v2_ffi_pac.a")

    out_root = (
        args.out_root
        or native
        / ("build-bundle-photos-xr" if args.photos_xr else "build-bundle-linux")
    ).resolve()
    if out_root in (PROJECT, ROOT) or not (
        ROOT in out_root.parents or PROJECT in out_root.parents
    ):
        raise SystemExit(f"refusing to replace output directory outside the repo: {out_root}")
    if out_root.exists():
        shutil.rmtree(out_root)
    bundle = out_root / "NativeAdrenoMetalV2.bundle"
    output = bundle / "Contents/MacOS/NativeAdrenoMetalV2"
    print("==> linking NativeAdrenoMetalV2.bundle")
    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/link-bundle-linux.py",
            "--build-dir",
            work,
            "--mesa-build",
            mesa_bld,
            "--out",
            output,
        ]
    )
    print(f"BUILT_BUNDLE={bundle}")
    print(f"PHOTOS_XR={'1' if args.photos_xr else '0'}")
    print(f"PHOTOS_XR_TRACE={trace_raw}")
    print(f"FRONTEND_BASE_SHA256={base_digest}")


if __name__ == "__main__":
    main()
