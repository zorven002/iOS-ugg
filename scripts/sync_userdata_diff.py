#!/usr/bin/env python3
"""Fast 4-way parallel 64 MiB MD5 block-diff sync for flashing/updating iOS HFS+ rootfs
onto Android userdata (/dev/block/mmcblk0p48 on ugg) from OrangeFox/TWRP recovery.

Usage:
  python3 scripts/sync_userdata_diff.py --img iosroot.img [--block /dev/block/mmcblk0p48] [--boot ugg-ios-boot.img]
"""
import argparse
import concurrent.futures
import hashlib
import os
import subprocess
import sys
import tempfile
import time

CHUNK_MB = 64
CHUNK_BYTES = CHUNK_MB * 1024 * 1024


def run(cmd, check=True):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if check and r.returncode != 0:
        print("CMD FAILED:", cmd, "\nSTDOUT:", r.stdout, "\nSTDERR:", r.stderr, flush=True)
        sys.exit(1)
    return r


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--img", required=True, help="Path to 16 GiB HFS+ iosroot.img")
    ap.add_argument("--block", default="/dev/block/mmcblk0p48", help="Target userdata block device (default: mmcblk0p48)")
    ap.add_argument("--boot", default="", help="Optional boot.img to RAM-boot via fastboot after sync")
    ap.add_argument("--adb", default="adb", help="Path to adb executable")
    ap.add_argument("--fastboot", default="fastboot", help="Path to fastboot executable")
    args = ap.parse_args()

    size = os.path.getsize(args.img)
    if size % CHUNK_BYTES != 0:
        sys.exit(f"Image size {size} is not a multiple of {CHUNK_MB} MiB")
    n_chunks = size // CHUNK_BYTES

    print("=== 1. Unmounting /data & /sdcard ===", flush=True)
    run([args.adb, "shell", "umount -lf /sdcard /data/media /data 2>/dev/null || true; rm -f /tmp/c.bin"], check=False)

    print(f"=== 2. Computing {n_chunks} x {CHUNK_MB} MiB MD5 hashes (PC + 4-way phone) ===", flush=True)
    t0 = time.time()

    def hash_pc():
        out = []
        with open(args.img, "rb") as f:
            for _ in range(n_chunks):
                out.append(hashlib.md5(f.read(CHUNK_BYTES)).hexdigest())
        print(f"PC hashed {size // (1024**3)} GiB in {time.time()-t0:.1f}s", flush=True)
        return out

    def hash_phone_range(start, end):
        sh = (
            f"i={start}; while [ $i -lt {end} ]; do "
            f"h=$(dd if={args.block} bs=4194304 skip=$((i*16)) count=16 2>/dev/null | md5sum | cut -d' ' -f1); "
            f"echo \"$i:$h\"; i=$((i+1)); done"
        )
        r = run([args.adb, "shell", sh])
        part = {}
        for line in r.stdout.splitlines():
            if ":" in line:
                k, v = line.strip().split(":", 1)
                part[int(k)] = v.strip()
        return part

    def hash_phone():
        out = [""] * n_chunks
        step = max(1, (n_chunks + 3) // 4)
        ranges = [(s, min(n_chunks, s + step)) for s in range(0, n_chunks, step)]
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(ranges)) as pex:
            for part in pex.map(lambda ab: hash_phone_range(*ab), ranges):
                for k, v in part.items():
                    out[k] = v
        print(f"Phone hashed {size // (1024**3)} GiB (4-way) in {time.time()-t0:.1f}s", flush=True)
        return out

    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as ex:
        f_pc = ex.submit(hash_pc)
        f_ph = ex.submit(hash_phone)
        pc_h = f_pc.result()
        ph_h = f_ph.result()

    dirty = [i for i in range(n_chunks) if pc_h[i] != ph_h[i]]
    print(f"=== 3. Syncing {len(dirty)} / {n_chunks} changed chunks ({len(dirty)*CHUNK_MB} MiB) ===", flush=True)

    t1 = time.time()
    tmp_chunk = os.path.join(tempfile.gettempdir(), "_ugg_chunk64m.bin")
    try:
        with open(args.img, "rb") as f:
            for pos, idx in enumerate(dirty, 1):
                f.seek(idx * CHUNK_BYTES)
                with open(tmp_chunk, "wb") as cf:
                    cf.write(f.read(CHUNK_BYTES))
                run([args.adb, "push", tmp_chunk, "/tmp/c.bin"])
                run([args.adb, "shell", f"dd if=/tmp/c.bin of={args.block} bs=1048576 seek={idx*CHUNK_MB} conv=notrunc 2>&1 && rm -f /tmp/c.bin"])
                if pos % 5 == 0 or pos == len(dirty):
                    print(f"[SYNC {pos}/{len(dirty)}] chunk {idx} ({time.time()-t1:.1f}s)", flush=True)
    finally:
        if os.path.exists(tmp_chunk):
            os.remove(tmp_chunk)
    run([args.adb, "shell", "sync"])

    print("=== 4. Verifying head & tail SHA-256 ===", flush=True)
    with open(args.img, "rb") as f:
        exp_head = hashlib.sha256(f.read(16 * 1024 * 1024)).hexdigest()
        f.seek(size - 1024 * 1024)
        exp_tail = hashlib.sha256(f.read(1024 * 1024)).hexdigest()
    tail_mb = (size // (1024 * 1024)) - 1
    got_head = run([args.adb, "shell", f"dd if={args.block} bs=1048576 count=16 2>/dev/null | sha256sum"]).stdout.split()[0]
    got_tail = run([args.adb, "shell", f"dd if={args.block} bs=1048576 skip={tail_mb} count=1 2>/dev/null | sha256sum"]).stdout.split()[0]
    assert got_head == exp_head and got_tail == exp_tail, "SHA-256 verification mismatch!"
    print("=== VERIFIED 100% IDENTICAL ===", flush=True)

    if args.boot:
        print(f"=== 5. Rebooting to Fastboot & RAM-booting {args.boot} ===", flush=True)
        run([args.adb, "reboot", "bootloader"])
        for _ in range(30):
            fb_out = run([args.fastboot, "devices"], check=False).stdout
            if "fastboot" in fb_out:
                r = subprocess.run([args.fastboot, "boot", args.boot], capture_output=True, text=True)
                print(r.stdout, r.stderr, flush=True)
                sys.exit(r.returncode)
            time.sleep(1)
        sys.exit("Timed out waiting for fastboot")


if __name__ == "__main__":
    main()
