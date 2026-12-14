# Adreno 505 GPU Bring-Up Guide for Xiaomi Redmi Note 5A Prime (`ugg`)

This guide documents how to enable and bring up the **Qualcomm Adreno 505 (`0x05000500`, 136 KiB GMEM)** GPU on `xiaomi,ugg` (`MSM8940`) using `console-ramoops/ios-santoni`'s A505 kernel driver (`SantoniGraphics`, patches `0180`–`0230`) combined with the proven OpenGL ES / Mesa freedreno / EAGL fixes ported from `nonrootus/ios-sweet_k6a` (`sweet` / `sweet_k6a`).

---

## Why `ios-santoni`'s Stock GPU Stack Stalled — What Was Ported from `sweet`

Auditing `ios-santoni` (`531aeac`) against the working Adreno OpenGL ES stack in `nonrootus/ios-sweet_k6a` revealed **six concrete blockers** fixed by `patches/0232-*` and `patches/0233-*`:

| # | Blocker in stock `ios-santoni` | Fix ported from `sweet` (`nonrootus/ios-sweet_k6a`) | Patch |
|---|---|---|---|
| 1 | **SpringBoard CoreImage NULL-GL crash:** Without Metal, `-[CIContext initWithOptions:]` falls back to Apple's OpenGL ES (`CI::GLContext::init`) and crashes on a NULL entry | Inject `libsantoni-ui-loader.dylib` into `SpringBoard` via `kern_exec.c` and swizzle `-[CIContext initWithOptions:]` to force `software_renderer = YES` | `0232` + `0233` |
| 2 | **Re-entrant VFS lookup during dyld selector 90:** `SantoniGraphics.cpp` ran `vnode_lookup()` + `vnode_getattr()` inside `mac_policy_syscall` | Switch to name-cache `vn_getpath()` + `MNT_ROOTFS` + `VREG` verification, admitting both `backboardd` and `SpringBoard` for `DYLD_INSERT_LIBRARIES` while keeping GPU IOKit ownership `backboardd`-only | `0232` |
| 3 | **Mesa BO cache OOM on Santoni's 24 MiB wide pool:** Upstream Mesa 25.0.7 caches up to 64 MiB of freed BOs indefinitely and never purges on allocation failure | Cap `freedreno_bo_cache` to **6 MiB** normal / **2 MiB** coarse and run `fd_device_purge(dev)` + retry on `bo_new() == NULL` | `0233` (`mesa-ios.patch`) |
| 4 | **Wrapped icons (`pixelFormat == 0`) & 10-bit XR10 (`'b3a8'`/`'w30r'`) poisoned the EAGLSharegroup:** `ui_surface.c` only accepted single-plane `'BGRA'` and permanently latched `first_failure` on anything else | Add full upload/readback support for wrapped client surfaces (`0`, BGRA/ABGR) and 10-bit XR10 (`'b3a8'` 2-plane / `'w30r'` 1-plane) | `0233` (`ui_surface.{h,c}`, `ui_eagl.c`) |
| 5 | **Hardcoded 64-texture / 64-shader cap & fatal APPLE extension traps:** CoreAnimation exceeds 64 IOSurfaces/shaders and calls `LabelObjectWithResponsibleProcessAPPLE` / `FramebufferParameterivAPPLE` | Raise capacities (`SGFX_UI_TEXTURES` `64 → 512`, shaders/programs `64 → 256`), add **12 MiB → 8 MiB LRU texture eviction** with transparent refill, and make diagnostic `APPLE` GL calls non-fatal | `0233` (`ui_context.*`, `ui_backend.*`, `ui_dispatch.c`) |
| 6 | **Missing CoreAnimation 20H392 filter uniform hook & `ugg` firmware packing:** `pack_ugg_boot.sh` did not embed `/chosen/santoni-gpu-firmware` (`SGPUA505`) | Port `ugg_ca_uniforms.c` (strictly gated on 20H392 shared cache UUID) and add `extract_ugg_gpu_fw.py` + GPU flags in `pack_ugg_boot.sh` and `patch_ugg_rootfs.sh` | `0233` + `scripts/` |

---

## v24–v35 Live Hardware Breakthroughs (`0239`–`0242`)

After initial EAGL bring-up, live testing on `xiaomi,ugg` resolved all remaining QuartzCore rendering, memory-pool, color, and clock bottlenecks (**9,900+ frames / 14,616 submits** with **zero errors and zero crashes**):

