#!/usr/bin/env bash
# Build and pack a RAM-bootable Android boot.img v0 for Xiaomi Redmi Note 5A Prime (ugg).
#
# Usage:
#   bash scripts/pack_ugg_boot.sh \
#     --repo /path/to/ios-santoni \
#     --dtb /path/to/ugg-pristine.dtb \
#     --kernel /path/to/kernel.development.santoni \
#     --out ./ugg-ios-boot.img \
#     [--cpus 4|8] [--mem-mb 640|1024|1664] [--hz 30|45|60] [--log] [--verbose] \
#     [--gpu-mode 0|1|2|3] [--gpu-fw /path/to/fw_dir_or_sgpua505.bin] \
#     [--gpu-render] [--gpu-ui-copy] [--gpu-renderer] [--extra-args "..."]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO=""
DTB=""
KERNEL=""
OUT="./ugg-ios-boot.img"
CPUS=8
MEM_MB=640
FB_HZ=45
SWEETLOG=0
NOCONSOLE=1
GPU_MODE=0
GPU_FW=""
GPU_RENDER=0
GPU_UI_COPY=0
GPU_RENDERER=0
EXTRA_ARGS=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --repo)         REPO="$(realpath "$2")"; shift 2 ;;
        --dtb)          DTB="$(realpath "$2")"; shift 2 ;;
        --kernel)       KERNEL="$(realpath "$2")"; shift 2 ;;
        --out)          OUT="$2"; shift 2 ;;
        --cpus)         CPUS="$2"; shift 2 ;;
        --mem-mb)       MEM_MB="$2"; shift 2 ;;
        --hz)           FB_HZ="$2"; shift 2 ;;
        --log)          SWEETLOG=1; shift ;;
        --verbose)      NOCONSOLE=0; shift ;;
        --gpu-mode)     GPU_MODE="$2"; shift 2 ;;
        --gpu-fw)       GPU_FW="$(realpath "$2")"; shift 2 ;;
        --gpu-render)   GPU_RENDER=1; shift ;;
        --gpu-ui-copy)  GPU_UI_COPY=1; GPU_RENDER=1; shift ;;
        --gpu-renderer) GPU_RENDERER=1; GPU_RENDER=1; shift ;;
        --extra-args)   EXTRA_ARGS="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

[[ -d "$REPO/shim" ]] || { echo "Error: --repo must point to an ios-santoni checkout" >&2; exit 1; }
[[ -f "$DTB" ]]       || { echo "Error: --dtb missing ($DTB)" >&2; exit 1; }
[[ -f "$KERNEL" ]]    || { echo "Error: --kernel missing ($KERNEL)" >&2; exit 1; }
[[ -f "$REPO/research/ipsw-x/d22ap.adt" ]] || {
    echo "Error: $REPO/research/ipsw-x/d22ap.adt missing (extract DeviceTree.d22ap.im4p from iOS 16.7.16 IPSW first)" >&2
    exit 1
}

if [[ "$GPU_UI_COPY" -eq 1 && "$GPU_RENDERER" -eq 1 ]]; then
    echo "Error: --gpu-ui-copy and --gpu-renderer are mutually exclusive" >&2
    exit 2
fi
if [[ "$GPU_RENDER" -eq 1 && "$GPU_MODE" -eq 0 ]]; then
    GPU_MODE=3
fi
if [[ "$GPU_MODE" -ge 1 && -z "$GPU_FW" ]]; then
    echo "Error: --gpu-mode $GPU_MODE requires --gpu-fw (directory with a530_pm4.fw + a530_pfp.fw, or sgpua505.bin)" >&2
    exit 2
fi

OUT="$(realpath -m "$OUT")"
CMDLINE="debug=0x14e serial=3 disable_kprintf_output=0 sweetfb_native=1 sweetfb_noconsole=${NOCONSOLE} sweetfb_hz=${FB_HZ} sweetlog=${SWEETLOG} sweetfb_stayon=1 sweethidtest=0 santonirpm=0 santoni_varfix=1 cpus=${CPUS} sweetcpufreq=0 sweetbattery=0 rd=emmcroot0 emmcrw=1 rootrw=1 unentitled_ios_sim_launch=1 launchd_unsecure_cache=1 wdt=-1 wdt_test=no_user_checkin ignition_level=1 -v keepsyms=1 santoni"

