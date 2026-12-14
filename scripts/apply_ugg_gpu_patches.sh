#!/usr/bin/env bash
# Stage/apply the ugg Adreno 505 GPU + touch patches onto an ios-santoni checkout
# before triggering GitHub Actions CI (kernel + userspace_only=gles builds).
#
# Usage:
#   bash scripts/apply_ugg_gpu_patches.sh --repo /path/to/ios-santoni [--check | --revert] [--with-goodix] [--with-perf-net] [--with-metal | --no-metal]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
UGG_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO=""
MODE="apply"
WITH_GOODIX=0
WITH_PERF_NET=1
WITH_METAL=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --repo)          REPO="$(realpath "$2")"; shift 2 ;;
        --check)         MODE="check"; shift ;;
        --revert)        MODE="revert"; shift ;;
        --with-goodix)   WITH_GOODIX=1; shift ;;
        --gpu-only)      WITH_PERF_NET=0; shift ;;
        --with-perf-net) WITH_PERF_NET=1; shift ;;
        --with-metal)    WITH_METAL=1; shift ;;
        --no-metal)      WITH_METAL=0; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

[[ -d "$REPO/xnu/patches" && -d "$REPO/tools/santoni-graphics" ]] || {
    echo "Error: --repo must point to an ios-santoni checkout" >&2
    exit 1
}

P_GOODIX="$UGG_ROOT/patches/0231-ugg-goodix-gt9xx-touch.patch"
P_KERNEL="$UGG_ROOT/patches/0232-ugg-gpu-springboard-coreimage-dyld.patch"
P_KERNEL_RASTER="$UGG_ROOT/patches/0239-ugg-gpu-quartzcore-raster.patch"
P_KERNEL_POOL="$UGG_ROOT/patches/0241-ugg-gpu-pool-limits-reopen.patch"
P_SHIM="$UGG_ROOT/patches/0234-ugg-shim-cluster0-pll-boost.patch"
P_USER="$UGG_ROOT/patches/0233-ugg-sweet-eagl-mesa-gpu-fixes.patch"
P_USER_EAGL="$UGG_ROOT/patches/0240-ugg-eagl-surface-formats-diagnostics.patch"
P_USER_POOL="$UGG_ROOT/patches/0242-ugg-userspace-gpu-limits-recovery.patch"
P_EXTRA_KERNEL=(
    "$UGG_ROOT/patches/0235-ugg-ram-gpu-dma-ceiling.patch"
    "$UGG_ROOT/patches/0236-ugg-emmc-50mhz-hs.patch"
    "$UGG_ROOT/patches/0237-ugg-chipidea-usb-ecm.patch"
    "$UGG_ROOT/patches/0238-ugg-wcnss-probe.patch"
    "$UGG_ROOT/patches/0243-ugg-net-privs.patch"
    "$UGG_ROOT/patches/0244-ugg-wifi-ioreg.patch"
    "$UGG_ROOT/patches/0245-ugg-scale-native-panel.patch"
)
P_METAL_KERNEL=(
    "$UGG_ROOT/patches/0256-ugg-gpu-multiclient-app-dyld.patch"
    "$UGG_ROOT/patches/0257-ugg-gpu-a505-compute-admission.patch"
    "$UGG_ROOT/patches/0258-ugg-gpu-zerocopy-2d-array-pitch.patch"
    "$UGG_ROOT/patches/0259-ugg-gpu-zerocopy-dcache-coherency.patch"
)