| Patch | Area | Key Changes |
|---|---|---|
| `0239-ugg-gpu-quartzcore-raster.patch` | Kernel PM4 / IR3 / Raster / Descriptors | QuartzCore flush-only `0x46`, GLES 2+3 raster & ASTC `0xc1..0xce` formats, IR3 `FLUT` / `swz` 2-beat / `SAM` WAR / `mad` late-read & `end` pending fixes, companion BO snapshots, same-BO backdrop blur |
| `0240-ugg-eagl-surface-formats-diagnostics.patch` | Userspace EAGL / Shaders | `A008` / `LA08` / `RGhA` IOSurface formats, EAGL cross-thread context migration, QuartzCore shader & GLES2/3 uniform/slot compatibility |
| `0241-ugg-gpu-pool-limits-reopen.patch` | Kernel GPU Clocks, Pool & Performance | **`GPLL3` Adreno 505 clock boost** from `19.2 MHz` XO → **451.2 MHz** (`L=47`, tunable via `santonigpu_mhz=`), **112 MiB** graphics pool, **512 BOs / 160 IBs** (eliminates Control Center `-7 E2BIG`), persistent 8 MiB snapshot pool, deferred single SMMU TLB flush, kernel stack-safety (`< 760 B` combined), clean session reopen & 60 Hz VSync pacing |
| `0242-ugg-userspace-gpu-limits-recovery.patch` | Userspace Mesa / Freedreno / EAGL | Pooled mirror BOs, NEON surface staging, `SKIP_CLEAN` dirty tracking (fixes pink icons without full cache storms), 160-IB / 512-BO client limits, fast EAGL/Mesa cache & OOM recovery |
| `0253-ugg-m1-zero-hitch-aks-log-cleanup.patch` | Kernel Display / AKS / Logs | `fShowHold` → `fRetireHold` leak fix in `vsyncFired()`, pre-allocated MDP5 scanout surface pool, `fZombies > 64` cap, `SweetKeyStore` sel `8`/`32` no-op, quiet console flags (`sweetakslog` / `sweethidlog` / `santonidiaglog` / `uggwcnss_log`), SPMI SID 1 fix |
| `0254-ugg-m2-dual-bank-ram.patch` | Kernel MM / Dual-Bank DMA | Maps Low Bank (`0x10000000`, up to `1866 MiB`) alongside Upper Bank (`0x98000000`, up to `1408 MiB`) across the `[0x84a00000, 0x98000000)` XPU hole via 4K L3 leaves (`PTOV_TABLE_SIZE 12`), and expands `sgpu_dma_pa_allowed()` |
| `0255-ugg-m3-zerocopy-display-eagl.patch` | Kernel + Userspace Zero-Copy Display | `SG_GFX_IMPORT_SURFACE` / `SG_GFX_SURFACE_FENCE` (`DRM_IOCTL_GEM_OPEN` + 64B `FD_DBG_NOTILE` pitchalign in Mesa + `santoni_st_bind_shared_texture_2d`), fence-gated `MDP5 RGB0` `directPresent()` scanout in `SweetFramebuffer` |

---

## Step-by-Step Hardware Bring-Up Ladder

### Stage 0: Extract Adreno 505 Microcode from Your Phone (`ugg`)

In Android or OrangeFox/TWRP recovery (with `/vendor` or `/firmware` mounted), pull `a530_pm4.fw` and `a530_pfp.fw` and pack the validated `SGPUA505` blob:

```bash
python3 scripts/extract_ugg_gpu_fw.py --from-adb --out-dir ./ugg-gpu-fw
```

Or if you already copied `a530_pm4.fw` and `a530_pfp.fw` locally:

```bash
python3 scripts/extract_ugg_gpu_fw.py --fw-dir ./ugg-gpu-fw --out-blob ./ugg-gpu-fw/sgpua505.bin
```

---

### Stage 1: Verify A505 Power & Clocks (`santonigpu=1`) — Works With Your Existing Kernel!

Your existing `kernel/kernel.development.santoni` already contains the A505 kernel driver (`0180`–`0230`). Pack a safe diagnostic Mode-1 image (UI stays on CPU; logs go to `system` head when `--log` is passed):

