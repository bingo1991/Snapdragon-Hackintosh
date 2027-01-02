#!/usr/bin/env python3
"""Enforce the ASUS p16-primary / p17-verification partition contract.

The check is read-only and never prints UUID values. It verifies:

* the internal menu keeps Windows first/default, Ubuntu second, p16 primary
  third and p17 verification fourth;
* only the p17 entry selects the archived `.adt.2` payload (`adt=2`);
* p16 and p17 use disjoint APFS container, System and Data identifiers;
* when supplied, each ADT contains the matching System/Data UUID strings.
"""

from __future__ import annotations

import argparse
import re
import sys
import tomllib
from pathlib import Path


UUID_RE = re.compile(r"^[0-9A-F]{8}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{12}$")


def read_env(path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        values[key.strip()] = value.strip().strip('"').strip("'")
    return values


def identifiers(env: dict[str, str], label: str) -> dict[str, str]:
    result = {}
    for key in ("X1E_APFS_CONTAINER_UUID", "X1E_ROOT_UUID", "X1E_BOOT_UUID"):
        value = env.get(key, "").upper()
        if not UUID_RE.fullmatch(value):
            raise ValueError(f"{label}: {key} is missing or not a UUID")
        result[key] = value
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--config",
        type=Path,
        default=Path(__file__).resolve().parents[1]
        / "config/unixnu-asus-vivobook-s15-nvme.toml",
    )
    parser.add_argument("--primary-env", type=Path, required=True)
    parser.add_argument("--verification-env", type=Path, required=True)
    parser.add_argument("--primary-adt", type=Path)
    parser.add_argument("--verification-adt", type=Path)
    args = parser.parse_args()

    try:
        config = tomllib.loads(args.config.read_text(encoding="utf-8"))
        primary = identifiers(read_env(args.primary_env), "primary")
        verification = identifiers(read_env(args.verification_env), "verification")
    except (OSError, tomllib.TOMLDecodeError, ValueError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 2

    failures: list[str] = []
    if config.get("boot", {}).get("default") != "windows":
        failures.append("Windows must remain the default entry")
    entries = config.get("entry", [])
    expected = ["windows", "ubuntu", "macos", "macos-verify"]
    actual = [entry.get("id") for entry in entries[: len(expected)]]
    if actual != expected:
        failures.append(f"menu order must begin {expected}, got {actual}")

    by_id = {entry.get("id"): entry for entry in entries}
    primary_args = str(by_id.get("macos", {}).get("args", ""))
    verification_args = str(by_id.get("macos-verify", {}).get("args", ""))
    if "adt=2" in primary_args:
        failures.append("p16 primary must use Payloads/kc-x1e.macho.adt, not adt=2")
    if not re.search(r"(?:^|\s)adt=2(?:\s|$)", verification_args):
        failures.append("p17 verification must select .adt.2 with adt=2")

    for key in primary:
        if primary[key] == verification[key]:
            failures.append(f"p16 and p17 share {key}")
    if set(primary.values()) & set(verification.values()):
        failures.append("primary and verification APFS UUID families overlap")

    for label, env, adt_path in (
        ("primary", primary, args.primary_adt),
        ("verification", verification, args.verification_adt),
    ):
        if adt_path is None:
            continue
        try:
            adt = adt_path.read_bytes()
        except OSError as exc:
            failures.append(f"{label} ADT unreadable: {exc}")
            continue
        for key in ("X1E_ROOT_UUID", "X1E_BOOT_UUID"):
            if env[key].encode("ascii") not in adt:
                failures.append(f"{label} ADT does not match {key} from its environment")

    if failures:
        for failure in failures:
            print(f"FAIL: {failure}")
        return 1
    print("PASS: ASUS p16 primary / p17 verification dual-target contract")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