case "$MODE" in
    check)
        echo "== Checking 0233/0234/0240/0242 userspace/shim patches against $REPO =="
        if ! git -C "$REPO" apply --reverse --check "$P_SHIM" 2>/dev/null; then
            git -C "$REPO" apply --check "$P_SHIM"
        fi
        if git -C "$REPO" apply --reverse --check "$P_USER_POOL" 2>/dev/null; then
            echo "OK: 0233->0240->0242 userspace stack already applied."
        elif git -C "$REPO" apply --reverse --check "$P_USER_EAGL" 2>/dev/null; then
            git -C "$REPO" apply --check "$P_USER_POOL"
            echo "OK: 0233->0240 applied and 0242 applies cleanly."
        elif git -C "$REPO" apply --reverse --check "$P_USER" 2>/dev/null; then
            git -C "$REPO" apply --check "$P_USER_EAGL"
            echo "OK: 0233 applied and 0240 applies cleanly."
        else
            git -C "$REPO" apply --check "$P_USER"
            echo "OK: 0233 applies cleanly to base tree."
        fi
        echo "OK: 0233/0234/0240/0242 check cleanly."
        echo "== Checking kernel patches present =="
        test -s "$P_KERNEL" && echo "OK: $(basename "$P_KERNEL") present."
        test -s "$P_KERNEL_RASTER" && echo "OK: $(basename "$P_KERNEL_RASTER") present."
        test -s "$P_KERNEL_POOL" && echo "OK: $(basename "$P_KERNEL_POOL") present."
        for p in "${P_EXTRA_KERNEL[@]}"; do
            test -s "$p" && echo "OK: $(basename "$p") present."
        done
        if [[ "$WITH_METAL" -eq 1 ]]; then
            for p in "${P_METAL_KERNEL[@]}"; do
                test -s "$p" && echo "OK: $(basename "$p") present."
            done
        fi
        ;;
    apply)
        if [[ "$WITH_GOODIX" -eq 1 ]]; then
            cp -f "$P_GOODIX" "$REPO/xnu/patches/"
            echo "Staged $(basename "$P_GOODIX") -> $REPO/xnu/patches/"
        fi
        cp -f "$P_KERNEL" "$REPO/xnu/patches/"
        echo "Staged $(basename "$P_KERNEL") -> $REPO/xnu/patches/"
        cp -f "$P_KERNEL_RASTER" "$REPO/xnu/patches/"
        echo "Staged $(basename "$P_KERNEL_RASTER") -> $REPO/xnu/patches/"
        cp -f "$P_KERNEL_POOL" "$REPO/xnu/patches/"
        echo "Staged $(basename "$P_KERNEL_POOL") -> $REPO/xnu/patches/"
        if [[ "$WITH_PERF_NET" -eq 1 ]]; then
            for p in "${P_EXTRA_KERNEL[@]}"; do
                cp -f "$p" "$REPO/xnu/patches/"
                echo "Staged $(basename "$p") -> $REPO/xnu/patches/"
            done
            if git -C "$REPO" apply --reverse --check "$P_SHIM" 2>/dev/null; then
                echo "0234 shim PLL boost patch already applied."
            else
                git -C "$REPO" apply "$P_SHIM"
                echo "Applied $(basename "$P_SHIM") to $REPO"
            fi
        fi
        if [[ "$WITH_METAL" -eq 1 ]]; then
            for p in "${P_METAL_KERNEL[@]}"; do
                cp -f "$p" "$REPO/xnu/patches/"
                echo "Staged $(basename "$p") -> $REPO/xnu/patches/"
            done
        fi
        if git -C "$REPO" apply --reverse --check "$P_USER_POOL" 2>/dev/null; then
            echo "0233+0240+0242 userspace/Mesa GPU stack already applied."
        else
            if git -C "$REPO" apply --reverse --check "$P_USER_EAGL" 2>/dev/null; then
                echo "0233+0240 already applied."
            else
                if git -C "$REPO" apply --reverse --check "$P_USER" 2>/dev/null; then
                    echo "0233 userspace/Mesa patch already applied."
                else
                    git -C "$REPO" apply "$P_USER"
                    echo "Applied $(basename "$P_USER") to $REPO"
                fi
                git -C "$REPO" apply "$P_USER_EAGL"
                echo "Applied $(basename "$P_USER_EAGL") to $REPO"
            fi
            git -C "$REPO" apply "$P_USER_POOL"
            echo "Applied $(basename "$P_USER_POOL") to $REPO"
        fi
        echo "Done! Next: push to your fork and run GitHub Actions:"
        echo "  1) Workflow 'xnu' with userspace_only=false  (builds patched kernel.development.santoni)"
        echo "  2) Workflow 'xnu' with userspace_only=gles   (builds libsantoni-eagl.dylib + libsantoni-ui-loader.dylib)"
        ;;
    revert)
        rm -f "$REPO/xnu/patches/$(basename "$P_KERNEL")"
        rm -f "$REPO/xnu/patches/$(basename "$P_KERNEL_RASTER")"
        rm -f "$REPO/xnu/patches/$(basename "$P_KERNEL_POOL")"
        for p in "${P_EXTRA_KERNEL[@]}"; do
            rm -f "$REPO/xnu/patches/$(basename "$p")"
        done
        for p in "${P_METAL_KERNEL[@]}"; do
            rm -f "$REPO/xnu/patches/$(basename "$p")"
        done
        if [[ "$WITH_GOODIX" -eq 1 ]]; then
            rm -f "$REPO/xnu/patches/$(basename "$P_GOODIX")"
        fi
        if git -C "$REPO" apply --reverse --check "$P_USER_POOL" 2>/dev/null; then
            git -C "$REPO" apply --reverse "$P_USER_POOL"
            echo "Reverted $(basename "$P_USER_POOL")"
        fi
        if git -C "$REPO" apply --reverse --check "$P_USER_EAGL" 2>/dev/null; then
            git -C "$REPO" apply --reverse "$P_USER_EAGL"
            echo "Reverted $(basename "$P_USER_EAGL")"
        fi
        if git -C "$REPO" apply --reverse --check "$P_SHIM" 2>/dev/null; then
            git -C "$REPO" apply --reverse "$P_SHIM"
            echo "Reverted $(basename "$P_SHIM")"
        fi
        if git -C "$REPO" apply --reverse --check "$P_USER" 2>/dev/null; then
            git -C "$REPO" apply --reverse "$P_USER"
            echo "Reverted $(basename "$P_USER")"
        fi
        echo "Reverted ugg patches from $REPO"
        ;;
esac
