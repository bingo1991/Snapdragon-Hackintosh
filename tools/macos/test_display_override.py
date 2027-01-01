#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regression checks for the ASUS built-in display override."""
from __future__ import annotations

import struct
import sys
import tempfile
import unittest
import importlib.util
from pathlib import Path


def load_target():
    path = Path(__file__).with_name("make-display-override.py")
    spec = importlib.util.spec_from_file_location("make_display_override", path)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


class AsusDisplayOverrideTests(unittest.TestCase):
    def test_asus_profile_keeps_supported_three_mode_set(self) -> None:
        target = load_target()
        profile = target.MODES["asus-vivobook-s15"]
        self.assertEqual(profile["primary"], [(2880, 1620), (3200, 1800)])
        self.assertEqual(profile["extra"], [])

        packed = target.encode_modes(profile)
        self.assertEqual(
            [struct.unpack(">II", entry) for entry in packed],
            [(2880, 1620), (3200, 1800)],
        )

    def test_main_writes_only_asus_product_overrides(self) -> None:
        target = load_target()
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)
            old_argv = sys.argv
            try:
                sys.argv = [
                    "make-display-override.py",
                    "--machine",
                    "asus-vivobook-s15",
                    "--out",
                    str(output),
                ]
                self.assertEqual(target.main(), 0)
            finally:
                sys.argv = old_argv

            files = sorted(p.name for p in (output / "DisplayVendorID-610").iterdir())
            self.assertEqual(
                files,
                [
                    "DisplayProductID-756e6b6e",
                    "DisplayProductID-756e6b6e.plist",
                    "DisplayProductID-a550",
                    "DisplayProductID-a550.plist",
                ],
            )


if __name__ == "__main__":
    unittest.main()
