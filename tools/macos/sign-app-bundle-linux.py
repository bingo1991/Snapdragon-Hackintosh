#!/usr/bin/env python3
"""Seal an arm64 macOS app bundle with an ad-hoc CodeDirectory on Linux."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import plistlib
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
HELPER_PATH = ROOT / "tools/stage4-native-metal/link-bundle-linux.py"


def load_helper():
    spec = importlib.util.spec_from_file_location("x1e_bundle_signer", HELPER_PATH)
    if spec is None or spec.loader is None:
        raise SystemExit(f"cannot load {HELPER_PATH}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--app", required=True, type=Path)
    args = parser.parse_args()
    app = args.app.resolve()
    contents = app / "Contents"
    info_path = contents / "Info.plist"
    info = plistlib.loads(info_path.read_bytes())
    executable_name = info["CFBundleExecutable"]
    identifier = info["CFBundleIdentifier"]
    executable = contents / "MacOS" / executable_name
    if not executable.is_file():
        raise SystemExit(f"missing executable: {executable}")

    helpers = load_helper()
    code_resources = contents / "_CodeSignature" / "CodeResources"
    code_resources.parent.mkdir(parents=True, exist_ok=True)
    document = plistlib.loads(helpers.EMPTY_CODE_RESOURCES.encode("utf-8"))
    resources = contents / "Resources"
    if resources.is_dir():
        for path in sorted(p for p in resources.rglob("*") if p.is_file()):
            relative = "Resources/" + path.relative_to(resources).as_posix()
            data = path.read_bytes()
            document["files"][relative] = {"hash": hashlib.sha1(data).digest()}
            document["files2"][relative] = {"hash2": hashlib.sha256(data).digest()}
    code_resources.write_bytes(plistlib.dumps(document, fmt=plistlib.FMT_XML, sort_keys=True))

    cdhash = helpers.refresh_adhoc_bundle_signature(
        executable, info_path, code_resources, identifier=identifier
    )
    checked = helpers.verify_adhoc_bundle_signature(executable, info_path, code_resources)
    if checked != cdhash:
        raise SystemExit(f"signature verification mismatch: {checked} != {cdhash}")
    print(f"signed {app}")
    print(f"identifier={identifier}")
    print(f"cdhash={cdhash}")


if __name__ == "__main__":
    main()
