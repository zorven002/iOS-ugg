# Metal Userland & Unsigned IPA Installer for `ios-ugg` (Adreno 505 / MSM8940)

Ported from [`xiongnemo/hakios-alioth`](https://github.com/xiongnemo/hakios-alioth) (MIT license; see `tools/ugg-metal/air/LICENSE`) and adapted for the Xiaomi Redmi Note 5A Prime (`ugg`, Snapdragon 435 / `MSM8940`, Adreno 505 `0x05000500`, `SantoniGraphics`).

---

## 1. Metal Userland Stack (`tools/ugg-metal/`)

### Architecture
- **`tools/ugg-metal/air/`** — Mesa 25.0.7 AIR (Apple Intermediate Representation) bitcode -> NIR -> `ir3` compiler frontend + Gallium `rwa_*` execution library (`air_metal.c`, `air_metal.h`).
- **`tools/ugg-metal/mesa-patches/`** — Generation-independent AIR/NIR/ir3 patches plus Adreno 505 (`a5xx`) adaptations:
  - `fd5-compute-input.patch` — Implements `fd5_get_compute_state_info()` for A505 (`threadsize_base=32`, 512 single-wide / 1024 double-wide threads per threadgroup) and guards `emit_kernel_params()` when `info->input == NULL`.
  - `ir3-wavesize-require.patch` — Adapts `SUBGROUP_SIZE_REQUIRE_{32,64,128}` to `screen->info->threadsize_base` (32 on A505 vs 64 on A650).
  - `upstream-a6xx-only/` — Keeps alioth's `fd6-*.patch` files for reference only (not applied).
- **`tools/ugg-metal/ios/`** — `SantoniGraphics` transport integration:
  - `santoni-drm-prime-import.patch` — Wires `drmPrimeFDToHandle()` in `tools/santoni-graphics/drm.c` to `SG_GFX_IMPORT_SURFACE` (patch `0255`) so `rwa_texture_from_surface()` imports IOSurfaces zero-copy.
  - `ugg_gpu_bridge.c` — Exports `ugg_gpu_open`, `ugg_gpu_param`, `ugg_gpu_bo_new`, `ugg_gpu_bo_close`, `ugg_gpu_surface_fence`, and `ugg_gpu_chip_id` from `libugg.air.dylib` so `libugg.metal.dylib` shares Mesa's single per-process `SantoniGraphics` client token (instead of opening `HakiosGPU` twice).
- **`tools/ugg-metal/driver/`** — Objective-C Metal driver & loader:
  - `ugg_metal.m` — `UggMetalDevice` (`_MTLDevice` subclass, `Adreno 505 (chip 0x5000500, ugg)`, 1 GiB max working set ceiling, `ugg_gpu_*` bridge).
  - `ugg_drawable.h` / `ugg_drawable.m` — Queries IOSurface geometry via `dlsym(RTLD_DEFAULT, "IOSurfaceGet*")` (no `HakiosGPU` `0x7e` describe selector needed), imports via `rwa_texture_from_surface`, and publishes `SG_GFX_SURFACE_FENCE`.
  - `ugg_mps.m` — Compute-shader implementations of `MPSImageHistogram`, `MPSImageGaussianBlur`, `MPSImageConvolution`, `MPSImageBilinearScale`, and `MPSImageLanczosScale`.
  - `ugg_metal_loader.c` — `libugg.metal-loader.dylib` constructor registering `UggMetalDevice` via `MTLAddDevice` for allow-listed apps (`metal_apps=*` or `/usr/local/etc/ugg-metal-apps`), plus `ugg_statusbar_fix.h` to replace UIKit's red `rdar://45025538` fallback status bar (`_UIStatusBarVisualProvider_Fallback`) with `_UIStatusBarVisualProvider_LegacyPhone` at native `720x1280` resolution.
  - `ugg_metal_test.m` — On-device Metal + `SantoniGraphics` diagnostic binary.

### Building in WSL Ubuntu (or macOS)

1. **Host verification (x86_64 Linux/WSL — no iOS SDK needed):**
   ```bash
   bash tools/ugg-metal/mk-host.sh deps build test
   # Optional: compile every function in a real .metallib to Adreno 505 ISA:
   UGG_METALLIB=/path/to/shaders.metallib bash tools/ugg-metal/mk-host.sh test
   ```
2. **iOS arm64 (Cortex-A53) cross-build:**
   Install an iPhoneOS 16 SDK once (e.g., Theos SDKs) and build:
   ```bash
   git clone --depth 1 https://github.com/theos/sdks.git ~/theos/sdks
   bash tools/ugg-ipa/mk-host.sh   # provides ugg-adhoc-sign for ad-hoc signing if ldid is absent
   bash tools/ugg-metal/mk-ios.sh --santoni ../ios-santoni --sdk ~/theos/sdks/iPhoneOS16.5.sdk
   ```
   Outputs in `~/ugg-metal-ios-out/`: `libugg.air.dylib`, `libugg.metal.dylib`, `libugg.metal-loader.dylib`, `ugg_metal_test`.
3. **Install onto mounted `iosroot.img`:**
   ```bash
   sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot --metal-dir ~/ugg-metal-ios-out
   ```

### Kernel Support for Live Adreno 505 Metal Execution (`0256`–`0259`)
Both Metal admission patches sit on top of `0255` and are strictly opt-in behind boot-arg **`santonigpu_metal=1`** (default `0`, leaving existing GLES/non-Metal boots unchanged), followed by two zero-copy graphics fixes (`0258`–`0259`):
- **`patches/0256-ugg-gpu-multiclient-app-dyld.patch`** — Multi-client `SantoniGraphics` core (`SGPU_GRAPHICS_MAX_CLIENTS=16`, per-BO `owner_tag` isolation on `info`/`cpu`/`free`/`submit`, concurrent shared-`SweetSurface` import across distinct owners, per-client `sgpu_graphics_close_client()` teardown) plus `kern_exec.c` dyld injection of `/usr/local/lib/ugg-metal/libugg.metal-loader.dylib` for apps when `santonigpu_metal=1`.
- **`patches/0257-ugg-gpu-a505-compute-admission.patch`** — Adreno 505 compute PM4/register/state/IR3 admission when `santonigpu_metal=1`: admits `CP_EXEC_CS` (`0x33`) and `CP_EXEC_CS_INDIRECT` (`0x41`), `CP_LOAD_STATE4` (`0x30`) for `SB4_CS_TEX` (5), `SB4_CS_SHADER` (13), and `SB4_CS_SSBO` (15, validating 64-bit `ST4_UBO` BO addresses and marking RW SSBOs written), adds A505 `SP_CS_*` / `HLSQ_CS_*` / `TPL1_CS_TEX_COUNT` registers to `raster_rules[]`, verifies IR3 `cat0 end` framing, and advertises `SGPU_GRAPHICS_CAP_COMPUTE`.
- **`patches/0258-ugg-gpu-zerocopy-2d-array-pitch.patch`** — Allows non-array 2D zero-copy IOSurface imports whose Mesa `layout.layer_size == 0` (`RB_MRT_0_ARRAY_PITCH == 0`) by deriving single-slice byte span `pitch * (bottom + 1)` while preserving full BO ownership bounds checks.
- **`patches/0259-ugg-gpu-zerocopy-dcache-coherency.patch`** — Gates every CPU surface read (`AppleCLCD::present`, `directPresent` fallback, `IOSurfaceRootUserClient::trapLock`) on `santoni_gpu_graphics_wait_seq()` + `sweet_dcache_flush()` (`dc civac`), and flushes CPU cache on scanout pool `bzero`, default buffer creation, `SG_GFX_IMPORT_SURFACE`, and CPU `trapUnlock` for GPU-imported or scanout surfaces (fixing alternating-frame glitches and stale-cache icon/surface artifacts while preserving `backboardd`'s 2-surface swapchain).

Stage patches and pack a Metal-enabled boot image:
```bash
bash scripts/apply_ugg_gpu_patches.sh --repo ../ios-santoni --with-metal
# After rebuilding kernel.development.santoni via CI:
bash scripts/pack_ugg_boot.sh \
  --repo ../ios-santoni --dtb ugg-pristine.dtb --kernel kernel.development.santoni \
  --gpu-fw /path/to/sgpua505.bin --metal --out ./ugg-ios-metal-boot.img
```

Run host kernel contract tests (`O0`, `O2`, `ASan+UBSan` with `-Wall -Wextra -Werror`):
```bash
python3 tests/test_ugg_metal_kernel.py
```

---

## 2. Unsigned IPA Installer with Entitlements & App Data Backup (`tools/ugg-ipa/`)

Ported from `hakios-alioth`'s `adhoc_sign.c`, `ipainstall.m`, and `IPAInstaller.app`.

### Offline / Host Tool (`tools/ugg-ipa/ugg_ipa_tool.py`)
Build the pure-C Mach-O arm64 ad-hoc signer once in WSL/Linux (no iOS SDK required):
```bash
bash tools/ugg-ipa/mk-host.sh
```

Commands:
```bash
# Inspect architecture, encryption, signature, minOS, dylibs, and entitlements
python3 tools/ugg-ipa/ugg_ipa_tool.py inspect MyApp.ipa

# Presign an unsigned/decrypted IPA with XML + DER entitlements (preserves existing or generates
# application-identifier, AppGroup, Keychain, iCloud/CloudKit, and aps-environment)
python3 tools/ugg-ipa/ugg_ipa_tool.py presign MyApp.ipa MyApp-signed.ipa

# Install + sign directly into a mounted iosroot.img (optionally restoring saved state)
sudo python3 tools/ugg-ipa/ugg_ipa_tool.py install /mnt/iosroot MyApp.ipa --state MyApp-state.zip

# Backup an app's Data container + AppGroup containers to a portable zip
# (100% compatible with on-device `ipainstall -S` / `-s`)
sudo python3 tools/ugg-ipa/ugg_ipa_tool.py backup /mnt/iosroot com.example.app MyApp-state.zip

# Restore saved Data + AppGroup containers into a mounted iosroot.img
sudo python3 tools/ugg-ipa/ugg_ipa_tool.py restore /mnt/iosroot com.example.app MyApp-state.zip
```

`scripts/patch_ugg_rootfs.sh --ipa MyApp.ipa [--ipa-state MyApp-state.zip]` automatically uses `ugg_ipa_tool.py` when `ugg-adhoc-sign` is built.

### On-Device Daemon & App (`ipainstall` + `IPAInstaller.app`)
Build for iOS arm64 in WSL (with an iPhoneOS 16 SDK) or macOS:
```bash
bash tools/ugg-ipa/mk-ios.sh --sdk ~/theos/sdks/iPhoneOS16.5.sdk
sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot --ipa-installer-dir ~/ugg-ipa-ios-out
```
Installs `/usr/local/bin/ipainstall`, `/Library/LaunchDaemons/com.ugg.apps.plist`, `/usr/local/share/ugg-apps/IPAInstaller.app`, and `/Applications/IPAInstaller.app`.

---

## 3. App Store AMS Unblock Hook (`tools/ugg-store/`)

Ported from `hakios-alioth`'s `userland/src/inject_store.c` and `store_test.m`:
- **`tools/ugg-store/ugg_store.c`** -> `/usr/local/lib/ugg-store/libugg.store.dylib` — Injected by kernel patch `0256` into `appstored`, `itunesstored`, and `/Applications/AppStore.app/AppStore` when `santonigpu_metal=1` (or `santonigpu_store=1`). Breaks the three deadlocks that otherwise leave `AppStore.app` stuck on "Loading" forever on non-Apple hardware:
  1. Answers `ACAccount`/`AMSBag*` storefront getters with `/usr/local/etc/ugg-storefront` (default US `143441-1,29`).
  2. Returns immediately from `-[AMSUserAgent _sharedComponentFairPlayDeviceType]` instead of hanging forever on `com.apple.fairplayd.H2`.
  3. Breaks circular `_ams_localiTunesAccountAfterUpdatingStorefront:` / `_updateStorefrontInLocalAccount:` and signed-out `ams_addCookiesForAccount:...:cleanupGlobalCookies:` waits.
- **`tools/ugg-store/ugg_store_test.m`** -> `/usr/local/bin/ugg_store_test` — Signed with `ugg_store_test.entitlements` to inspect `accountsd` and `ams_localiTunesAccount` on device.

Build & install:
```bash
bash tools/ugg-store/mk-ios.sh --sdk ~/theos/sdks/iPhoneOS16.5.sdk
sudo bash scripts/patch_ugg_rootfs.sh /mnt/iosroot --store-dir ~/ugg-store-ios-out
```
Note: `libugg.store.dylib` unblocks App Store bag loading and storefront browsing; installing signed App Store purchases still requires Apple FairPlay hardware keys, so use `IPAInstaller.app` / `ipainstall` for installing IPAs.
