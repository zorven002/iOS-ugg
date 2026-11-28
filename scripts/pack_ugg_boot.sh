#!/usr/bin/env bash
# Build and pack a RAM-bootable Android boot.img v0 for Xiaomi Redmi Note 5A Prime (ugg).
#
# Usage:
#   bash scripts/pack_ugg_boot.sh \
#     --repo /path/to/ios-santoni \
#     --dtb /path/to/ugg-pristine.dtb \
#     --kernel /path/to/kernel.development.santoni \
#     --out ./ugg-ios-boot.img \
#     [--cpus 4|8] [--log] [--verbose]
set -euo pipefail

REPO=""
DTB=""
KERNEL=""
OUT="./ugg-ios-boot.img"
CPUS=4
SWEETLOG=0
NOCONSOLE=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --repo)    REPO="$(realpath "$2")"; shift 2 ;;
        --dtb)     DTB="$(realpath "$2")"; shift 2 ;;
        --kernel)  KERNEL="$(realpath "$2")"; shift 2 ;;
        --out)     OUT="$2"; shift 2 ;;
        --cpus)    CPUS="$2"; shift 2 ;;
        --log)     SWEETLOG=1; shift ;;
        --verbose) NOCONSOLE=0; shift ;;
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

OUT="$(realpath -m "$OUT")"
CMDLINE="debug=0x14e serial=3 disable_kprintf_output=0 sweetfb_native=1 sweetfb_noconsole=${NOCONSOLE} sweetfb_hz=30 sweetlog=${SWEETLOG} sweetfb_stayon=1 sweethidtest=0 santonirpm=0 santoni_varfix=1 cpus=${CPUS} sweetcpufreq=0 sweetbattery=0 rd=emmcroot0 emmcrw=1 rootrw=1 unentitled_ios_sim_launch=1 launchd_unsecure_cache=1 wdt=-1 wdt_test=no_user_checkin ignition_level=1 -v keepsyms=1 santoni"

echo "CMDLINE (${#CMDLINE} bytes): $CMDLINE"
if [[ ${#CMDLINE} -ge 608 ]]; then
    echo "Error: CMDLINE exceeds 607-byte shim limit" >&2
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
