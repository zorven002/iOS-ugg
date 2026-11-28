#!/usr/bin/env python3
"""Pull the 4 MiB persistent XNU console log from the ugg system partition (mmcblk0p47),
decode it with ios-santoni/tools/sweet-log.py, and immediately restore system_head8m.img.

Usage:
  python3 scripts/pull_system_log.py \
    --sweet-log /path/to/ios-santoni/tools/sweet-log.py \
    --restore /path/to/system_head8m.img \
    --out boot-log.txt
"""
import argparse
import hashlib
import subprocess
import sys


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print("FAIL:", cmd, r.stdout, r.stderr, flush=True)
        sys.exit(1)
    return r


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--sweet-log", required=True, help="Path to ios-santoni/tools/sweet-log.py")
    ap.add_argument("--restore", required=True, help="Path to saved 8 MiB system_head8m.img backup")
    ap.add_argument("--out", default="ugg-boot-log.txt", help="Output decoded text log path")
    ap.add_argument("--block", default="/dev/block/mmcblk0p47", help="System block device (default: mmcblk0p47)")
    ap.add_argument("--adb", default="adb", help="Path to adb executable")
    args = ap.parse_args()

    raw_bin = args.out + ".bin"
    run([args.adb, "shell", f"dd if={args.block} of=/tmp/ugg_log.bin bs=1048576 count=4 2>&1"])
    run([args.adb, "pull", "/tmp/ugg_log.bin", raw_bin])
    run([args.adb, "shell", "rm -f /tmp/ugg_log.bin"])

    # Restore Android system partition head immediately and verify SHA-256
    exp = hashlib.sha256(open(args.restore, "rb").read()).hexdigest()
    run([args.adb, "push", args.restore, "/tmp/sys8m.img"])
    run([args.adb, "shell", f"dd if=/tmp/sys8m.img of={args.block} bs=1048576 conv=notrunc 2>&1 && rm -f /tmp/sys8m.img && sync"])
    got = run([args.adb, "shell", f"dd if={args.block} bs=1048576 count=8 2>/dev/null | sha256sum"]).stdout.split()[0]
    assert got == exp, f"System restore SHA-256 mismatch: {got} != {exp}"
    print("Restored system partition head (SHA-256 verified):", got[:16])

    dec = run([sys.executable, args.sweet_log, raw_bin]).stdout
    clean = "".join(c for c in dec if c in "\t\n\r" or 32 <= ord(c) <= 126)
    with open(args.out, "w", encoding="ascii") as f:
        f.write(clean)
    print(f"Decoded {len(clean.splitlines())} lines -> {args.out}")


if __name__ == "__main__":
    main()
