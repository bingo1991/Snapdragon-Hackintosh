#!/usr/bin/env python3
"""Host-side tests for tools/stage5-bt/x1e-bluetooth-boot.sh.

The boot script runs on macOS against launchd, but its handoff logic can be
exercised on Linux with stub launchctl/sysctl commands.  These tests cover the
2027-01-01 P0-02 failure modes: stock job still owning com.apple.BlueTool,
listener activation rejection, and bluetoothd never opening /dev/cu.BLTH.
"""
from __future__ import annotations

import json
import os
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "stage5-bt" / "x1e-bluetooth-boot.sh"

LAUNCHCTL_STUB = r'''#!{python}
import json, os, sys
p = os.environ["BT_TEST_STATE"]
st = json.load(open(p))
args = sys.argv[1:]
st["calls"].append(args)

def save():
    json.dump(st, open(p, "w"))

def is_stock(plist):
    return plist.endswith("com.apple.BlueTool.plist")

def is_fake(plist):
    return plist.endswith("org.x1e.bluetool.plist")

def is_bt(plist):
    return plist.endswith("com.apple.bluetoothd.plist")

if not args:
    sys.exit(2)
cmd = args[0]
if cmd == "print":
    job = args[1]
    if job == "system/com.apple.BlueTool":
        if st["stock_loaded"]:
            print("system/com.apple.BlueTool = {{")
            print("\\tstate = running")
            print("\\tpath = /System/Library/LaunchDaemons/com.apple.BlueTool.plist")
            print("\\tpid = 42")
            sys.exit(0)
        sys.exit(1)
    if job == "system/org.x1e.bluetool":
        if st["listener_fail"] and st["fake_loaded"]:
            st["fake_prints"] += 1
            if st["fake_prints"] >= 2:
                st["fake_loaded"] = False
            save()
            sys.exit(1 if not st["fake_loaded"] else 0)
        if st["fake_loaded"]:
            print("system/org.x1e.bluetool = {{")
            print("\\tstate = running")
            print("\\tpid = %d" % st["fake_pid"])
            sys.exit(0)
        sys.exit(1)
    if job == "system/com.apple.bluetoothd":
        if st["bt_loaded"]:
            print("system/com.apple.bluetoothd = {{")
            print("\\tstate = running")
            print("\\tpid = 7")
            sys.exit(0)
        sys.exit(1)
    sys.exit(1)
if cmd in ("disable", "enable"):
    save()
    sys.exit(0)
if cmd == "bootout":
    target = args[-1]
    if is_stock(target) or target == "system/com.apple.BlueTool":
        if not st["stock_bootout_fail"]:
            st["stock_loaded"] = False
        save()
        sys.exit(0 if not st["stock_bootout_fail"] else 1)
    if is_fake(target) or target == "system/org.x1e.bluetool":
        st["fake_loaded"] = False
        save()
        sys.exit(0)
    if is_bt(target) or target == "system/com.apple.bluetoothd":
        st["bt_loaded"] = False
        save()
        sys.exit(0)
    sys.exit(0)
if cmd == "bootstrap":
    plist = args[-1]
    if is_fake(plist):
        st["fake_loaded"] = True
        st["fake_pid"] = int(st["fake_pid"]) + 1
        st["fake_prints"] = 0
    elif is_stock(plist):
        st["stock_loaded"] = True
    elif is_bt(plist):
        st["bt_loaded"] = True
    save()
    sys.exit(0)
if cmd == "kickstart":
    if args[-1] == "system/com.apple.bluetoothd":
        st["bt_loaded"] = True
        if st["fake_loaded"] and not st["tty_fail"] and not st["stock_loaded"]:
            st["tty_open"] = 1
        save()
    sys.exit(0)
save()
sys.exit(0)
'''

SYSCTL_STUB = r'''#!{python}
import json, os, sys
st = json.load(open(os.environ["BT_TEST_STATE"]))
if not st["kernel_ready"]:
    print("mode=4 status=1 err=-1 loopback=0 baud=0 radio=0")
    print("tty: node=1 open=0 boot=0 gen=0 opens=0 closes=0")
else:
    print("mode=4 status=2 err=0 loopback=0 baud=3000000 radio=1")
    print("tty: node=1 open=%d boot=0 gen=1 opens=1 closes=0" % st["tty_open"])
sys.exit(0)
'''


