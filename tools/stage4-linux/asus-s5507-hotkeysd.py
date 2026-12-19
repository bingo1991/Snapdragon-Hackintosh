#!/usr/bin/env python3
"""ASUS Vivobook S 15 S5507 keyboard backlight and Fn hotkey bridge for Linux.

The S5507 exposes its keyboard at HID 0018:0B05:4543:
  * report 0x36 is the normal HID keyboard report;
  * report 0x37 is Consumer Control;
  * report 0x5A is the ASUS vendor report used by Fn+F4/Fn+F5/Fn+F6.

The udev hwdb rule maps direct F1..F6 presses to standard evdev keys.  This
daemon handles the two things that need access to report 0x5A:
  * keyboard backlight (HID feature report 0x5A, commands BA C5 C4 <0..3>);
  * Fn+F5/Fn+F6 brightness when the vendor report is used.

It uses only the Python standard library and the Linux hidraw/evdev ioctls.
"""

from __future__ import annotations

import errno
import fcntl
import glob
import os
import select
import signal
import struct
import sys
import time
from pathlib import Path

HID_VENDOR = "00000B05"
HID_PRODUCT = "00004543"
HID_BUS = "0018"
HID_ID_LINE = f"HID_ID={HID_BUS}:{HID_VENDOR}:{HID_PRODUCT}"

REPORT_VENDOR = 0x5A
REPORT_SIZE = 64

# HIDIOCSFEATURE(64) / HIDIOCGFEATURE(64), from <linux/hidraw.h>.
_IOC_WRITE = 1
_IOC_READ = 2
HIDIOCSFEATURE_64 = ((_IOC_READ | _IOC_WRITE) << 30) | (REPORT_SIZE << 16) | (ord("H") << 8) | 0x06
HIDIOCGFEATURE_64 = ((_IOC_READ | _IOC_WRITE) << 30) | (REPORT_SIZE << 16) | (ord("H") << 8) | 0x07

EV_KEY = 1
KEY_F13 = 183
KEY_F14 = 184
KEY_BRIGHTNESSDOWN = 224
KEY_BRIGHTNESSUP = 225
KEY_KBDILLUMTOGGLE = 228
INPUT_EVENT_SIZE = 24  # struct input_event on aarch64: timeval(16) + type(2) + code(2) + value(4)

DISPLAY_STATE = Path("/run/asus-s5507-display-brightness")
KEYBOARD_STATE = Path("/run/asus-s5507-keyboard-backlight")

VENDOR_BACKLIGHT = 0xC7
VENDOR_BRIGHTNESS_DOWN = 0x10
VENDOR_BRIGHTNESS_UP = 0x20


def find_hidraw() -> Path | None:
    for sysdir in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
        try:
            uevent = Path(sysdir, "device", "uevent").read_text(errors="replace")
        except OSError:
            continue
        if HID_ID_LINE in uevent.splitlines():
            return Path("/dev", Path(sysdir).name)
    return None


def find_keyboard_event() -> Path | None:
    for sysdir in sorted(glob.glob("/sys/class/input/event*")):
        try:
            uevent = Path(sysdir, "device", "uevent").read_text(errors="replace")
        except OSError:
            continue
        fields = dict(line.split("=", 1) for line in uevent.splitlines() if "=" in line)
        name = fields.get("NAME", "").strip('"')
        if fields.get("PRODUCT") == "18/b05/4543/100" and name.endswith(" Keyboard"):
            return Path("/dev/input", Path(sysdir).name)
    return None


def publish_state(path: Path, value: int) -> None:
    try:
        path.write_text(f"{value}\n")
        os.chmod(path, 0o644)
    except OSError:
        pass


