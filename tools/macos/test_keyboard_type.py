#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regression checks for the ASUS keyboard-type preference seed."""
from __future__ import annotations

import plistlib
import unittest

import importlib.util
from pathlib import Path


def load_module():
    path = Path(__file__).with_name("make-keyboard-type.py")
    spec = importlib.util.spec_from_file_location("make_keyboard_type", path)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


class KeyboardTypeTests(unittest.TestCase):
    def test_all_current_keyboard_products_have_generic_entries(self) -> None:
        target = load_module()
        values = target.keyboard_types()
        for product, vendor, _ in target.KEYBOARDS:
            self.assertEqual(values[f"{product}-{vendor}-0"], 40)
            self.assertEqual(values[f"{vendor}-{product}-0"], 40)
        self.assertEqual(values["0-0-0"], 40)

    def test_generated_plist_is_stable_binary_plist(self) -> None:
        target = load_module()
        first = target.keyboard_type_plist()
        second = target.keyboard_type_plist()
        self.assertEqual(first, second)
        self.assertTrue(first.startswith(b"bplist00"))
        decoded = plistlib.loads(first)
        self.assertEqual(decoded, {"keyboardtype": target.keyboard_types()})
        self.assertEqual(
            plistlib.loads(target.setup_assistant_plist()),
            {"SKASkip": True},
        )


if __name__ == "__main__":
    unittest.main()
