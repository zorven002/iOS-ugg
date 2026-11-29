#!/usr/bin/env python3
"""One-shot OrangeFox/TWRP Recovery data & firmware extractor for xiaomi,ugg (MSM8940).

In a single recovery session this script:
  1. Dumps /proc/iomem (exact 4 GiB DRAM physical banks) to ugg_iomem.txt
  2. Mounts /firmware (and /vendor if present) read-only
  3. Pulls Adreno 505 microcode (a530_pm4.fw + a530_pfp.fw) and packs sgpua505.bin
  4. Pulls WCN3680 Wi-Fi firmware (wcnss.mdt + wcnss.b* + WCNSS_qcom_cfg.ini)
"""
import argparse
from pathlib import Path
import subprocess
import sys


def run_adb(adb: str, *args: str, check: bool = False) -> subprocess.CompletedProcess:
    return subprocess.run([adb, *args], capture_output=True, text=True, check=check)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--adb", default=r"d:\Adb\adb.exe")
    ap.add_argument("--out-root", type=Path, default=Path(r"D:\Adb\iOS"))
    args = ap.parse_args()

    res = run_adb(args.adb, "get-state")
    if res.returncode != 0:
        print(f"ERROR: No ADB device connected ({res.stderr.strip()}). Boot into OrangeFox Recovery first.", file=sys.stderr)
        return 1
    print(f"ADB state: {res.stdout.strip()}")

    # 1. Dump /proc/iomem for exact 4 GiB DRAM map
    iomem = run_adb(args.adb, "shell", "cat /proc/iomem")
    if iomem.returncode == 0 and iomem.stdout.strip():
        out_iomem = args.out_root / "ugg_iomem.txt"
        out_iomem.write_text(iomem.stdout, encoding="utf-8")
        print(f"Saved {out_iomem}:")
        for line in iomem.stdout.splitlines():
            if "System RAM" in line or "ram" in line.lower():
                print("  ", line)

    # 2. Mount modem/firmware partition read-only so a530_* and wcnss.* are accessible
    mount_cmd = (
        "mkdir -p /mnt/fw_ro && "
        "(mount -o ro /dev/block/bootdevice/by-name/modem /mnt/fw_ro 2>/dev/null || "
        " mount -o ro /dev/block/platform/soc/7824900.sdhci/by-name/modem /mnt/fw_ro 2>/dev/null || "
        " mount /firmware 2>/dev/null || true); "
        "mount /vendor 2>/dev/null || true; "
        "ls -la /mnt/fw_ro/image/a530* /firmware/image/a530* /vendor/firmware/a530* 2>/dev/null || true"
    )
    mres = run_adb(args.adb, "shell", mount_cmd)
    print(mres.stdout.strip())

    # 3. Pull Adreno 505 microcode & pack SGPUA505 blob
    gpu_dir = args.out_root / "gpu_fw"
    gpu_dir.mkdir(parents=True, exist_ok=True)
    search_dirs = ("/mnt/fw_ro/image", "/firmware/image", "/vendor/firmware", "/system/vendor/firmware", "/system/etc/firmware")
    for name in ("a530_pm4.fw", "a530_pfp.fw"):
        dst = gpu_dir / name
        pulled = False
        for d in search_dirs:
            r = run_adb(args.adb, "pull", f"{d}/{name}", str(dst))
            if r.returncode == 0 and dst.is_file() and dst.stat().st_size > 0:
                print(f"Pulled {d}/{name} -> {dst} ({dst.stat().st_size} bytes)")
                pulled = True
                break
        if not pulled:
            print(f"WARNING: Could not pull {name}", file=sys.stderr)

    if (gpu_dir / "a530_pm4.fw").is_file() and (gpu_dir / "a530_pfp.fw").is_file():
        extractor = Path(__file__).resolve().parent / "extract_ugg_gpu_fw.py"
        subprocess.run([sys.executable, str(extractor), "--fw-dir", str(gpu_dir), "--out-blob", str(gpu_dir / "sgpua505.bin")], check=True)

    # 4. Pull WCN3680 Wi-Fi firmware (wcnss.*)
    wifi_dir = args.out_root / "wcnss_fw"
    wifi_dir.mkdir(parents=True, exist_ok=True)
    ls_wcnss = run_adb(args.adb, "shell", "ls /mnt/fw_ro/image/wcnss.* /firmware/image/wcnss.* 2>/dev/null")
    wcnss_files = sorted(set(x.strip() for x in ls_wcnss.stdout.splitlines() if x.strip()))
    for remote in wcnss_files:
        name = Path(remote).name
        dst = wifi_dir / name
        r = run_adb(args.adb, "pull", remote, str(dst))
        if r.returncode == 0:
            print(f"Pulled {remote} -> {dst} ({dst.stat().st_size} bytes)")
    for cfg in ("/vendor/firmware/wlan/prima/WCNSS_qcom_cfg.ini", "/system/etc/firmware/wlan/prima/WCNSS_qcom_cfg.ini", "/persist/WCNSS_qcom_wlan_nv.bin"):
        dst = wifi_dir / Path(cfg).name
        r = run_adb(args.adb, "pull", cfg, str(dst))
        if r.returncode == 0 and dst.is_file():
            print(f"Pulled {cfg} -> {dst} ({dst.stat().st_size} bytes)")

    run_adb(args.adb, "shell", "umount /mnt/fw_ro 2>/dev/null || true")
    print("Done! Recovery extraction complete.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
