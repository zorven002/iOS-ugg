# Xiaomi Redmi Note 5A Prime (`ugg`) Hardware Reference

Hardware measurements collected from live device tree (`/sys/firmware/devicetree/base`) and stock boot header on `xiaomi,ugg` (MSM8940, 4 GB RAM, 64 GB eMMC), compared against `xiaomi,santoni` (Redmi 4X).

## SoC & Boot Header

| Property | `xiaomi,ugg` Value | Matches `santoni`? |
|---|---|---|
| Compatible | `qcom,msm8940-mtp`, `xiaomi,ugg` | Yes (MSM8940 / MSM8937 family) |
| `qcom,msm-id` | `<0x139 0>` | Yes (`0x139` = MSM8940) |
| `qcom,board-id` | `<8 0>` | MTP variant |
| `qcom,pmic-id` | `<0x10019 0 0 0>` | Yes (PM8937) |
| CPUs | 8× Cortex-A53 (`MIDR 0x410fd034`): Cluster 1 `0x100..0x103`, Cluster 0 `0x000..0x003` | Yes |
| Android Boot Header | v0, `pagesize=2048`, `base=0x80000000`, `kaddr=0x80008000`, `raddr=0x81000000`, `taddr=0x80000100` | Exact match |
| Appended DTB | Must use pristine `xiaomi,ugg` DTB extracted from stock `boot.img` so Qualcomm LK matches `msm-id`/`board-id` | Device-specific |

## Memory Map & Framebuffer

| Region | Physical Address / Size | Notes |
|---|---|---|
| Lower DRAM Bank (`/proc/iomem`) | `0x10000000` – `0x849fffff` (1,866 MiB) | Below Qualcomm carve-out hole |
| Hardware XPU carve-outs | `0x84a00000` – `0x8e9fffff` (160 MiB) | Modem, ADSP, WCNSS, TZ/SMEM |
| Upper DRAM Bank (`/proc/iomem`) | `0x8ea00000` – `0xffffffff` (1,814 MiB) | Ends at 4 GiB (`0xffffffff`); `0xf1100000..0xffffffff` holds Linux CMA/qseecom reserved blocks |
| `splash_region` | `0x90000000`, 20 MiB | Continuous splash framebuffer |
| Active Panel Framebuffer | `0x90001000`, `720×1280`, stride `2160`, 24-bpp BGR | MIPI DSI panel (e.g. `hx_otm1901a`) |
| XNU `PHYS_BASE` / `MEM_SIZE` | `0x98000000` / up to `0x58000000` (**1,408 MiB**) + Low Bank `0x10000000` up to **1,866 MiB** (`3,274 MiB` total) | Upper bank clear of carve-outs & `0xf1100000` tail; `0254` adds Low Bank via `/chosen/dram-low-{base,size}` skipping the `[0x84a00000, 0x98000000)` XPU hole |

## Storage & Partition Layout (64 GB eMMC)

- **Controller:** `7824900.sdhci` (SDCC1 core `0x07824000`, SDHCI registers `0x07824900`)
- **Mode:** `50 MHz`, 8-bit, High-Speed (`HS_TIMING=1`) via `patches/0236-ugg-emmc-50mhz-hs.patch` (safe automatic fallback to `25 MHz`)
- **`system`:** `mmcblk0p47` (7.0 GiB) — untouched when `sweetlog=0`; first 4 MiB used as console log ring only when `sweetlog=1`
- **`userdata`:** `mmcblk0p48` (47.3 GiB) — hosts the 16 GiB case-sensitive journaled HFS+ iOS rootfs (`rd=emmcroot0 emmcrw=1 rootrw=1`)

## Adreno 505 GPU & Clocking

- **GPU:** Qualcomm Adreno 505 (`0x05000500`, 136 KiB GMEM), MMIO `0x01c00000`, SMMU `0x01c40000`
- **Dedicated GPU PLL (`GPLL3`):** `0x01822000`, locked live at `L=47` (**451.2 MHz**, `GFX3D CFG=0x201`) via `patches/0241-ugg-gpu-pool-limits-reopen.patch` (configurable via boot-arg `santonigpu_mhz=`)
- **Graphics Pool:** `112 MiB` DMA pool (`SGPU_DMA_END=0x100000000`), `512` BOs, `160` IBs, persistent `8 MiB` snapshot pool

## WCN3680 / Pronto Wi-Fi Subsystem

- **Pronto Subsystem:** `0x0a21b000` (PAS ID `6`), PIL region `0x8e300000` (`7 MiB`), firmware `/usr/local/lib/wcnss_fw/wcnss.mdt` + `.b00`–`.b11` + `WCNSS_qcom_wlan_nv.bin`
- **SMEM / SMD:** SMEM `0x86300000` (`$TOC`), edge-6 exposes 11 SMD channels including `WCNSS_CTRL` (`cid=10`) and `WLAN_CTRL` (`cid=11`)
- **WCN3680 Iris RF Power & Bus (Verified Live on HW):**
  - 5-wire TLMM bus: `GPIO 76..80` (`func=1`, active `0x87`)
  - PM8937 RPM-SMD (`rpm_requests`) rails & clock: `L5` (`vdddig`, 1.8 V), `L7` (`vddxo`, 1.8 V), `L9` (`vddpa`, 3.3 V), `L19` (`vddrfa`, 1.3 V), `clka5` (`rf_clk2`)
  - Cold Boot Calibration confirmed via `WCNSS_CBC_COMPLETE_IND` (`0x0100000c`) on `WCNSS_CTRL`

## Input Hardware

| Input | Hardware Mapping | Notes |
|---|---|---|
| Power Button | `PM8937` SPMI `0x0200f000`, SID 0, PON `0x800` (`RT_STS 0x810` bit 0) | Works natively via `santoni_keys` |
| Volume Down | `PM8937` PON `RT_STS 0x810` bit 1 (`RESIN`) | Works natively via `santoni_keys` |
| Volume Up | `TLMM GPIO 91` (active-low, pull-up) | Works natively via `santoni_keys` |
| Touchscreen (FocalTech units) | I2C `GPIO 10` (SDA) / `GPIO 11` (SCL), Reset `GPIO 64`, INT `GPIO 65`, addr `0x38` | Works natively with `santonirpm=0` |
| Touchscreen (Goodix GT9xx units) | Same I2C/reset/INT pins, addr `0x5d` or `0x14` | Supported via `patches/0231-ugg-goodix-gt9xx-touch.patch` |
