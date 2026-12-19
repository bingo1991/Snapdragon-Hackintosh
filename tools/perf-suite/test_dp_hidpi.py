import argparse
import copy
import plistlib
import re
import struct
import unittest
from pathlib import Path


PRIMARY = (1920, 1680, 1600, 1440, 1280)
EXTRA = (1792, 1472, 1344, 1152, 1024)
IDENTITY = re.compile(r"external=\d+ vendor=(?:0|f33) model=bc5a uuid=44726F69-6456-4D00-0000-000001010125")
MODE = re.compile(r"mode (\d+)x(\d+) backing=(\d+)x(\d+) hz=([0-9.]+) gui=([01]) hidpi=([01])")


def fits_slot(width, height, stride):
    return (1280 <= width <= 4096 and height <= 2560 and width * 5 == height * 8
            and width * 4 <= stride <= 0xffff and stride * height <= 48 << 20)


def validate_overrides(files):
    paths = {f"DisplayVendorID-{vendor:x}/DisplayProductID-bc5a{suffix}": vendor
             for vendor in (0, 0xf33) for suffix in ("", ".plist")}
    if files.keys() != paths.keys():
        raise ValueError("Unexpected override paths")
    for path, vendor in paths.items():
        settings = files[path]
        if (settings["DisplayVendorID"], settings["DisplayProductID"]) != (vendor, 0xbc5a):
            raise ValueError(f"Incorrect display identity in {path}")
        if settings["display-refresh-rate-policy"] != struct.pack(">Q", 1):
            raise ValueError(f"Incorrect refresh policy in {path}")
        sizes = settings["scale-resolutions"]
        if len(sizes) != len(PRIMARY + EXTRA):
            raise ValueError(f"Unexpected mode count in {path}")
        for logical, entry in zip(PRIMARY + EXTRA, sizes):
            width, height = struct.unpack(">II", entry[:8])
            flags = b"" if logical in PRIMARY else struct.pack(">I", 1)
            if width != 2 * logical or entry[8:] != flags or not fits_slot(width, height, (width * 4 + 4095) & ~4095):
                raise ValueError(f"Invalid 2x mode for {logical} in {path}")


def validate_modes(text, rates):
    found = set()
    expected = {(width, rate) for width in PRIMARY + EXTRA for rate in rates}
    external = False
    for line in text.splitlines():
        if line.startswith("external="):
            external = bool(IDENTITY.fullmatch(line))
        match = MODE.fullmatch(line)
        if not external or not match:
            continue
        width, height, pixels, rows = map(int, match.groups()[:4])
        hz = float(match[5])
        if (match[6] == match[7] == "1" and pixels == 2 * width and rows == 2 * height
                and fits_slot(pixels, rows, pixels * 4)):
            found.update((width, rate) for rate in rates if abs(hz - rate) < 0.5)
    if expected - found:
        raise ValueError(f"Missing usable external 2x modes: {sorted(expected - found)}")


