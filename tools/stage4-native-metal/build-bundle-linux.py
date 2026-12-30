#!/usr/bin/env python3
"""Build NativeAdrenoMetalV2.bundle on Linux from the NativeMetal source tree.

Regenerates the upstream AIR, PM4 and Objective-C++ frontend sources from the
merged NativeMetal tree (including the AIR compiler pool, pack shader cache,
dynamic threadgroup specialization, A740 blit/UCHE and upstream
NativeMetal-x1e-fix-* source patches), rebuilds the arm64e
native-metal-v2-ffi Rust archive from the patched sources via the Linux Rust
toolchain, compiles the C/C++/ObjC++ units with the Linux arm64e-capable clang
and links the final arm64e bundle with the pinned Mesa static archives via
link-bundle-linux.py.

By default the pinned NativeMetal commit is exported into the build directory
and the complete v59/compat/fix/weather patch stack is applied there, leaving
the dependency checkout untouched. Mesa receives any missing ir3/loop-fmad
patch in place, and its static libraries are rebuilt with ninja when needed.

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
    "caf844bf09ed9e04b801026d4201f5a347a7a994f93e3d62b8df3c04ac3e96db"
)

HEADERS = (
    "X1EMetalPackCache.hpp",
    "X1EAirCompilerPool.hpp",
    "X1ENpuOffload.hpp",
    "X1EMpsGraphNpuCompiler.hpp",
    "X1EMpsGraphNpuProfile.hpp",
    "X1ESurfaceFence.hpp",
    "X1EThreadgroup.hpp",
    "X1EMipWrite.hpp",
    "X1EFreeWakeup.hpp",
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
MESA_NINJA_TARGETS = (
    "src/c11/impl/libmesa_util_c11.a",
    "src/compiler/isaspec/libisaspec.a",
    "src/compiler/libcompiler.a",
    "src/compiler/nir/libnir.a",
    "src/freedreno/common/libfreedreno_common.a",
    "src/freedreno/ir3/libfreedreno_ir3.a",
    "src/freedreno/isa/libir3decode.a",
    "src/freedreno/isa/libir3encode.a",
    "src/util/blake3/libblake3.a",
    "src/util/libmesa_util.a",
    "src/util/libmesa_util_simd.a",
)
NATIVE_METAL_COMMIT = "f884d7ea60213e366d6b3da4d3427ac151b41ad2"


def run(argv: list[str | Path], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run([str(x) for x in argv], check=True, **kwargs)


def patch_state(tree: Path, patch: Path, reverse: bool) -> bool:
    cmd = ["git", "-C", str(tree), "apply", "--check"]
    if reverse:
        cmd.append("--reverse")
    cmd.append(str(patch))
    return subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def apply_patch_series(tree: Path, patches: list[Path], label: str) -> None:
    for patch in patches:
        if not patch.is_file():
            raise SystemExit(f"missing {label} patch: {patch}")
        print(f"==> applying {label} patch: {patch.name}")
        run(["git", "-C", str(tree), "apply", "--whitespace=nowarn", str(patch)])


def export_patched_native_source(native_src: Path, work: Path) -> Path:
    if not (native_src / ".git").exists():
        raise SystemExit(
            f"{native_src} must be a git checkout containing {NATIVE_METAL_COMMIT}; "
            "pass --no-apply-patches to build from an already prepared tree"
        )
    probe = subprocess.run(
        ["git", "-C", str(native_src), "cat-file", "-e", f"{NATIVE_METAL_COMMIT}^{{commit}}"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    if probe.returncode != 0:
        raise SystemExit(
            f"{native_src} does not contain NativeMetal commit {NATIVE_METAL_COMMIT}; "
            "fetch that pinned commit or pass --no-apply-patches"
        )
    dest = work / "NativeMetal"
    dest.mkdir(parents=True)
    archive = subprocess.Popen(
        ["git", "-C", str(native_src), "archive", NATIVE_METAL_COMMIT],
        stdout=subprocess.PIPE,
    )
    assert archive.stdout is not None
    extract = subprocess.Popen(["tar", "-x", "-C", str(dest)], stdin=archive.stdout)
    archive.stdout.close()
    extract_rc = extract.wait()
    archive_rc = archive.wait()
    if extract_rc != 0 or archive_rc != 0:
        raise SystemExit("failed to export clean NativeMetal source tree")

    patches = ROOT / "tools/stage4-native-metal/patches"
    native_series = [
        patches / "NativeMetal-x1e-v59.patch",
        patches / "NativeMetal-x1e-compat.patch",
        *sorted(patches.glob("NativeMetal-x1e-fix-*.patch")),
        patches / "NativeMetal-x1e-weather-depth-mips.patch",
    ]
    apply_patch_series(dest, native_series, "NativeMetal")
    return dest


def prepare_mesa_source(mesa_src: Path, mesa_bld: Path) -> None:
    patches = ROOT / "tools/stage4-native-metal/patches"
    ir3 = patches / "mesa-85fda3b-x1e-ir3.patch"
    loop_fmad = patches / "mesa-85fda3b-loop-fmad.patch"
    for patch in (ir3, loop_fmad):
        if not patch.is_file():
            raise SystemExit(f"missing Mesa patch: {patch}")
    if patch_state(mesa_src, loop_fmad, reverse=True):
        return
    changed = False
    if not patch_state(mesa_src, ir3, reverse=True):
        if not patch_state(mesa_src, ir3, reverse=False):
            raise SystemExit(f"Mesa source tree is not the pinned 85fda3b tree: {mesa_src}")
        print(f"==> applying Mesa patch: {ir3.name}")
        run(["git", "-C", str(mesa_src), "apply", "--whitespace=nowarn", str(ir3)])
        changed = True
    if not patch_state(mesa_src, loop_fmad, reverse=False):
        raise SystemExit(f"Mesa loop-fmad patch does not apply to {mesa_src}")
    print(f"==> applying Mesa patch: {loop_fmad.name}")
    run(["git", "-C", str(mesa_src), "apply", "--whitespace=nowarn", str(loop_fmad)])
    changed = True
    if changed:
        if shutil.which("ninja") is None:
            raise SystemExit("Mesa source changed but ninja is not installed")
        if not (mesa_bld / "build.ninja").is_file():
            raise SystemExit(f"Mesa source changed but {mesa_bld}/build.ninja is missing")
        print("==> rebuilding Mesa static archives after source patches")
        run(["ninja", "-C", str(mesa_bld), *MESA_NINJA_TARGETS])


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
        "--no-apply-patches",
        action="store_true",
        help="require the dependency source trees to be prepared already",
    )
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
    if args.no_apply_patches:
        compile_src = native_src
    else:
        compile_src = export_patched_native_source(native_src, work)
        prepare_mesa_source(mesa_src, mesa_bld)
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
            compile_src / "cpp/air-to-nir/src",
            air,
        ]
    )
    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/prepare-pm4-sources.py",
            compile_src / "cpp/pm4-a740/src",
            pm4,
        ]
    )
    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/prepare-frontend.py",
            compile_src / "objc/NativeAdrenoMetalV2/NativeAdrenoMetalV2.mm",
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
        f"-I{compile_src / 'cpp/air-to-nir/include'}",
        f"-I{compile_src / 'cpp/air-to-nir/src'}",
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
        f"-I{compile_src / 'schema/include'}",
        f"-I{compile_src / 'cpp/pm4-a740/include'}",
        f"-I{compile_src / 'cpp/pm4-a740/third_party/mesa-registers'}",
        f"-I{compile_src / 'cpp/pm4-a740/third_party/mesa-registers/generated'}",
        f"-I{compile_src / 'cpp/pm4-a740/src'}",
    ]
    frontend_flags = common + [
        "-std=c++20",
        f"-DX1E_PHOTOS_XR_TRACE={trace_raw}",
        "-fobjc-arc",
        "-Wno-deprecated-declarations",
        f"-I{obj}",
        f"-I{air}",
        f"-I{compile_src / 'objc/NativeAdrenoMetalV2'}",
        f"-I{compile_src / 'schema/include'}",
        f"-I{compile_src / 'cpp/pm4-a740/include'}",
        f"-I{compile_src / 'cpp/air-to-nir/include'}",
        f"-I{tools}",
    ]

    jobs: list[tuple[list[str], Path]] = []
    for name in AIR_UNITS:
        unit = air / name
        if not unit.is_file():
            unit = compile_src / "cpp/air-to-nir/src" / name
        jobs.append(
            (
                [str(CLANGXX), *air_flags, "-c", str(unit), "-o", str(obj / f"air_{name[:-4]}.o")],
                obj / f"air_{name[:-4]}.o",
            )
        )
    for name in PM4_UNITS:
        unit = pm4 / name
        if not unit.is_file():
            unit = compile_src / "cpp/pm4-a740/src" / name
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
                str(compile_src / "objc/NativeAdrenoMetalV2/RustPacBoundary.c"),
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

    build_rust_archive(native, compile_src, obj / "libnative_metal_v2_ffi_pac.a")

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
