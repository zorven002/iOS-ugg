# iOS-ugg

Experimental **iOS 16.7.16 (`20H392`) / XNU 8796** port and bring-up toolkit for the **Xiaomi Redmi Note 5A Prime (`ugg`, Qualcomm Snapdragon 435 / `MSM8940`)**, built on top of [`console-ramoops/ios-santoni`](https://github.com/console-ramoops/ios-santoni) and [`dipa-studio/ios-sweet`](https://github.com/dipa-studio/ios-sweet).

> **Disclaimer:** This repository contains **only open-source patches, documentation, and build/flashing scripts**. No Apple IPSW files, DMGs, device trees (`d22ap.adt`), XNU binaries, or personal device partitions/EFS backups are included or distributed here. You must supply Apple's iOS 16.7.16 (`iPhone10,3` / `D22AP`) IPSW and your own stock `boot.img` DTB locally.

---

## Verified Hardware Status (`xiaomi,ugg`)

Tested on **Xiaomi Redmi Note 5A Prime (`ugg`, MSM8940, 4 GB RAM, 64 GB eMMC)**:

| Area | Status | Notes |
|---|---|---|
| Bare-metal shim & XNU 8796 | **Working** | Temporary RAM boot via `fastboot boot` (stock Android `boot` & `recovery` untouched) |
| CPU / SMP & Clocks | **Working (`cpus=8`, 1.4/1.09 GHz)** | 8× Cortex-A53 (`cpu0..3` @ 1401.6 MHz + `cpu4..7` @ 1094.4 MHz, CCI 400 MHz) via `patches/0234-ugg-shim-cluster0-pll-boost.patch` |
| RAM Expansion | **Working (`1408 MiB` + `1866 MiB` dual-bank = `3274 MiB`)** | Dual-bank MSM8940 RAM (`0x98000000` upper + `0x10000000` low) across `[0x84a00000, 0x98000000)` XPU hole (`patches/0235`, `0254`) |
| Internal eMMC 5.1 (`7824900.sdhci`) | **Working (50 MHz 8-bit HS RW)** | 2× eMMC speedup (`50 MHz` 8-bit HS, `patches/0236-ugg-emmc-50mhz-hs.patch`); mounts 16 GiB HFS+ rootfs on `userdata` (`mmcblk0p48`) |
| Display (`720×1280` 24-bpp BGR) | **Working (`60 Hz`, zero-hitch scanout)** | Continuous splash framebuffer at `0x90001000`, `vsyncFired()` `fShowHold -> fRetireHold`, boot-time pre-allocated scanout pool (`0253`), MDP5 `RGB0` zero-copy EAGL direct scanout (`0255`), full iOS animations ON |
| Touchscreen | **Working** | FocalTech (`0x38`) priority + Goodix GT9xx (`0x5d`/`0x14`) fallback (`patches/0231-ugg-goodix-gt9xx-touch.patch`) |
| Physical Buttons | **Working** | Power (`PM8937 PON 0x810` bit 0), Vol Down (bit 1), Vol Up (`TLMM GPIO 91` active-low) |
| iOS 16.7.16 UI & Activation | **Working** | `launchd`, 43 `dyld_shared_cache` slices, `backboardd`, `SpringBoard`, auto-skipped Setup.app (`com.apple.purplebuddy.plist`), native `mobileactivationd` activation, 48 stock wallpapers (`720p` `logicalScreenClass='any'`), offline `.ipa` sideloading |
| Adreno 505 GPU | **Working Live (`451 MHz GPLL3`, 60 Hz, Zero-Copy)** | Hardware-accelerated OpenGL ES 2+3 UI via `libsantoni-eagl.dylib` + Mesa freedreno (`backboardd`) & SpringBoard CoreImage CPU fallback; `GPLL3` boosted live to **451.2 MHz** (`L=47`), 112 MiB pool / 512 BOs / 160 IBs, dual-bank DMA (`0254`), zero-copy `MDP5 RGB0` scanout + `SG_GFX_IMPORT_SURFACE` / `SG_GFX_SURFACE_FENCE` (`0255`) |
| WCN3680 / Pronto Wi-Fi | **In Progress (Stage 1–2 + Iris RF + CBC Verified on HW)** | GCC CE1 clocks, TZ PIL (`PAS_INIT_IMAGE`, `PAS_MEM_SETUP`, 7 ELF segments @ `0x8e300000`, `PAS_AUTH_AND_RESET(id=6) rc=0`), 5-wire TLMM (`GPIO 76..80`), all 5 RPM-SMD Iris RF rails + clock (`L5 1.8V`, `L7 1.8V`, `L9 3.3V`, `L19 1.3V`, `rf_clk2`), all 11 SMD edge-6 channels (`WCNSS_CTRL`, `WLAN_CTRL`), and Cold Boot Calibration (`WCNSS_CBC_COMPLETE_IND`) **verified live on HW** (`patches/0238-ugg-wcnss-probe.patch`); next: `WCNSS_CTRL` NV download + `WLAN_CTRL HAL_START` / DXE |
| USB Networking (`ue0` ECM) | **Experimental** | ChipIdea USB ECM probe (`192.168.7.2/24`, `patches/0237-ugg-chipidea-usb-ecm.patch`) — HS bus reset verified, EP0 setup debugging pending |
| Audio / Cellular | **Not working** | No audio or baseband drivers yet |

---

## Key `ugg` Discoveries & Fixes

1. **Exact `santoni` Hardware Alignment:** `ugg` (`MSM8940`) shares `santoni`'s (`MSM8937`/`MSM8940`) `splash_region` (`0x90000000`, active framebuffer `0x90001000` 720×1280 24-bpp BGR), XPU carve-out ceiling (`0x8ea00000` < `PHYS_BASE 0x98000000`), SDCC1 eMMC (`0x07824900`), SPMI (`0x0200f000`), PM8937 PON (`0x800`), and Vol Up (`GPIO 91`). Only the appended Qualcomm DTB must be replaced with `ugg`'s pristine `xiaomi,ugg` DTB extracted from stock `boot.img`.
2. **Required `/System/Volumes/VM` Swap Directory:** Because `santoni`/`sweet` XNU is built on the macOS configuration (`XNU_TARGET_OS_OSX`), its VM swapfile path is hardcoded to **`/System/Volumes/VM/swapfile`** (not `/private/var/vm`). Creating `/System/Volumes/VM` (`root:wheel`, `0755`) eliminates `Failed to open swap file 2` (`ENOENT`) and prevents Jetsam memory-pressure thrashing under the 640 MiB bootstrap pmap budget.
3. **One-Time First-Boot App Registration (~15–20 min):** Even with `DataMigration` skipped (`LastSystemVersion = 20H392`), on a brand-new rootfs `installd` creates containers alphabetically (**A → Z**) for all ~150+ built-in system apps and extensions behind the Apple logo (~15–20 minutes on `cpus=4`). **Do not interrupt or re-sync `userdata` during this first boot** — once it completes, subsequent boots take **~1–2 minutes**.
4. **Goodix GT9xx Fallback Patch (`patches/0231-ugg-goodix-gt9xx-touch.patch`):** Some `ugg` panels ship with Goodix GT9xx (`0x5d`/`0x14`) instead of FocalTech (`0x38`). The included patch adds clean GT9xx fallback probing & multi-touch reporting while preserving FocalTech behavior and passing all 75/75 `test_santoni_touch.py` + 5/5 simulated GT9xx I2C-slave tests.

---

## Repository Layout

```text
ios-ugg/
├── README.md
├── LICENSE
├── .gitignore
├── docs/
│   ├── hardware-ugg.md                        # MSM8940 / xiaomi,ugg memory, MMIO & partition map
│   ├── gpu-ugg.md                             # Adreno 505 GPU bring-up ladder & sweet-ported GLES/EAGL guide
│   └── metal-and-ipa-ugg.md                   # Adreno 505 Metal userland/kernel, unsigned IPA installer & App Store hook
├── patches/
│   ├── 0231-ugg-goodix-gt9xx-touch.patch               # FocalTech-priority + Goodix GT9xx fallback touch driver
│   ├── 0232-ugg-gpu-springboard-coreimage-dyld.patch   # backboardd + SpringBoard GPU dylib injection & dyld policy
│   ├── 0233-ugg-sweet-eagl-mesa-gpu-fixes.patch        # Mesa BO pressure, XR10/wrapped surfaces, LRU budget, CA uniforms
│   ├── 0234-ugg-shim-cluster0-pll-boost.patch          # 8-core max clocks (1401.6/1094.4 MHz) shim PLL boost
│   ├── 0235-ugg-ram-gpu-dma-ceiling.patch              # 1 GiB RAM GPU DMA ceiling (4 GiB) + 15s GPU worker startup
│   ├── 0236-ugg-emmc-50mhz-hs.patch                    # SDCC1 eMMC 50 MHz 8-bit High-Speed (2x speedup)
│   ├── 0237-ugg-chipidea-usb-ecm.patch                 # Experimental ChipIdea USB CDC-ECM (ue0 192.168.7.2/24)
│   ├── 0238-ugg-wcnss-probe.patch                      # WCN3680/Pronto Wi-Fi TZ PIL, 5-wire TLMM, RPM-SMD Iris RF, SMEM/SMD
│   ├── 0239-ugg-gpu-quartzcore-raster.patch            # QuartzCore flush-only 0x46, GLES 2+3 raster/IR3/descriptor rules
│   ├── 0240-ugg-eagl-surface-formats-diagnostics.patch # A008/LA08/RGhA surfaces, EAGL thread migration & QuartzCore shaders
│   ├── 0241-ugg-gpu-pool-limits-reopen.patch           # 451 MHz GPLL3 GPU boost, 112 MiB pool, 512 BOs, 160 IBs, snap pool
│   ├── 0242-ugg-userspace-gpu-limits-recovery.patch    # Pooled mirror BOs, NEON surface staging, SKIP_CLEAN, fast Mesa cache
│   ├── 0250-ugg-audio-adsp-wcd.patch                   # WCD/ADSP audio HAL & kernel support
│   ├── 0251-ugg-gpu-cpu-rtc-mdp-perf.patch             # GPU/CPU/RTC/MDP perf improvements
│   ├── 0252-ugg-mdp5-flip-cci-audio-gpu-opt.patch      # MDP5 flip/CCI/audio/GPU tuning
│   ├── 0253-ugg-m1-zero-hitch-aks-log-cleanup.patch    # M1: fRetireHold leak fix, pre-alloc scanout pool, AKS no-ops, quiet log flags
│   ├── 0254-ugg-m2-dual-bank-ram.patch                 # M2: dual-bank MSM8940 RAM (0x10000000 low + 0x98000000 upper), dual-bank GPU DMA
│   ├── 0255-ugg-m3-zerocopy-display-eagl.patch         # M3: zero-copy MDP5 RGB0 directPresent & SG_GFX_IMPORT_SURFACE / FENCE
│   ├── 0256-ugg-gpu-multiclient-app-dyld.patch         # Opt-in multi-client SantoniGraphics & Metal/AppStore dyld injection
│   └── 0257-ugg-gpu-a505-compute-admission.patch       # Opt-in Adreno 505 compute PM4/register/state/IR3 admission
├── tools/
│   ├── ugg-metal/                                      # Mesa 25.0.7 AIR->NIR->ir3 (A505) + UggMetalDevice + loader
│   ├── ugg-ipa/                                        # Unsigned IPA ad-hoc signer, entitlements, backup/restore & IPAInstaller.app
│   └── ugg-store/                                      # App Store AMS unblock hook (libugg.store.dylib) & ugg_store_test
├── tests/
│   ├── test_ugg_features.py                            # Host verification for 0235–0238 kernel patches
│   ├── test_ugg_goodix.c                               # Standalone simulated Goodix GT9xx I2C-slave unit test
│   ├── test_ugg_gpu_fixes.c                            # Standalone host C/UBSan test for XR10, wrapped ABGR & LRU budget
│   ├── test_ugg_gpu_kernel.c                           # Kernel raster/IR3/PM4/descriptor contract tests (C)
│   ├── test_ugg_gpu_kernel.py                          # Host Clang O0/O2/UBSan runner for 0239 kernel GPU contracts
│   ├── test_ugg_metal_kernel.c                         # Kernel multi-client (0256) & A505 compute (0257) contract tests (C)
│   ├── test_ugg_metal_kernel.py                        # Host Clang O0/O2/ASan+UBSan runner for 0256/0257 kernel contracts
│   └── test_ugg_gpu_packaging.py                       # Firmware SGPUA505, ADT injection, patch apply & cmdline unit tests
└── scripts/
    ├── apply_ugg_gpu_patches.sh                        # Stage/apply/revert all ugg kernel, shim & userspace patches onto ios-santoni
    ├── extract_ugg_gpu_fw.py                           # Pull/validate a530_pm4.fw + a530_pfp.fw & pack SGPUA505 ADT blob
    ├── pack_ugg_boot.sh                                # Build ugg shim + ADT (+ GPU firmware/flags) + RAM-bootable boot.img
    ├── patch_ugg_rootfs.sh                             # Apply /System/Volumes/VM, migration/Setup skip, wallpapers, IPA & GPU dylibs
    ├── pull_system_log.py                              # Pull 4 MiB persistent boot log from system & safely restore system head
    ├── pull_ugg_recovery_info.py                       # Collect live ugg DTB, /proc/iomem & firmware info from recovery
    └── sync_userdata_diff.py                           # Fast 4-way parallel 64 MiB block-diff userdata sync & verify
```

---

## Quick Start Guide

### 1. Prerequisites
- Unlocked bootloader + **OrangeFox** or **TWRP** recovery on Redmi Note 5A Prime (`ugg`)
- `adb` and `fastboot` on host PC
- Linux or WSL 2 Ubuntu with: `clang`, `lld`, `llvm`, `python3`, `python3-yaml`, `hfsprogs`, `apfs-fuse`, `lzfse`, `libheif-examples` (`heif-convert`), `libheif-plugin-libde265`, and kernel `hfsplus` module (or KVM micro-VM on WSL 2)
- Local clone of [`console-ramoops/ios-santoni`](https://github.com/console-ramoops/ios-santoni) (`santoni` branch) + XNU kernel binary (`kernel.development.santoni`)
- Apple's official iOS 16.7.16 (`20H392`) IPSW for `iPhone10,3` (`D22AP`)

### 2. Full Safety Backup (Mandatory!)
Before touching `userdata`, back up your critical partitions from Recovery over ADB:
- `persist`, `modem`, `dsp`, `modemst1`, `modemst2`, `fsg`, `fsc` (EFS / IMEI)
- `boot`, `recovery`, `aboot`, `splash`, `sec`, `misc`
- First 8 MiB of `system` (`dd if=/dev/block/by-name/system of=/tmp/system_head8m.img bs=1048576 count=8`) if you plan to use `sweetlog=1`

Extract the pristine `xiaomi,ugg` DTB from your stock `boot.img` (it lives right after the stock Android kernel image) and save it as `ugg-pristine.dtb`.

### 3. Build & Patch the 16 GiB HFS+ Rootfs
1. Extract `DeviceTree.d22ap.im4p` from the `iPhone10,3` 16.7.16 IPSW and decode it to `ios-santoni/research/ipsw-x/d22ap.adt`.
2. Build the base 16 GiB case-sensitive journaled HFS+ image (`iosroot.img`) using `ios-santoni/tools/mkiosroot.sh` and `ios-santoni/tools/sweet-root-tweaks.py`.
3. Mount `iosroot.img` read-write (`mount -t hfsplus -o loop,force`) and run `scripts/patch_ugg_rootfs.sh`:
   ```bash
   sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot --wallpapers --ipa /path/to/iSH.ipa
   ```
   This creates `/System/Volumes/VM` (fixing XNU swap), seeds `com.apple.migration.plist` (`LastSystemVersion=20H392`), converts all 48 `.HEIC` stock wallpaper layers to `.png`, and optionally installs an offline ARM64 `.ipa` into `/Applications/`.
4. Unmount cleanly and run `fsck.hfsplus -f -y iosroot.img`.

### 4. Pack the `ugg` RAM-Boot Image
```bash
bash scripts/pack_ugg_boot.sh \
  --repo /path/to/ios-santoni \
  --dtb /path/to/ugg-pristine.dtb \
  --kernel /path/to/kernel.development.santoni \
  --out ./ugg-ios-boot.img \
  --cpus 8 --mem-mb 1408 --low-mb 1866 --hz 60 \
  --gpu-mode 3 --gpu-fw /path/to/gpu_fw --gpu-renderer
```
Default boot uses quiet logging (`serial=0`); pass `--log` (`serial=3 -v sweetlog=1`), `--verbose`, or `--diag` (`sweetakslog=1 sweethidlog=1 santonidiaglog=1 uggwcnss_log=1`) only when debugging (and restore `system_head8m.img` with `scripts/pull_system_log.py` after `--log`).

### 5. Flash `userdata` & RAM-Boot iOS 16
> **Warning:** Writing `iosroot.img` to `userdata` (`mmcblk0p48`) replaces Android's `/data` partition. Back up personal data first.

1. In OrangeFox Recovery, sync `iosroot.img` to `userdata`:
   ```bash
   python3 scripts/sync_userdata_diff.py --img iosroot.img --block /dev/block/mmcblk0p48 --boot ugg-ios-boot.img
   ```
2. On the **first boot**, keep the phone plugged in on the Apple logo for **~15–20 minutes** while `installd` creates the initial app containers (**A → Z**). Once finished, the iOS 16 Lock Screen will appear.
3. All future boots via `fastboot boot ugg-ios-boot.img` take **~1–2 minutes**.

### 6. Returning to Android Safely
Because Android's `boot`, `recovery`, and `system` partitions are never overwritten (when using `sweetlog=0` or after restoring `system_head8m.img`):
1. Hold **`Power + Vol Up`** to enter **OrangeFox Recovery**.
2. Go to **Wipe → Format Data** (type `yes`) to restore an `ext4`/`f2fs` Android `/data` partition.
3. Reboot to System — Android boots normally.

---

## Credits & Upstream Projects

- [`console-ramoops/ios-santoni`](https://github.com/console-ramoops/ios-santoni) — MSM8937/MSM8940 XNU 8796 kernel patches, SDHCI eMMC, 24-bpp `AppleCLCD`, FocalTech touch, and button drivers
- [`dipa-studio/ios-sweet`](https://github.com/dipa-studio/ios-sweet) — Original XNU 8796 Android bring-up, IOSurface/IOMFB, HID, AMFI, and rootfs tooling
- [`xiongnemo/hakios-alioth`](https://github.com/xiongnemo/hakios-alioth) — Inspiration for offline `.ipa` sideloading workflows
- [`sgan81/apfs-fuse`](https://github.com/sgan81/apfs-fuse) — Reading Apple APFS IPSW disk images on Linux
- Apple Open Source — XNU 8796.141.3 & IOHIDFamily

## License

MIT License — see [LICENSE](LICENSE).