class HiDPITest(unittest.TestCase):
    records = Path(__file__).resolve().parents[2] / "research/2026-12-13-x1e-547-display"
    plist_path = records / "hidpi-overrides.plist"
    log_path = records / "hidpi-reconnect.log"
    rates = (144,)

    @classmethod
    def setUpClass(cls):
        cls.files = plistlib.loads(cls.plist_path.read_bytes())
        cls.log = cls.log_path.read_text(encoding="utf-8")

    def test_saved_plist(self):
        validate_overrides(self.files)

    def test_saved_modes(self):
        validate_modes(self.log, self.rates)

    def test_recorded_preview_scanout(self):
        for width in (1600, 1920):
            height = width * 5 // 8
            report = (self.records / f"preview-{width}.log").read_text()
            hardware = (self.records / f"preview-{width}-hardware.log").read_text()
            self.assertIn(f"applied {width}x{height} backing={2 * width}x{2 * height} hz=144.0000 gui=1 hidpi=1", report)
            self.assertIn("restore=0", report.splitlines())
            self.assertRegex(hardware, r"builtin=1 .*pixels=2944x1840 hz=90\.0000")
            line = next(row for row in hardware.splitlines() if row.startswith("vig3: "))
            registers = {int(key, 16): int(value, 16) for key, value in re.findall(r"(\w+)=(\w+)", line)}
            self.assertEqual(registers[0x00], (height * 2 << 16) | width)
            self.assertEqual(registers[0x04], (height * 2 << 16) | (width * 2))
            self.assertEqual(registers[0x08], width)
            self.assertEqual(registers[0x0c], (1600 << 16) | 1280)
            self.assertEqual(registers[0x10], 1280)
            self.assertIn(registers[0x14], range(0x20000000, 0x2c000000, 48 << 20))
            self.assertTrue(fits_slot(width * 2, height * 2, registers[0x24]))
            self.assertIn('"X1EExternalFetch" = Yes', hardware)
            self.assertIn('"X1EExternalLatchTimeouts" = 0', hardware)

    def test_reject_internal_or_partial_override(self):
        for bad_path in (None, "DisplayVendorID-610/DisplayProductID-756e6b6e"):
            files = self.files.copy()
            item = files.pop("DisplayVendorID-0/DisplayProductID-bc5a")
            if bad_path:
                files[bad_path] = item
            with self.assertRaises(ValueError):
                validate_overrides(files)

    def test_reject_wrong_identity_format_or_geometry(self):
        for key, value in (("DisplayVendorID", 0x610), ("DisplayProductID", 0x756e6b6e),
                           ("display-refresh-rate-policy", struct.pack("<Q", 1))):
            files = copy.deepcopy(self.files)
            next(iter(files.values()))[key] = value
            with self.assertRaises(ValueError):
                validate_overrides(files)
        for bad in (struct.pack("<II", 3840, 2400), struct.pack(">III", 3840, 2400, 1),
                    struct.pack(">II", 3840, 2160), struct.pack(">II", 1920, 1200)):
            files = copy.deepcopy(self.files)
            next(iter(files.values()))["scale-resolutions"][0] = bad
            with self.assertRaises(ValueError):
                validate_overrides(files)

    def test_dpu_slot_boundaries(self):
        self.assertTrue(fits_slot(1280, 800, 5120))
        self.assertTrue(fits_slot(4096, 2560, 16384))
        for geometry in ((1264, 790, 5120), (4112, 2570, 16640), (4096, 2560, 20480),
                         (3200, 2000, 12799), (3200, 1800, 12800), (1280, 800, 65536)):
            self.assertFalse(fits_slot(*geometry))

    def test_reject_false_positives(self):
        for source, replacement in (("model=bc5a", "model=756e6b6e"), ("001010125", "00B800730"),
                                    ("3200x2000", "1600x1000"), ("3200x2000", "3200x1999"),
                                    ("gui=1", "gui=0"), ("hidpi=1", "hidpi=0")):
            with self.assertRaises(ValueError):
                validate_modes(self.log.replace(source, replacement), self.rates)
        with self.assertRaises(ValueError):
            validate_modes(re.sub(r"hz=[0-9.]+", "hz=90.0000", self.log), self.rates)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="离线核对 dp-hidpi --dump 和 --list 的输出，不连接靶机。")
    parser.add_argument("plist", type=Path, nargs="?", default=HiDPITest.plist_path)
    parser.add_argument("log", type=Path, nargs="?", default=HiDPITest.log_path)
    parser.add_argument("--rates", type=int, choices=(60, 120, 144), nargs="+", default=[144])
    options = parser.parse_args()
    HiDPITest.plist_path = options.plist
    HiDPITest.log_path = options.log
    HiDPITest.rates = options.rates
    unittest.main(argv=[__file__], verbosity=2)