if [[ "$GPU_MODE" -ge 1 ]]; then
    CMDLINE+=" santonigpu=${GPU_MODE}"
    if [[ "$GPU_RENDER" -eq 1 ]]; then
        CMDLINE+=" santonigpu_stock=1 santonigpu_pixels=1 santonigpu_submit=1 santonigpu_session=1 santonigpu_render=1"
    fi
    if [[ "$GPU_UI_COPY" -eq 1 ]]; then
        CMDLINE+=" santonigpu_ui=1"
    elif [[ "$GPU_RENDERER" -eq 1 ]]; then
        CMDLINE+=" santonigpu_ui=0 santonigpu_graphics=1 santonigpu_raster=1 santonigpu_gles=1 santonigpu_renderer=1"
    elif [[ "$GPU_RENDER" -eq 1 ]]; then
        CMDLINE+=" santonigpu_ui=0"
    fi
fi

if [[ -n "$EXTRA_ARGS" ]]; then
    CMDLINE+=" ${EXTRA_ARGS}"
fi

echo "CMDLINE (${#CMDLINE} bytes): $CMDLINE"
if [[ ${#CMDLINE} -ge 608 ]]; then
    echo "Error: CMDLINE exceeds 607-byte shim limit (${#CMDLINE} bytes)" >&2
    exit 1
fi

# Stage pristine ugg DTB for shim/build.sh (preserve original if present)
BACKUP_DTB=""
if [[ -f "$REPO/resources/santoni_appended_dtbs.bin" ]]; then
    BACKUP_DTB="$(mktemp)"
    cp "$REPO/resources/santoni_appended_dtbs.bin" "$BACKUP_DTB"
fi
trap '[[ -n "$BACKUP_DTB" ]] && mv -f "$BACKUP_DTB" "$REPO/resources/santoni_appended_dtbs.bin"' EXIT
cp "$DTB" "$REPO/resources/santoni_appended_dtbs.bin"

# Build shim/out/Image + out/init.macho if not already built
if [[ ! -f "$REPO/shim/out/Image" || ! -f "$REPO/shim/out/init.macho" ]]; then
    (cd "$REPO/shim" && bash ./build.sh)
fi

cd "$REPO/shim"
python3 ../tools/mkadt.py out/ugg.adt --native

if [[ "$MEM_MB" -ne 640 ]]; then
    python3 - "$MEM_MB" "$REPO/tools" <<'PYEOF'
import struct, sys
mem_mb = int(sys.argv[1])
sys.path.insert(0, sys.argv[2])
import adt
assert 256 <= mem_mb <= 3584 and (mem_mb % 2) == 0, f"Invalid --mem-mb {mem_mb}"
blob = open("out/ugg.adt", "rb").read()
root, end = adt.parse(blob)
assert end == len(blob)
chosen = next(c for c in root.children if c.name == "chosen")
new_size = mem_mb * 1024 * 1024
chosen.props = [(k, f, struct.pack("<Q", new_size) if k == "dram-size" else v) for k, f, v in chosen.props]
out = adt.serialize(root)
open("out/ugg.adt", "wb").write(out)
print(f"Patched /chosen/dram-size -> {mem_mb} MiB (0x{new_size:x})", file=sys.stderr)
PYEOF
fi

if [[ "$GPU_MODE" -ge 1 ]]; then
    if [[ -d "$GPU_FW" ]]; then
        python3 "$SCRIPT_DIR/extract_ugg_gpu_fw.py" --fw-dir "$GPU_FW" --inject-adt out/ugg.adt --repo "$REPO"
    else
        python3 "$SCRIPT_DIR/extract_ugg_gpu_fw.py" --verify-blob "$GPU_FW" --inject-adt out/ugg.adt --repo "$REPO"
    fi
fi

python3 ../tools/mkpayload.py "$KERNEL" out/ugg.adt out/ugg-payload.bin --cmdline "$CMDLINE" --ramdisk out/init.macho
python3 ../tools/mkbootimg.py \
    --kernel out/Image \
    --ramdisk out/ugg-payload.bin \
    --output "$OUT" \
    --base 0x80000000 \
    --pagesize 2048 \
    --header_version 0 \
    --cmdline "$CMDLINE"

ls -lh "$OUT"
echo "Done! RAM-boot with: fastboot boot $OUT"
