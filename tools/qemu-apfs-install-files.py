#!/usr/bin/env python3
"""Install a small set of files into an offline macOS APFS Data volume.

Each --file mapping has the form HOST=GUEST:MODE[:UID[:GID]], for example:

  tools/qemu-apfs-install-files.py --image /dev/nvme0n1p19 \
    --file tools/macos/x1e-smc-boot.sh=/usr/local/libexec/x1e-smc-boot.sh:0755 \
    --file tools/macos/com.x1e.smc-enable.plist=/Library/LaunchDaemons/com.x1e.smc-enable.plist:0644

Existing destination files are preserved as NAME.before-x1e-files-20261218 by
default. Use --no-target-backup when the caller already keeps its backups on
Linux and does not want generated backup files left inside the target APFS
volume. Run as root when modifying a block device.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import tempfile
from pathlib import Path, PurePosixPath


ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT.parent
APFS_KO = PROJECT / "deps/work/apfs-7.2-build/apfs.ko"
KERNEL = Path(os.environ.get("X1E_QEMU_KERNEL", PROJECT / "deps/work/Image-7.2.0-18-qcom-x1e"))

ALLOWED_PREFIXES = (
    "/Applications/",
    "/Library/",
    "/usr/local/",
    "/Users/",
    "/private/etc/",
    "/private/var/",
)


def parse_mapping(spec: str):
    left, sep, right = spec.partition("=")
    if not sep or not left or not right:
        raise ValueError(f"bad --file mapping {spec!r}; expected HOST=GUEST:MODE")
    parts = right.split(":")
    if len(parts) not in (2, 3, 4):
        raise ValueError(f"bad --file right-hand side {right!r}; expected GUEST:MODE[:UID[:GID]]")
    guest, mode_text = parts[0], parts[1]
    mode = int(mode_text, 8)
    uid = int(parts[2]) if len(parts) >= 3 else 0
    gid = int(parts[3]) if len(parts) >= 4 else 0
    guest_path = PurePosixPath(guest)
    if not guest.startswith("/") or ".." in guest_path.parts:
        raise ValueError(f"unsafe guest path: {guest!r}")
    if not any(guest.startswith(prefix) for prefix in ALLOWED_PREFIXES):
        raise ValueError(f"guest path outside allowed macOS data locations: {guest}")
    if not 0 <= mode <= 0o777:
        raise ValueError(f"invalid mode for {guest}: {mode:#o}")
    if not 0 <= uid <= 0xffffffff or not 0 <= gid <= 0xffffffff:
        raise ValueError(f"invalid owner for {guest}: {uid}:{gid}")
    host = Path(left)
    if not host.is_file():
        raise ValueError(f"missing host file: {host}")
    return host, guest, mode, uid, gid


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True, type=Path)
    ap.add_argument("--file", action="append", default=[], metavar="HOST=GUEST:MODE")
    ap.add_argument("--move", action="append", default=[], metavar="SRC=DEST")
    ap.add_argument("--move-optional", action="append", default=[], metavar="SRC=DEST",
                    help="like --move, but skip when SRC does not exist")
    ap.add_argument("--no-target-backup", action="store_true",
                    help="do not create NAME.before-x1e-files-20261218 inside target APFS")
    ap.add_argument("--remove-generated-backups", action="store_true",
                    help="remove NAME.before-x1e-files-20261218 files from allowed data trees")
    ap.add_argument("--apfs-module", type=Path, default=APFS_KO)
    ap.add_argument("--kernel", type=Path, default=KERNEL)
    args = ap.parse_args()

    mappings = [parse_mapping(spec) for spec in args.file]
    moves = []
    for spec, optional in [(spec, False) for spec in args.move] + [(spec, True) for spec in args.move_optional]:
        src, sep, dst = spec.partition("=")
        if not sep or not src.startswith("/") or not dst.startswith("/") or ".." in PurePosixPath(src).parts or ".." in PurePosixPath(dst).parts:
            raise SystemExit(f"bad --move mapping: {spec!r}")
        if not any(src.startswith(p) for p in ALLOWED_PREFIXES) or not any(dst.startswith(p) for p in ALLOWED_PREFIXES):
            raise SystemExit(f"move path outside allowed macOS data locations: {spec}")
        moves.append((src, dst, optional))
    if not mappings and not moves and not args.remove_generated_backups:
        raise SystemExit("give at least one --file, --move, or --remove-generated-backups")
    if args.image.is_block_device() and os.geteuid() != 0:
        raise SystemExit("run as root to modify a block device")
    for path in (args.image, args.apfs_module, args.kernel):
        if not path.exists():
            raise SystemExit(f"missing input: {path}")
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
    busybox = shutil.which("busybox")
    if not busybox:
        raise SystemExit("busybox is not installed")

    tmp = Path(tempfile.mkdtemp(prefix="x1e-install-files."))
    try:
        payload = tmp / "payload"
        initramfs = tmp / "initramfs"
        (initramfs / "bin").mkdir(parents=True)
        payload.mkdir()
        (initramfs / "moves").write_text(
            "\n".join(f"{s}|{d}|{1 if opt else 0}" for s, d, opt in moves) + ("\n" if moves else "")
        )
        (initramfs / "no-backup").write_text("1\n" if args.no_target_backup else "0\n")
        (initramfs / "remove-backups").write_text(
            "1\n" if args.remove_generated_backups else "0\n"
        )
        manifest_lines = []
        expected = {}
        total = 0
        for index, (host, guest, mode, uid, gid) in enumerate(mappings):
            rel = f"files/{index}"
            target = payload / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(host, target)
            total += target.stat().st_size
            digest = hashlib.sha256(target.read_bytes()).hexdigest()
            manifest_lines.append(f"{guest}|{rel}|{mode:o}|{uid}|{gid}")
            expected[f"/apfs{guest}"] = digest
            print(f"stage {host} -> {guest} mode={mode:o} sha256={digest}")
        (initramfs / "manifest").write_text("\n".join(manifest_lines) + "\n")
        shutil.copy2(args.apfs_module, initramfs / "apfs.ko")
        shutil.copy2(busybox, initramfs / "bin/busybox")

        init = """#!/bin/busybox sh
