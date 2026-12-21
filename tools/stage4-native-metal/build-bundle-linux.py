#!/usr/bin/env python3
"""Build NativeAdrenoMetalV2.bundle on Linux from the pinned NativeMetal sources.

The compiler, Mesa, and Rust objects are already present in the Linux-native
``deps/native-metal`` tree.  This script regenerates the Objective-C++ frontend,
optionally applies the upstream Photos Color XR patch to the known-good ASUS
frontend snapshot, compiles it with the macOS SDK, and delegates the final
arm64e bundle link/signature to ``link-bundle-linux.py``.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PROJECT = ROOT.parent
DEFAULT_NATIVE = PROJECT / "deps/native-metal"
DEFAULT_SDK = PROJECT / "xnulinux-dvm/toolchains/sdks/MacOSX26.1.sdk"
LLVM_BIN = Path("/usr/lib/llvm-21/bin")
CLANGXX = LLVM_BIN / "clang++"

# This is the generated frontend that produced the last known-good ASUS
# NativeAdrenoMetalV2.bundle.  Pinning it keeps the Photos patch fail-closed:
# a newer dependency snapshot must be reviewed instead of silently mixing in
# unrelated Metal changes.
FRONTEND_BASE_SHA256 = (
    "049b7e9cbb8d32255ce1d34aef45573f2174c51a983627fa1ab35149a31af9ae"
)


def run(argv: list[str | Path], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run([str(x) for x in argv], check=True, **kwargs)


def main() -> None:
    trace_raw = os.environ.get("X1E_PHOTOS_XR_TRACE", "0")
    if trace_raw not in ("0", "1"):
        raise SystemExit("X1E_PHOTOS_XR_TRACE must be 0 or 1")

    parser = argparse.ArgumentParser()
    parser.add_argument("--native-root", type=Path, default=DEFAULT_NATIVE)
    parser.add_argument("--sdk", type=Path, default=DEFAULT_SDK)
    parser.add_argument(
        "--base-build-dir",
        type=Path,
        default=None,
        help="existing build-bundle directory with obj/NativeAdrenoMetalV2.mm",
    )
    parser.add_argument("--work-dir", type=Path, default=None)
    parser.add_argument("--out-root", type=Path, default=None)
    parser.add_argument(
        "--photos-xr",
        action="store_true",
        help="apply tools/stage4-native-metal/photos/frontend.patch",
    )
    args = parser.parse_args()

    native = args.native_root.resolve()
    base_build = (args.base_build_dir or native / "build-bundle").resolve()
    native_src = native / "NativeMetal"
    base_obj = base_build / "obj"
    base_frontend = base_obj / "NativeAdrenoMetalV2.mm"
    if not base_frontend.is_file():
        raise SystemExit(
            f"missing known-good generated frontend: {base_frontend}\n"
            "Build or restore deps/native-metal/build-bundle/obj/NativeAdrenoMetalV2.mm first"
        )
    base_digest = hashlib.sha256(base_frontend.read_bytes()).hexdigest()

    mode = "photos-xr" if args.photos_xr else "frontend"
    work = (args.work_dir or ROOT / "build/stage4-native-metal" / mode).resolve()
    if work == ROOT or ROOT not in work.parents:
        raise SystemExit(f"refusing to clean work directory outside the repo: {work}")
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    frontend = work / "NativeAdrenoMetalV2.mm"
    shutil.copy2(base_frontend, frontend)

    if args.photos_xr:
        if base_digest != FRONTEND_BASE_SHA256:
            raise SystemExit(
                "frontend snapshot mismatch: Photos XR patch is pinned to "
                f"{FRONTEND_BASE_SHA256}, got {base_digest}. "
                "Review and regenerate photos/frontend.patch before building."
            )
        patch_path = ROOT / "tools/stage4-native-metal/photos/frontend.patch"
        if not patch_path.is_file():
            raise SystemExit(f"missing Photos XR patch: {patch_path}")
        with patch_path.open("rb") as patch_file:
            run(
                ["patch", "-p1", "--batch", "--forward"],
                cwd=work,
                stdin=patch_file,
            )

    npu_header = ROOT / "tools/stage4-native-metal/X1ENpuOffload.hpp"
    if not npu_header.is_file():
        npu_header = base_obj / "X1ENpuOffload.hpp"
    if not npu_header.is_file():
        raise SystemExit("missing X1ENpuOffload.hpp")
    shutil.copy2(npu_header, work / "X1ENpuOffload.hpp")

    if not CLANGXX.is_file():
        raise SystemExit(f"missing clang++: {CLANGXX}")
    if not args.sdk.is_dir():
        raise SystemExit(f"missing macOS SDK: {args.sdk}")

    object_path = work / "NativeAdrenoMetalV2.o"
    run(
        [
            CLANGXX,
            "-target",
            "arm64e-apple-macos27.0",
            "-isysroot",
            args.sdk,
            "-O2",
            "-g",
            "-fPIC",
            "-fstack-protector-strong",
            "-std=c++20",
            f"-DX1E_PHOTOS_XR_TRACE={trace_raw}",
            "-fobjc-arc",
            "-Wno-deprecated-declarations",
            "-I",
            native_src / "objc/NativeAdrenoMetalV2",
            "-I",
            native_src / "schema/include",
            "-I",
            native_src / "cpp/pm4-a740/include",
            "-I",
            native_src / "cpp/air-to-nir/include",
            "-I",
            ROOT / "tools/stage4-native-metal",
            "-c",
            "-x",
            "objective-c++",
            frontend,
            "-o",
            object_path,
        ]
    )

    link_obj = work / "linkbuild/obj"
    link_obj.mkdir(parents=True)
    shutil.copy2(object_path, link_obj / "NativeAdrenoMetalV2.o")
    for name in ("RustPacBoundary.o", "libnative_metal_v2_ffi_pac.a"):
        src = base_obj / name
        if not src.is_file():
            raise SystemExit(f"missing link input: {src}")
        shutil.copy2(src, link_obj / name)
    for pattern in ("air_*.o", "pm4_*.o"):
        matches = sorted(base_obj.glob(pattern))
        if not matches:
            raise SystemExit(f"missing link inputs matching {base_obj / pattern}")
        for src in matches:
            shutil.copy2(src, link_obj / src.name)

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
    run(
        [
            "python3",
            ROOT / "tools/stage4-native-metal/link-bundle-linux.py",
            "--build-dir",
            work / "linkbuild",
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
