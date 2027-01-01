#!/usr/bin/env python3
"""Create an automatic-login local admin account in an offline APFS Data volume.

This mirrors refs/xnulinux-proxy's tools/hosted/gui-user.py for a p19-like
macOS Data volume, using linux-apfs-rw inside QEMU.  It preserves the existing
admin/staff records and loginwindow preferences, copies the system's User
Template into the new home, and marks Setup Assistant and per-user MiniBuddy
as complete.

Run as root for a block device:
  sudo tools/qemu-apfs-seed-user.py --image /dev/nvme0n1p19 \
    --name user --password '<set-a-password>' --uid 501
"""
import argparse
import base64
import hashlib
import os
import platform
import plistlib
import re
import shutil
import struct
import subprocess
import tempfile
import uuid
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT.parent
INSPECT = ROOT / "tools/qemu-apfs-inspect.sh"
APFS_KO = PROJECT / "deps/work/apfs-7.2-build/apfs.ko"
KERNEL = Path(os.environ.get("X1E_QEMU_KERNEL", PROJECT / "deps/work/Image-7.2.0-18-qcom-x1e"))

KC_KEY = bytes([0x7D, 0x89, 0x52, 0x23, 0xD2, 0xBC, 0xDD, 0xEA, 0xA3, 0xB9, 0x1F])
EMPTY_SHA256 = hashlib.sha256(b"").hexdigest()


def run(cmd, **kwargs):
    print("+", " ".join(str(x) for x in cmd))
    return subprocess.run([str(x) for x in cmd], check=True, **kwargs)


def binary_plist(value) -> bytes:
    return plistlib.dumps(value, fmt=plistlib.FMT_BINARY, sort_keys=True)


def write_file(path: Path, data: bytes, mode: int = 0o644):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    path.chmod(mode)


