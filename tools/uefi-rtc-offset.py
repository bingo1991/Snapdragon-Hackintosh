#!/usr/bin/env python3
"""Read the Qualcomm UEFI RTCInfo offset_gps variable for diagnostics.

The offset can be rewritten by firmware when the PMIC RTC counter is reset.
Do not bake this observation into a persistent unixnu.toml boot argument;
the kernel reads the live SDAM 0x72 offset when x1e-rtc-offset is absent.
"""
from __future__ import annotations

import argparse
import glob
import struct
import sys
from pathlib import Path

GUID = "882f8c2b-9646-435f-8de5-f208ff80c1bd"
GPS_TO_UNIX = 315964800


def find_variable(path: Path | None) -> Path:
    if path:
        return path
    matches = glob.glob(f"/sys/firmware/efi/efivars/RTCInfo-{GUID}")
    if not matches:
        raise SystemExit("RTCInfo EFI variable not found under /sys/firmware/efi/efivars")
    return Path(matches[0])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--efivar", type=Path, help="path to RTCInfo efivar file")
    args = parser.parse_args()
    data = find_variable(args.efivar).read_bytes()
    if len(data) != 16:
        raise SystemExit(f"unexpected RTCInfo efivar size {len(data)} (expected 16: 4 attributes + 12 data)")
    offset_gps = struct.unpack_from("<I", data, 4)[0]
    offset_unix = (offset_gps + GPS_TO_UNIX) & 0xFFFFFFFF
    print(f"RTCInfo offset_gps={offset_gps} unix_offset={offset_unix}")
    print("diagnostic-only: do not persist this value in unixnu.toml")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