def write_exec(path: Path, text: str) -> None:
    path.write_text(text, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


class BluetoothBootTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory(prefix="bt-boot-test.")
        self.dir = Path(self.tmp.name)
        self.state_path = self.dir / "state.json"
        self.stock_blue = self.dir / "com.apple.BlueTool.plist"
        self.stock_bt = self.dir / "com.apple.bluetoothd.plist"
        self.fake = self.dir / "org.x1e.bluetool.plist"
        self.legacy = self.dir / "legacy-org.x1e.bluetool.plist"
        self.bootstrap = self.dir / "bootstrap-org.x1e.bluetool.plist"
        for p in (self.stock_blue, self.stock_bt, self.fake):
            p.write_text("plist\n", encoding="utf-8")
        self.launchctl = self.dir / "launchctl"
        self.sysctl = self.dir / "sysctl"
        self.sleep = self.dir / "sleep"
        self.logger = self.dir / "logger"
        write_exec(self.launchctl, LAUNCHCTL_STUB.format(python=sys.executable))
        write_exec(self.sysctl, SYSCTL_STUB.format(python=sys.executable))
        write_exec(self.sleep, "#!/bin/sh\nexit 0\n")
        write_exec(self.logger, "#!/bin/sh\nexit 0\n")

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def run_script(self, **overrides) -> subprocess.CompletedProcess:
        state = {
            "stock_loaded": True,
            "fake_loaded": False,
            "bt_loaded": True,
            "fake_pid": 0,
            "fake_prints": 0,
            "tty_open": 0,
            "kernel_ready": True,
            "stock_bootout_fail": False,
            "listener_fail": False,
            "tty_fail": False,
            "calls": [],
        }
        state.update(overrides)
        self.state_path.write_text(json.dumps(state), encoding="utf-8")
        env = os.environ.copy()
        env.update({
            "X1E_BT_LAUNCHCTL": str(self.launchctl),
            "X1E_BT_SYSCTL": str(self.sysctl),
            "X1E_BT_SLEEP": str(self.sleep),
            "X1E_BT_LOGGER": str(self.logger),
            "X1E_BT_GREP": "/usr/bin/grep",
            "X1E_BT_AWK": "/usr/bin/awk",
            "X1E_BT_DEV": "/dev/null",
            "X1E_BT_STOCK_BLUE_PLIST": str(self.stock_blue),
            "X1E_BT_STOCK_BT_PLIST": str(self.stock_bt),
            "X1E_BT_FAKE_PLIST": str(self.fake),
            "X1E_BT_LEGACY_FAKE_PLIST": str(self.legacy),
            "X1E_BT_BOOTSTRAP_PLIST": str(self.bootstrap),
            "BT_TEST_STATE": str(self.state_path),
        })
        proc = subprocess.run(
            ["/bin/sh", str(SCRIPT)], env=env, text=True,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        self.final_state = json.loads(self.state_path.read_text(encoding="utf-8"))
        return proc

    def test_success_handoff(self) -> None:
        proc = self.run_script()
        self.assertEqual(proc.returncode, 0, proc.stdout)
        self.assertIn("org.x1e.bluetool registered com.apple.BlueTool; bluetoothd opened /dev/cu.BLTH", proc.stdout)
        self.assertFalse(self.final_state["stock_loaded"])
        self.assertTrue(self.final_state["fake_loaded"])
        self.assertEqual(self.final_state["tty_open"], 1)
        calls = self.final_state["calls"]
        self.assertIn(["bootout", "system", str(self.stock_blue)], calls)
        self.assertIn(["bootstrap", "system", str(self.bootstrap)], calls)
        self.assertIn(["kickstart", "-k", "system/com.apple.bluetoothd"], calls)
        self.assertFalse(self.bootstrap.exists())
        self.assertTrue(Path(str(self.bootstrap) + ".disabled-20270101").exists())

    def test_stock_bootout_failure_aborts(self) -> None:
        proc = self.run_script(stock_bootout_fail=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("could not unload stock com.apple.BlueTool", proc.stdout)
        self.assertNotIn("registered com.apple.BlueTool; bluetoothd opened", proc.stdout)
        calls = self.final_state["calls"]
        self.assertNotIn(["bootstrap", "system", str(self.bootstrap)], calls)
        self.assertTrue(self.final_state["stock_loaded"])
        self.assertIn(["kickstart", "-k", "system/com.apple.bluetoothd"], calls)

    def test_listener_failure_has_no_false_success(self) -> None:
        proc = self.run_script(listener_fail=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("did not register com.apple.BlueTool", proc.stdout)
        self.assertNotIn("registered com.apple.BlueTool; bluetoothd opened", proc.stdout)
        self.assertTrue(self.final_state["stock_loaded"])
        self.assertFalse(self.final_state["fake_loaded"])

    def test_bluetoothd_tty_not_opened_restores_stock(self) -> None:
        proc = self.run_script(tty_fail=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("bluetoothd did not open /dev/cu.BLTH", proc.stdout)
        self.assertTrue(self.final_state["stock_loaded"])
        self.assertFalse(self.final_state["fake_loaded"])

    def test_kernel_not_ready_restores_stock(self) -> None:
        proc = self.run_script(kernel_ready=False)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("kernel Bluetooth did not become ready", proc.stdout)
        self.assertTrue(self.final_state["stock_loaded"])
        calls = self.final_state["calls"]
        self.assertNotIn(["bootstrap", "system", str(self.fake)], calls)

    def test_legacy_plist_is_moved_out_of_launchdaemons(self) -> None:
        self.legacy.write_text("legacy plist\n", encoding="utf-8")
        proc = self.run_script()
        self.assertEqual(proc.returncode, 0, proc.stdout)
        self.assertIn("moved legacy org.x1e.bluetool.plist", proc.stdout)
        self.assertFalse(self.legacy.exists())
        self.assertTrue(Path(str(self.legacy) + ".disabled-20270101").exists())


if __name__ == "__main__":
    unittest.main()
