#!/usr/bin/env python3
"""Reject UniXNU boot entries whose kernel command line exceeds 1000 bytes."""
from __future__ import annotations

import argparse
import sys
import tomllib
from pathlib import Path


MAX_BYTES = 1000


def command_line(entry: dict) -> str:
    value = entry.get("args", entry.get("kernel_args", ""))
    if isinstance(value, str):
        return value
    if isinstance(value, list) and all(isinstance(item, str) for item in value):
        return " ".join(value)
    raise ValueError("args must be a string or a string array")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path)
    args = parser.parse_args()

    try:
        document = tomllib.loads(args.config.read_text(encoding="utf-8"))
    except (OSError, tomllib.TOMLDecodeError) as exc:
        print(f"{args.config}: {exc}", file=sys.stderr)
        return 2

    failed = False
    for index, entry in enumerate(document.get("entry", []), start=1):
        if not isinstance(entry, dict):
            continue
        name = entry.get("id", f"entry-{index}")
        try:
            line = command_line(entry)
        except ValueError as exc:
            print(f"FAIL {args.config}: {name}: {exc}", file=sys.stderr)
            failed = True
            continue
        length = len(line.encode("utf-8"))
        status = "OK" if length <= MAX_BYTES else "FAIL"
        print(f"{status} {name}: {length} bytes (limit {MAX_BYTES})")
        failed |= length > MAX_BYTES
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