/bin/busybox --install -s /bin
mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
sleep 1
mkdir -p /payload /apfs
mount -t ext4 /dev/vda /payload || { echo "X1E_FILE_INSTALL: payload mount failed"; poweroff -f; }
insmod /apfs.ko || { echo "X1E_FILE_INSTALL: insmod failed"; poweroff -f; }
mount -t apfs -o readwrite,vol=1 /dev/vdb /apfs || { echo "X1E_FILE_INSTALL: APFS mount failed"; poweroff -f; }

if [ "$(cat /remove-backups)" = 1 ]; then
  for root in /apfs/Applications /apfs/Library /apfs/usr/local \
              /apfs/Users /apfs/private/etc /apfs/private/var; do
    [ -e "$root" ] || continue
    find "$root" -type f -name '*.before-x1e-files-20261218' 2>/dev/null |
      while IFS= read -r backup; do
        rm -f "$backup" || { echo "X1E_FILE_INSTALL: backup removal failed for $backup"; poweroff -f; }
        echo "X1E_FILE_INSTALL: removed generated backup ${backup#/apfs}"
      done
  done
fi

while IFS='|' read -r src dst opt; do
  [ -n "$src" ] || continue
  if [ ! -e "/apfs$src" ]; then
    if [ "$opt" = "1" ]; then
      echo "X1E_FILE_INSTALL: skipped optional move $src"
      continue
    fi
    echo "X1E_FILE_INSTALL: missing move source $src"
    poweroff -f
  fi
  mkdir -p "$(dirname "/apfs$dst")" || { echo "X1E_FILE_INSTALL: mkdir failed for $dst"; poweroff -f; }
  mv "/apfs$src" "/apfs$dst" || { echo "X1E_FILE_INSTALL: move failed $src -> $dst"; poweroff -f; }
  echo "X1E_FILE_INSTALL: moved $src -> $dst"
done < /moves

while IFS='|' read -r guest rel mode uid gid; do
  [ -n "$guest" ] || continue
  src="/payload/$rel"
  dst="/apfs$guest"
  mkdir -p "$(dirname "$dst")" || { echo "X1E_FILE_INSTALL: mkdir failed for $dst"; poweroff -f; }
  if [ "$(cat /no-backup)" = 0 ] &&
     [ -e "$dst" ] && [ ! -e "$dst.before-x1e-files-20261218" ]; then
    cp -p "$dst" "$dst.before-x1e-files-20261218" ||
      { echo "X1E_FILE_INSTALL: backup failed for $dst"; poweroff -f; }
  fi
  cp "$src" "$dst" || { echo "X1E_FILE_INSTALL: copy failed for $dst"; poweroff -f; }
  chown "$uid:$gid" "$dst" || { echo "X1E_FILE_INSTALL: chown failed for $dst"; poweroff -f; }
  chmod "$mode" "$dst" || { echo "X1E_FILE_INSTALL: chmod failed for $dst"; poweroff -f; }
  echo "X1E_FILE_INSTALL: installed $dst mode=$mode"
done < /manifest

sync
while IFS='|' read -r guest rel mode uid gid; do
  [ -n "$guest" ] || continue
  sha256sum "/apfs$guest" | sed 's/^/X1E_FILE_INSTALL: sha256 /'
done < /manifest
umount /apfs
sync
echo "X1E_FILE_INSTALL: PATCH_DONE"
poweroff -f
"""
        init_path = initramfs / "init"
        init_path.write_text(init)
        init_path.chmod(0o755)
        with (tmp / "initramfs.cpio.gz").open("wb") as out:
            p1 = subprocess.Popen(["find", ".", "-print0"], cwd=initramfs, stdout=subprocess.PIPE)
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

        size_mib = max(16, (total * 2 + 8 * 1024 * 1024 + 1024 * 1024 - 1) // (1024 * 1024))
        payload_image = tmp / "payload.ext4"
        subprocess.run(["truncate", "-s", f"{size_mib}M", str(payload_image)], check=True)
        subprocess.run([
            "mkfs.ext4", "-q", "-F", "-L", "X1EFILES", "-E", "root_owner=0:0",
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
            if line.startswith("X1E_FILE_INSTALL:"):
                print(line)
        if proc.returncode != 0 or "X1E_FILE_INSTALL: PATCH_DONE" not in text:
            print(text[-8000:])
            raise SystemExit(f"offline file install failed (qemu rc={proc.returncode})")
        found = {}
        for line in text.splitlines():
            if line.startswith("X1E_FILE_INSTALL: sha256 "):
                rest = line[len("X1E_FILE_INSTALL: sha256 "):]
                digest, path = rest.split(None, 1)
                found[path.strip()] = digest
        for path, want in expected.items():
            got = found.get(path)
            if got != want:
                raise SystemExit(f"written hash mismatch for {path}: expected {want}, got {got}")
        print(f"X1E_FILE_INSTALL=OK files={len(expected)}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
