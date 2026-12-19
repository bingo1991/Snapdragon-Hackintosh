#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate built-in display HiDPI overrides for the X1E panels.

The files are placed under /Library/Displays/Contents/Resources/Overrides
on the macOS Data volume.  DisplayProductID-a068 is the APP built-in panel
used by X1EGopDisplay; 756e6b6e is the generic unknown-product fallback.

Example:
  tools/macos/make-display-override.py \
    --machine asus-vivobook-s15 --out build/display-override/asus-vivobook-s15
"""
from __future__ import annotations

import argparse
import plistlib
import struct
from pathlib import Path


MODES = {
    # 2880x1620@120 native panel.  The primary entries produce
    # 1920x1080 / 1600x900 / 1440x810 / 1280x720 / 1152x648 HiDPI
    # ("More Space" through "Larger Text" in System Settings).
    "asus-vivobook-s15": {
        # The ASUS port must not collide with Apple's sealed 0x0610:0xa068
        # MacBook Pro override on the system volume.  X1EGopDisplay publishes
        # 0xa550 for this machine, and only the Data-volume override below is
        # visible to CoreDisplay.
        "product_ids": (0xA550,),
        "primary": [
            (3840, 2160),  # 1920x1080 HiDPI: default "More Space" balance
            (5120, 2880),  # 2560x1440 HiDPI ("More Space")
            (4608, 2592),  # 2304x1296 HiDPI
            (4096, 2304),  # 2048x1152 HiDPI
            (3200, 1800),  # 1600x900 HiDPI
            (3072, 1728),  # 1536x864 HiDPI
            (2880, 1620),  # 1440x810 HiDPI (native panel 2x default)
            (2732, 1536),  # 1366x768 HiDPI (common 16:9-class laptop mode)
            (2560, 1440),  # 1280x720 HiDPI
            (2304, 1296),  # 1152x648 HiDPI
            (2048, 1152),  # 1024x576 HiDPI
            (5760, 3240),  # 2880x1620 HiDPI: maximum sharpness, highest GPU load
        ],
        "extra": [],
    },
    # The upstream Yoga panel remains available for regression builds.
    "lenovo-yoga-slim7x": {
        "product_ids": (0xA068, 0x756E6B6E),
        "primary": [(3840, 2400), (3360, 2100), (2944, 1840), (2560, 1600), (2304, 1440)],
        "extra": [(3584, 2240), (3200, 2000), (2688, 1680), (2048, 1280)],
    },
}


def encode_modes(profile: dict[str, list[tuple[int, int]]]) -> list[bytes]:
    entries = [struct.pack(">II", width, height) for width, height in profile["primary"]]
    entries += [struct.pack(">III", width, height, 1) for width, height in profile["extra"]]
    return entries


def override_plist(product_id: int, modes: list[bytes]) -> bytes:
    document = {
        "DisplayProductID": product_id,
        "DisplayVendorID": 0x0610,
        "DisplayProductName": "Built-in PROLED XDR Display",
        "IOGFlags": 4,
        "display-refresh-rate-policy": struct.pack(">Q", 1),
        "scale-resolutions": modes,
    }
    return plistlib.dumps(document, fmt=plistlib.FMT_XML)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--machine", choices=sorted(MODES), default="asus-vivobook-s15")
    parser.add_argument("--out", type=Path, default=Path("build/display-override"))
    args = parser.parse_args()

    modes = encode_modes(MODES[args.machine])
    out_dir = args.out / "DisplayVendorID-610"
    out_dir.mkdir(parents=True, exist_ok=True)
    for product_id in MODES[args.machine]["product_ids"]:
        content = override_plist(product_id, modes)
        basename = f"DisplayProductID-{product_id:x}"
        (out_dir / basename).write_bytes(content)
        (out_dir / f"{basename}.plist").write_bytes(content)
        print(f"wrote {out_dir / basename} ({len(content)} bytes)")

    logical = [(width // 2, height // 2) for width, height in
               MODES[args.machine]["primary"] + MODES[args.machine]["extra"]]
    print("HiDPI logical modes: " + ", ".join(f"{w}x{h}" for w, h in logical))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