def inspect(image: Path, volume: int, paths, stat_only=False):
    cmd = [
        INSPECT, "--image", image, "--volume", str(volume),
        "--apfs-module", APFS_KO, "--kernel", KERNEL,
    ]
    if stat_only:
        cmd.append("--stat")
    for path in paths:
        cmd += ["--path", path]
    proc = subprocess.run([str(x) for x in cmd], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if proc.returncode != 0:
        raise RuntimeError(f"offline inspect failed ({proc.returncode}):\n{proc.stdout[-4000:]}")
    return proc.stdout


def inspect_file(text: str, path: str):
    if f"X1E_APFS_INSPECT: missing {path}" in text:
        return None
    begin = f"X1E_APFS_INSPECT: base64-begin {path}"
    end = f"X1E_APFS_INSPECT: base64-end {path}"
    lines = text.replace("\r", "").splitlines()
    try:
        start = lines.index(begin) + 1
        stop = lines.index(end)
    except ValueError as exc:
        raise RuntimeError(f"missing base64 block for {path}") from exc
    payload = "".join(
        line[len("X1E_APFS_INSPECT: b64 "):]
        for line in lines[start:stop]
        if line.startswith("X1E_APFS_INSPECT: b64 ")
    )
    return base64.b64decode(payload)


def inspect_exists(text: str, path: str) -> bool:
    return (
        f"X1E_APFS_INSPECT: file {path} " in text
        or f"X1E_APFS_INSPECT: directory {path}" in text
    )


def membership(group: dict, username: str, guid: str):
    group["users"] = sorted(set(group.get("users", [])) | {username})
    group["groupmembers"] = sorted(set(group.get("groupmembers", [])) | {guid})


def main():
    global APFS_KO, KERNEL
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True, type=Path)
    ap.add_argument("--name", default="user")
    ap.add_argument("--password", required=True, help="password for the macOS user; never use a shared default")
    ap.add_argument("--uid", type=int, default=501)
    ap.add_argument("--apfs-module", type=Path, default=APFS_KO)
    ap.add_argument("--kernel", type=Path, default=KERNEL)
    args = ap.parse_args()
    APFS_KO = args.apfs_module
    KERNEL = args.kernel

    if not re.fullmatch(r"[a-z][a-z0-9_-]{0,31}", args.name):
        raise SystemExit("--name must match [a-z][a-z0-9_-]{0,31}")
    if not 500 <= args.uid <= 60000:
        raise SystemExit("--uid must be a normal local user id")
    if args.image.is_block_device() and os.geteuid() != 0:
        raise SystemExit("run as root to modify a block device")
    for path in (args.image, args.apfs_module, args.kernel, INSPECT):
        if not path.exists():
            raise SystemExit(f"missing input: {path}")
    busybox = shutil.which("busybox")
    if not busybox:
        raise SystemExit("busybox is not installed")
    if args.image.is_block_device():
        fstype = subprocess.run(
            ["blkid", "-o", "value", "-s", "TYPE", str(args.image)],
            text=True, capture_output=True,
        ).stdout.strip()
        if fstype != "apfs":
            raise SystemExit(f"refusing non-APFS block device: {args.image} ({fstype or 'unknown'})")
        mounted = subprocess.run(
            ["findmnt", "-rn", "-S", str(args.image), "-o", "TARGET"],
            text=True, capture_output=True,
        ).stdout.strip()
        if mounted:
            raise SystemExit(f"refusing mounted block device: {args.image} at {mounted}")

    D = "/private/var/db/dslocal/nodes/Default"
    user_record = f"{D}/users/{args.name}.plist"
    user_home = f"/Users/{args.name}"
    loginwindow = "/Library/Preferences/com.apple.loginwindow.plist"
    data_paths = [
        f"{D}/groups/admin.plist",
        f"{D}/groups/staff.plist",
        loginwindow,
        user_record,
        user_home,
    ]
    print(f"audit target {args.image} volume 1")
    data_log = inspect(args.image, 1, data_paths)
    if inspect_exists(data_log, user_record) or inspect_exists(data_log, user_home):
        raise SystemExit(f"refusing to overwrite existing user {args.name}")

    admin = inspect_file(data_log, f"{D}/groups/admin.plist")
    staff = inspect_file(data_log, f"{D}/groups/staff.plist")
    if admin is None or staff is None:
        raise SystemExit("admin/staff group records are missing from the Data volume")
    admin_data = plistlib.loads(admin)
    staff_data = plistlib.loads(staff)
    lw_raw = inspect_file(data_log, loginwindow)
    loginwindow_data = plistlib.loads(lw_raw) if lw_raw else {}

    system_log = inspect(args.image, 0, ["/System/Library/CoreServices/SystemVersion.plist"])
    sysver_raw = inspect_file(system_log, "/System/Library/CoreServices/SystemVersion.plist")
    if not sysver_raw:
        raise SystemExit("cannot read SystemVersion.plist from APFS volume 0")
    sysver = plistlib.loads(sysver_raw)
    version = sysver["ProductVersion"]
    build = sysver["ProductBuildVersion"]
    print(f"system: macOS {version} ({build})")

    salt = os.urandom(32)
    iterations = 45000
    entropy = hashlib.pbkdf2_hmac("sha512", args.password.encode(), salt, iterations, 128)
    shadow = binary_plist({
        "SALTED-SHA512-PBKDF2": {
            "entropy": entropy,
            "iterations": iterations,
            "salt": salt,
        }
    })
    guid = str(uuid.uuid5(uuid.NAMESPACE_DNS, "xnulinux.user." + args.name)).upper()
    user_plist = {
        "name": [args.name],
        "uid": [str(args.uid)],
        "gid": ["20"],
        "home": [user_home],
        "shell": ["/bin/zsh"],
        "realname": [args.name],
        "generateduid": [guid],
        "passwd": ["********"],
        "authentication_authority": [";ShadowHash;HASHLIST:<SALTED-SHA512-PBKDF2>"],
        "ShadowHashData": [shadow],
    }
    membership(admin_data, args.name, guid)
    membership(staff_data, args.name, guid)
    loginwindow_data.update({
        "autoLoginUser": args.name,
        "autoLoginUserUID": args.uid,
        "GuestEnabled": False,
    })
    # macOS 27 re-locks the screen shortly after auto-login when this latch is
    # present, even though the GUI session and Dock have already started.
    # A failed previous login similarly sets lastLoginPanic and suppresses the
    # next automatic login.
    loginwindow_data.pop("autoLoginUserScreenLocked", None)
    loginwindow_data.pop("lastLoginPanic", None)

    seen = {
        "DidSeeCloudSetup": True, "DidSeePrivacy": True, "DidSeeSiriSetup": True,
        "DidSeeTouchIDSetup": True, "DidSeeScreenTime": True, "DidSeeAppearanceSetup": True,
        "DidSeeAccessibility": True, "DidSeeActivationLock": True, "DidSeeTermsOfAddress": True,
        "DidSeeIntelligence": True, "DidSeeApplePaySetup": True, "DidSeeAvatarSetup": True,
        "DidSeeiCloudLoginForStorageServices": True, "DidSeeSyncSetup": True,
        "DidSeeSyncSetup2": True, "DidSeeTrueTonePrivacy": True, "DidSeeWalletSetup": True,
        "SkipFirstLoginOptimization": True,
        "MiniBuddyLaunchReason": 0,
        "MiniBuddyShouldLaunchToResumeSetup": False,
        "LastPrivacyBundleVersion": "2",
        "selectedFDEEscrowType": "DeclinedFDE",
        "InitialAccountOnMac": False,
    }
    for key in (
        "LastSeenCloudProductVersion", "LastSeenDiagnosticsProductVersion",
        "LastSeenSiriProductVersion", "LastSeenGlassTintUpsellProductVersion",
        "LastSeenIntelligenceProductVersion", "LastSeenSyncProductVersion",
        "LastSeeniCloudStorageServicesProductVersion",
        "LastSeenAgeRangeSelectionProductVersion",
        "LastPreLoginTasksPerformedVersion", "PreviousSystemVersion",
        "InitialSetupProductVersion", "LastLaunchedMiniBuddyForStorageServicesVersion",
    ):
        seen[key] = version
    for key in (
        "LastSeenBuddyBuildVersion", "LastPreLoginTasksPerformedBuild",
        "PreviousBuildVersion", "InitialSetupBuildVersion",
    ):
        seen[key] = build

    kcpassword = args.password.encode() + b"\0"
    kcpassword += b"\0" * (-len(kcpassword) % 12)
    kcpassword = bytes(b ^ KC_KEY[i % len(KC_KEY)] for i, b in enumerate(kcpassword))

    payloads = {
        f"dslocal/users/{args.name}.plist": binary_plist(user_plist),
        "dslocal/groups/admin.plist": binary_plist(admin_data),
        "dslocal/groups/staff.plist": binary_plist(staff_data),
        "Library/Preferences/com.apple.loginwindow.plist": binary_plist(loginwindow_data),
        # Pre-register every keyboard HID product present on this machine as
        # ANSI (40).  Besides the ASUS keyboard (2821:17731), the Rapoo 2.4G
        # receiver presents two keyboard-capable HID products (9390:4104 and
        # 9390:6267).  Missing either pair makes KSA reappear on every boot.
        "Library/Preferences/com.apple.keyboardtype.plist": binary_plist({
            "keyboardtype": {
                "0-0-0": 40,
                "17731-2821-0": 40,
                "17731-2821-33": 40,
                "2821-17731-0": 40,
                "2821-17731-33": 40,
                "2-1452-0": 40,
                "2-1452-33": 40,
                "1452-2-0": 40,
                "1452-2-33": 40,
                "4104-9390-0": 40,
                "4104-9390-33": 40,
                "9390-4104-0": 40,
                "9390-4104-33": 40,
                "6267-9390-0": 40,
                "6267-9390-33": 40,
                "9390-6267-0": 40,
                "9390-6267-33": 40,
            },
        }),
        "private/etc/kcpassword": kcpassword,
        f"Users/{args.name}/Library/Preferences/com.apple.SetupAssistant.plist": binary_plist(seen),
        f"Users/{args.name}/Library/Preferences/com.apple.loginwindow.plist": binary_plist({"MiniBuddyLaunch": False}),
        f"Users/{args.name}/Library/Preferences/.GlobalPreferences.plist": binary_plist(
            {"WebKit2GPUProcessForDOMRendering": True}
        ),
        f"Users/{args.name}/.skipbuddy": b"",
        "private/var/db/.AppleSetupDone": b"",
    }

    tmp = Path(tempfile.mkdtemp(prefix="x1e-seed-user."))
    try:
        payload = tmp / "payload"
        initramfs = tmp / "initramfs"
        (initramfs / "bin").mkdir(parents=True)
        for rel, data in payloads.items():
            write_file(payload / rel, data, 0o600 if rel.endswith("kcpassword") else 0o644)
        shutil.copy2(args.apfs_module, initramfs / "apfs.ko")
        shutil.copy2(busybox, initramfs / "bin/busybox")

        home = f"/apfs/Users/{args.name}"
        init = f"""#!/bin/busybox sh
/bin/busybox --install -s /bin
mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
sleep 1
mkdir -p /payload /apfs
mount -t ext4 /dev/vda /payload || {{ echo "X1E_USER_SEED: payload mount failed"; poweroff -f; }}
insmod /apfs.ko || {{ echo "X1E_USER_SEED: insmod failed"; poweroff -f; }}
mount -t apfs -o readwrite,vol=1 /dev/vdb /apfs || {{ echo "X1E_USER_SEED: APFS mount failed"; poweroff -f; }}

if [ -e "/apfs{user_record}" ] || [ -e "{home}" ]; then
  echo "X1E_USER_SEED: refusing existing user {args.name}"
  poweroff -f
fi
if [ ! -d "/apfs/Library/User Template/Non_localized" ] || [ ! -d "/apfs/Library/User Template/English.lproj" ]; then
  echo "X1E_USER_SEED: user template missing"
  poweroff -f
fi

mkdir -p "{home}"
cp -a "/apfs/Library/User Template/Non_localized/." "{home}/" ||
  {{ echo "X1E_USER_SEED: Non_localized template copy failed"; poweroff -f; }}
cp -a "/apfs/Library/User Template/English.lproj/." "{home}/" ||
  {{ echo "X1E_USER_SEED: English template copy failed"; poweroff -f; }}

backup() {{
  dst="$1"
  [ -e "$dst" ] || return 0
  [ -e "$dst.before-x1e-user-20261218" ] || cp -p "$dst" "$dst.before-x1e-user-20261218"
}}
backup "/apfs{D}/groups/admin.plist"
backup "/apfs{D}/groups/staff.plist"
backup "/apfs{loginwindow}"
backup "/apfs/private/var/db/.AppleSetupDone"

copy_root() {{
  src="$1"; dst="$2"; mode="$3"
  mkdir -p "$(dirname "$dst")"
  cp "$src" "$dst" || return 1
  chown 0:0 "$dst" || return 1
  chmod "$mode" "$dst" || return 1
}}
copy_root /payload/dslocal/users/{args.name}.plist "/apfs{user_record}" 600 ||
  {{ echo "X1E_USER_SEED: user record install failed"; poweroff -f; }}
copy_root /payload/dslocal/groups/admin.plist "/apfs{D}/groups/admin.plist" 600 ||
  {{ echo "X1E_USER_SEED: admin group install failed"; poweroff -f; }}
copy_root /payload/dslocal/groups/staff.plist "/apfs{D}/groups/staff.plist" 600 ||
  {{ echo "X1E_USER_SEED: staff group install failed"; poweroff -f; }}
copy_root /payload/Library/Preferences/com.apple.loginwindow.plist "/apfs{loginwindow}" 644 ||
  {{ echo "X1E_USER_SEED: loginwindow install failed"; poweroff -f; }}
copy_root /payload/private/etc/kcpassword "/apfs/private/etc/kcpassword" 600 ||
  {{ echo "X1E_USER_SEED: kcpassword install failed"; poweroff -f; }}
copy_root /payload/private/var/db/.AppleSetupDone /apfs/private/var/db/.AppleSetupDone 644 ||
  {{ echo "X1E_USER_SEED: .AppleSetupDone install failed"; poweroff -f; }}

mkdir -p "{home}/Library/Preferences"
cp /payload/Users/{args.name}/Library/Preferences/com.apple.SetupAssistant.plist "{home}/Library/Preferences/com.apple.SetupAssistant.plist"
cp /payload/Users/{args.name}/Library/Preferences/com.apple.loginwindow.plist "{home}/Library/Preferences/com.apple.loginwindow.plist"
cp /payload/Users/{args.name}/Library/Preferences/.GlobalPreferences.plist "{home}/Library/Preferences/.GlobalPreferences.plist"
cp /payload/Users/{args.name}/.skipbuddy "{home}/.skipbuddy"
chmod 644 "{home}/Library/Preferences/com.apple.SetupAssistant.plist"
chmod 600 "{home}/Library/Preferences/com.apple.loginwindow.plist" "{home}/Library/Preferences/.GlobalPreferences.plist"
chmod 644 "{home}/.skipbuddy"
chown -R {args.uid}:20 "{home}"
chmod 755 "{home}"

sync
echo "X1E_USER_SEED: result"
sha256sum "/apfs{user_record}" "/apfs{D}/groups/admin.plist" "/apfs{D}/groups/staff.plist" |
  sed 's/^/X1E_USER_SEED: sha256 /'
sha256sum "/apfs{loginwindow}" "/apfs/private/etc/kcpassword" |
  sed 's/^/X1E_USER_SEED: sha256 /'
sha256sum "{home}/Library/Preferences/com.apple.SetupAssistant.plist" |
  sed 's/^/X1E_USER_SEED: sha256 /'
sha256sum "{home}/Library/Preferences/com.apple.loginwindow.plist" |
  sed 's/^/X1E_USER_SEED: sha256 /'
sha256sum "{home}/Library/Preferences/.GlobalPreferences.plist" "{home}/.skipbuddy" |
  sed 's/^/X1E_USER_SEED: sha256 /'
sha256sum /apfs/private/var/db/.AppleSetupDone | sed 's/^/X1E_USER_SEED: sha256 /'
ls -ld "{home}" "/apfs/Users" | sed 's/^/X1E_USER_SEED: /'
umount /apfs
sync
echo "X1E_USER_SEED: PATCH_DONE"
poweroff -f
"""
        init_path = initramfs / "init"
        init_path.write_text(init)
        init_path.chmod(0o755)
        with (tmp / "initramfs.cpio.gz").open("wb") as out:
            p1 = subprocess.Popen(
                ["find", ".", "-print0"], cwd=initramfs, stdout=subprocess.PIPE
            )
            p2 = subprocess.Popen(
                ["cpio", "--null", "-o", "--format=newc"], cwd=initramfs,
                stdin=p1.stdout, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            )
            p3 = subprocess.Popen(["gzip", "-9"], stdin=p2.stdout, stdout=out)
            p1.stdout.close()
            p2.stdout.close()
            p1.wait()
            p2.wait()
            p3.wait()
            if p1.returncode or p2.returncode or p3.returncode:
                raise RuntimeError("failed to build initramfs")

        payload_image = tmp / "payload.ext4"
        subprocess.run(["truncate", "-s", "32M", str(payload_image)], check=True)
        subprocess.run([
            "mkfs.ext4", "-q", "-F", "-L", "USERSEED", "-E", "root_owner=0:0",
            "-d", str(payload), str(payload_image),
        ], check=True)

        log = tmp / "qemu.log"
        with log.open("wb") as serial, (tmp / "qemu.stdout").open("wb") as stdout:
            proc = subprocess.run([
                "qemu-system-aarch64", "-M", "virt,gic-version=3", "-cpu", "max", "-m", "1536",
                "-display", "none", "-serial", f"file:{log}", "-monitor", "none", "-no-reboot",
                "-kernel", str(args.kernel), "-initrd", str(tmp / "initramfs.cpio.gz"),
                "-append", "console=ttyAMA0 rdinit=/init panic=-1",
                "-drive", f"if=virtio,format=raw,file={payload_image},cache=writeback,readonly=on",
                "-drive", f"if=virtio,format=raw,file={args.image},cache=writeback",
            ], stdin=subprocess.DEVNULL, stdout=stdout, stderr=subprocess.STDOUT, timeout=180)
        text = log.read_text(errors="replace").replace("\r", "")
        for line in text.splitlines():
            if line.startswith("X1E_USER_SEED:"):
                print(line)
        if proc.returncode != 0 or "X1E_USER_SEED: PATCH_DONE" not in text:
            print(text[-8000:])
            raise SystemExit(f"offline user seed failed (qemu rc={proc.returncode})")

        expected = {
            f"/apfs{D}/users/{args.name}.plist": payloads[f"dslocal/users/{args.name}.plist"],
            f"/apfs{D}/groups/admin.plist": payloads["dslocal/groups/admin.plist"],
            f"/apfs{D}/groups/staff.plist": payloads["dslocal/groups/staff.plist"],
            f"/apfs{loginwindow}": payloads["Library/Preferences/com.apple.loginwindow.plist"],
            "/apfs/private/etc/kcpassword": payloads["private/etc/kcpassword"],
            f"{home}/Library/Preferences/com.apple.SetupAssistant.plist": payloads[
                f"Users/{args.name}/Library/Preferences/com.apple.SetupAssistant.plist"
            ],
            f"{home}/Library/Preferences/com.apple.loginwindow.plist": payloads[
                f"Users/{args.name}/Library/Preferences/com.apple.loginwindow.plist"
            ],
            f"{home}/Library/Preferences/.GlobalPreferences.plist": payloads[
                f"Users/{args.name}/Library/Preferences/.GlobalPreferences.plist"
            ],
            f"{home}/.skipbuddy": b"",
            "/apfs/private/var/db/.AppleSetupDone": payloads["private/var/db/.AppleSetupDone"],
        }
        found = {}
        for line in text.splitlines():
            m = re.match(r"X1E_USER_SEED: sha256 ([0-9a-f]{64})  (.+)$", line)
            if m:
                found[re.sub(r"/+", "/", m.group(2))] = m.group(1)
        for path, data in expected.items():
            want = hashlib.sha256(data).hexdigest()
            got = found.get(path)
            if got != want:
                raise SystemExit(f"written hash mismatch for {path}: expected {want}, got {got}")
        print(f"X1E_USER_SEED=OK user={args.name} uid={args.uid} autoLogin=yes")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