class Controller:
    def __init__(self, path: Path):
        self.path = path
        self.fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
        self.level = 0
        self._initialize()

    def close(self) -> None:
        if self.fd >= 0:
            os.close(self.fd)
            self.fd = -1

    def _get_feature(self) -> bytes:
        buf = bytearray(REPORT_SIZE)
        buf[0] = REPORT_VENDOR
        fcntl.ioctl(self.fd, HIDIOCGFEATURE_64, buf)
        return bytes(buf)

    def _set_feature(self, payload: list[int]) -> None:
        buf = bytearray(REPORT_SIZE)
        buf[: len(payload)] = bytes(payload)
        fcntl.ioctl(self.fd, HIDIOCSFEATURE_64, buf)

    def _initialize(self) -> None:
        last = None
        try:
            reply = self._get_feature()
            if len(reply) >= 5 and reply[:4] == bytes((0x5A, 0xBA, 0xC5, 0xC4)):
                last = reply[4] & 0x03
        except OSError:
            pass

        # S5507-specific initialization from the dedicated Linux hid driver:
        # configure the controller and acknowledge OOBE before accepting
        # brightness writes.
        self._set_feature([0x5A, 0x05, 0x20, 0x31, 0x00, 0x08])
        self._set_feature([0x5A, 0xD0, 0x8F, 0x01])
        self.level = last if last is not None else 0
        self.set_backlight(self.level)
        self._set_feature([0x5A, 0xD0, 0x4E, 0x00])

    def set_backlight(self, level: int, notify: bool = False) -> None:
        level &= 0x03
        self._set_feature([0x5A, 0xBA, 0xC5, 0xC4, level])
        self.level = level
        if notify:
            publish_state(KEYBOARD_STATE, level)

    def cycle_backlight(self) -> None:
        self.set_backlight((self.level + 1) & 0x03, notify=True)


class Backlight:
    def __init__(self, root: Path = Path("/sys/class/backlight")):
        self.path: Path | None = None
        for candidate in sorted(root.glob("*")):
            if (candidate / "brightness").exists() and (candidate / "max_brightness").exists():
                self.path = candidate
                break

    def step(self, direction: int) -> None:
        if not self.path:
            return
        try:
            maximum = max(1, int((self.path / "max_brightness").read_text()))
            current = int((self.path / "brightness").read_text())
            delta = max(1, maximum // 20)
            target = max(0, min(maximum, current + direction * delta))
            if target != current:
                (self.path / "brightness").write_text(f"{target}\n")
                publish_state(DISPLAY_STATE, round(target * 100 / maximum))
        except OSError:
            pass


def vendor_action(controller: Controller, backlight: Backlight, code: int) -> None:
    if code == VENDOR_BACKLIGHT:
        controller.cycle_backlight()
    elif code == VENDOR_BRIGHTNESS_DOWN:
        backlight.step(-1)
    elif code == VENDOR_BRIGHTNESS_UP:
        backlight.step(+1)


def main() -> int:
    stopping = False

    def stop(_signum, _frame):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)

    backlight = Backlight()
    while not stopping:
        hidraw = find_hidraw()
        event = find_keyboard_event()
        if not hidraw or not event:
            time.sleep(1.0)
            continue
        controller = None
        evfd = -1
        try:
            controller = Controller(hidraw)
            evfd = os.open(event, os.O_RDONLY | os.O_NONBLOCK)
            held = set()
            evbuf = bytearray()
            while not stopping:
                readable, _, _ = select.select([controller.fd, evfd], [], [], 1.0)
                if controller.fd in readable:
                    try:
                        report = os.read(controller.fd, 256)
                    except OSError as exc:
                        if exc.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                            report = b""
                        else:
                            raise
                    if len(report) >= 6 and report[0] == REPORT_VENDOR:
                        now = {code for code in report[1:6] if code not in (0, 0xFF)}
                        for code in sorted(now - held):
                            vendor_action(controller, backlight, code)
                        held = now

                if evfd in readable:
                    try:
                        evbuf.extend(os.read(evfd, INPUT_EVENT_SIZE * 16))
                    except OSError as exc:
                        if exc.errno not in (errno.EAGAIN, errno.EWOULDBLOCK):
                            raise
                    while len(evbuf) >= INPUT_EVENT_SIZE:
                        _sec, _usec, etype, code, value = struct.unpack_from("<qqHHi", evbuf, 0)
                        del evbuf[:INPUT_EVENT_SIZE]
                        if etype != EV_KEY or value != 1:
                            continue
                        # The hwdb maps direct F4 to KEY_KBDILLUMTOGGLE and direct
                        # F5/F6 to F13/F14.  The brightness aliases are retained
                        # for systems whose hwdb still maps the standard keys.
                        if code == KEY_KBDILLUMTOGGLE:
                            controller.cycle_backlight()
                        elif code in (KEY_F13, KEY_BRIGHTNESSDOWN):
                            backlight.step(-1)
                        elif code in (KEY_F14, KEY_BRIGHTNESSUP):
                            backlight.step(+1)
        except OSError as exc:
            print(f"asus-s5507-hotkeysd: {hidraw or event}: {exc}", file=sys.stderr, flush=True)
            time.sleep(1.0)
        finally:
            if evfd >= 0:
                os.close(evfd)
            if controller:
                controller.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
