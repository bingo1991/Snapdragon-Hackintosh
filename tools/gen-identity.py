#!/usr/bin/env python3
"""Generate a fresh, per-machine macOS identity (serial / MLB / ECID / MAC prefix) into config/machine.env.

Every install must have its own values: never copy someone else's machine.env, and never publish yours.
Values are random and only need the right *format*; they are not registered with Apple.

    tools/gen-identity.py            # create config/machine.env from the example and fill identity fields
    tools/gen-identity.py --force    # replace an existing identity (macOS will see a "new" machine)
    tools/gen-identity.py --print    # only print a new identity, change nothing
    tools/gen-identity.py --machine asus-vivobook-s15   # also set the machine profile
"""
import argparse
import secrets
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ENV = ROOT / "config" / "machine.env"
EXAMPLE = ROOT / "config" / "machine.env.example"
# Apple's randomized 10-character serials (2021+) avoid vowels and look-alikes.
SERIAL_ALPHABET = "CDFGHJKLMNPQRTVWXY0123456789"
MLB_ALPHABET = "0123456789ABCDEFGHJKLMNPQRSTUVWXYZ"
KEYS = ("X1E_SERIAL", "X1E_MLB", "X1E_ECID", "X1E_MAC_PREFIX")


def new_identity() -> dict:
    pick = lambda alphabet, n: "".join(secrets.choice(alphabet) for _ in range(n))
    mac = [secrets.randbits(8) for _ in range(4)]
    mac[0] = (mac[0] & 0xFC) | 0x02  # locally administered, unicast
    return {
        "X1E_SERIAL": pick(SERIAL_ALPHABET, 10),
        "X1E_MLB": pick(MLB_ALPHABET, 17),
        "X1E_ECID": f"{secrets.randbits(56):016X}",
        "X1E_MAC_PREFIX": ":".join(f"{b:02x}" for b in mac),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--force", action="store_true", help="overwrite an identity that is already set")
    ap.add_argument("--print", action="store_true", help="print a new identity and exit")
    ap.add_argument("--machine", choices=("lenovo-yoga-slim7x", "asus-vivobook-s15"),
                    default="asus-vivobook-s15",
                    help="set X1E_MACHINE in config/machine.env (this fork defaults to ASUS)")
    args = ap.parse_args()

    ident = new_identity()
    if args.print:
        print("\n".join(f"{k}={v}" for k, v in ident.items()))
        return 0
    if not ENV.exists():
        shutil.copyfile(EXAMPLE, ENV)
        ENV.chmod(0o600)
    lines = ENV.read_text().splitlines()
    current = {l.split("=", 1)[0]: l.split("=", 1)[1] for l in lines if "=" in l and not l.lstrip().startswith("#")}
    if any(current.get(k) for k in KEYS) and not args.force:
        print(f"{ENV} already has an identity; use --force to replace it", file=sys.stderr)
        return 1
    out = []
    for line in lines:
        key = line.split("=", 1)[0] if "=" in line and not line.lstrip().startswith("#") else None
        if key in ident:
            out.append(f"{key}={ident[key]}")
        elif key == "X1E_MACHINE" and args.machine:
            out.append(f"X1E_MACHINE={args.machine}")
        else:
            out.append(line)
    if args.machine and not any(l.startswith("X1E_MACHINE=") for l in out):
        out.insert(0, f"X1E_MACHINE={args.machine}")
    ENV.write_text("\n".join(out) + "\n")
    print(f"wrote new identity to {ENV}:")
    print("\n".join(f"  {k}={v}" for k, v in ident.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
