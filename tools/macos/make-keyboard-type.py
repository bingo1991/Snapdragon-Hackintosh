#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate the ASUS S15 keyboard-type preference without losing physical IDs.

KeyboardSetupAssistant keys are `productID-vendorID-countryCode`.  KSA writes
both the generic country-0 answer and the current HID country code.  The ASUS
keyboard and trackpad had those entries, but two Rapoo 2.4G HID products were
missing, so KSA treated the Rapoo receiver as a new keyboard on every boot.
"""
from __future__ import annotations

import argparse
import plistlib
from pathlib import Path


# (product ID, vendor ID, short description)
KEYBOARDS = (
    (17731, 2821, "ASUS Vivobook S15 internal I2C HID keyboard"),
    (2, 1452, "ASUS internal precision touchpad"),
    (4104, 9390, "Rapoo 2.4G wireless composite device"),
    (6267, 9390, "Rapoo 2.4G wireless composite device"),
)

# KSA has written both forward and reversed pairs during discovery on this
# machine.  Keeping both is harmless and avoids depending on which discovery
# path created the service that triggered the assistant.
COUNTRY_CODES = (0, 33)
ANSI = 40


def keyboard_types() -> dict[str, int]:
    entries: dict[str, int] = {"0-0-0": ANSI}
    for product, vendor, _ in KEYBOARDS:
        for country in COUNTRY_CODES:
            entries[f"{product}-{vendor}-{country}"] = ANSI
            entries[f"{vendor}-{product}-{country}"] = ANSI
    return dict(sorted(entries.items()))


def keyboard_type_plist() -> bytes:
    return plistlib.dumps(
        {"keyboardtype": keyboard_types()},
        fmt=plistlib.FMT_BINARY,
        sort_keys=True,
    )


def setup_assistant_plist() -> bytes:
    return plistlib.dumps(
        {"SKASkip": True},
        fmt=plistlib.FMT_BINARY,
        sort_keys=True,
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out-dir", required=True, type=Path)
    args = parser.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    keyboard = args.out_dir / "com.apple.keyboardtype.plist"
    setup = args.out_dir / "com.apple.KeyboardSetupAssistant.plist"
    keyboard.write_bytes(keyboard_type_plist())
    setup.write_bytes(setup_assistant_plist())
    print(f"wrote {keyboard} ({keyboard.stat().st_size} bytes)")
    print(f"wrote {setup} ({setup.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