```bash
bash scripts/pack_ugg_boot.sh \
  --repo ../ios-santoni \
  --dtb ../ugg-pristine.dtb \
  --kernel ../kernel/kernel.development.santoni \
  --out ../ugg-ios-boot-gpu-mode1.img \
  --cpus 4 --log --gpu-mode 1 --gpu-fw ./ugg-gpu-fw
```

RAM-boot via `fastboot boot ../ugg-ios-boot-gpu-mode1.img`, let iOS reach the Lock Screen, then pull the log with `scripts/pull_system_log.py` and confirm:
```text
SANTONI GPU: RESULT pass=1 stage=3 error=0 ... restored=1 ... quiescent=1 smmu_restored=1 power_pending=0
```

---

### Stage 2: Verify A505 Command Processor & Full-Screen Blits (`santonigpu=3 --gpu-render`)

Once Mode 1 passes cleanly:

```bash
bash scripts/pack_ugg_boot.sh \
  --repo ../ios-santoni \
  --dtb ../ugg-pristine.dtb \
  --kernel ../kernel/kernel.development.santoni \
  --out ../ugg-ios-boot-gpu-render.img \
  --cpus 4 --log --gpu-mode 3 --gpu-render --gpu-fw ./ugg-gpu-fw
```

Check the log for:
```text
SANTONI GPU: RENDER RESULT pass=1 phase=12 error=0 submitted=2 completed=2 ... pixels=1843200 width=720 height=1280 stride=3072
```

---

### Stage 3: Build Patched Kernel & Mesa/EAGL Dylibs on GitHub Actions (macOS 15 + Xcode 16.0)

1. Apply the `ugg` GPU patches (`0232` + `0233`, optionally `--with-goodix` for `0231`) to your `ios-santoni` fork:
   ```bash
   bash scripts/apply_ugg_gpu_patches.sh --repo ../ios-santoni
   ```
2. Commit and push to your fork, then trigger two GitHub Actions runs of `.github/workflows/xnu.yml`:
   - **Kernel build:** `userspace_only=false` → download `xnu-kernel` (`kernel.development.santoni`)
   - **Mesa/EAGL build:** `userspace_only=gles` → download `santoni-graphics-gles-*` (contains `libsantoni-eagl.dylib`, `libsantoni-ui-loader.dylib`, `santoni-gles-probe`, and Cortex-A53 ISA audit reports)

---

### Stage 4: Install Mesa/EAGL Stack Into `iosroot.img` & Boot Full Adreno 505 GLES UI

1. Mount `iosroot.img` read-write and install the CI-built dylibs:
   ```bash
   sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot --gpu-gles-dir /path/to/santoni-graphics-gles
   ```
   This installs both dylibs under `/usr/local/lib/santoni-gpu-ui/<sha256>/`, creates `/usr/local/lib/santoni-gpu-ui/libsantoni-ui-loader.dylib` (used by patch `0232` for SpringBoard CoreImage CPU injection), and backs up `com.apple.backboardd.plist` to `.ugg-cpu.orig` before adding `DYLD_INSERT_LIBRARIES`.
2. Sync the delta to `userdata` with `scripts/sync_userdata_diff.py`.
3. Pack and RAM-boot the renderer image (**8 cores, 3.2 GiB dual-bank RAM (`1408 + 1866 MiB`), 60 Hz, 451 MHz GPLL3 default, quiet serial**):
   ```bash
   bash scripts/pack_ugg_boot.sh \
     --repo ../ios-santoni \
     --dtb ../ugg-pristine.dtb \
     --kernel /path/to/patched/kernel.development.santoni \
     --out ../ugg-ios-boot-gpu-gles.img \
     --cpus 8 --mem-mb 1408 --low-mb 1866 --hz 60 --gpu-mode 3 --gpu-renderer --gpu-fw ./ugg-gpu-fw
   fastboot boot ../ugg-ios-boot-gpu-gles.img
   ```
4. **Instant Rollback to CPU Rendering:**
   - Simply RAM-boot your normal CPU image (`ugg-ios-boot-clean.img`, without `--gpu-renderer`): the kernel denies dyld selector 90, so `backboardd` and `SpringBoard` ignore `DYLD_INSERT_LIBRARIES` and fall back to CPU rendering automatically.
   - To remove the plist changes completely:
     ```bash
     sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot --disable-gpu
     ```
