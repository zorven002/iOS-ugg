#!/bin/bash
# Cross-build on-device `ipainstall` daemon/CLI and `IPAInstaller.app` for iOS 16 arm64 (Cortex-A53).
# Works in local WSL/Linux (with IOS_SDK=/path/to/iPhoneOS16.5.sdk or ~/theos/sdks) or macOS/Xcode.
set -euo pipefail
HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
OUT=${UGG_IPA_IOS_OUT:-$HOME/ugg-ipa-ios-out}
IOS_SDK=${IOS_SDK:-}

while [ $# -gt 0 ]; do
	case "$1" in
	--out) OUT=$2; shift 2 ;;
	--sdk) IOS_SDK=$2; shift 2 ;;
	*) echo "usage: mk-ios.sh [--out DIR] [--sdk /path/to/iPhoneOS.sdk]" >&2; exit 2 ;;
	esac
done

HOST_OS=$(uname -s)
if [ "$HOST_OS" = "Darwin" ]; then
	CC=$(xcrun --sdk iphoneos --find clang)
	[ -n "$IOS_SDK" ] || IOS_SDK=$(xcrun --sdk iphoneos --show-sdk-path)
	LD_FLAGS=()
	SIGN_ENT() { codesign --force --sign - --entitlements "$2" "$1"; }
	SIGN_PLAIN() { codesign --force --sign - "$1"; }
else
	CC=${CC:-clang}
	if [ -z "$IOS_SDK" ]; then
		for cand in \
			"${THEOS:-$HOME/theos}/sdks/iPhoneOS16.5.sdk" \
			"${THEOS:-$HOME/theos}/sdks/iPhoneOS16.4.sdk" \
			"${THEOS:-$HOME/theos}/sdks/iPhoneOS16.0.sdk" \
			/opt/theos/sdks/iPhoneOS16*.sdk; do
			if [ -d "$cand" ]; then IOS_SDK=$cand; break; fi
		done
	fi
	if [ -z "$IOS_SDK" ] || [ ! -d "$IOS_SDK" ]; then
		echo "mk-ios.sh: no iPhoneOS SDK found. Set IOS_SDK=/path/to/iPhoneOS16.5.sdk" >&2
		exit 1
	fi
	LD_FLAGS=(-fuse-ld=lld)
	SIGN_ENT() {
		if command -v ldid >/dev/null 2>&1; then
			ldid "-S$2" "$1"
		elif [ -x "${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" ]; then
			"${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" sign "$1" "com.ugg.ipainstall" "$2"
		else
			echo "mk-ios.sh: warning: neither ldid nor ugg-adhoc-sign found; $1 unsigned" >&2
		fi
	}
	SIGN_PLAIN() {
		if command -v ldid >/dev/null 2>&1; then
			ldid -S "$1"
		elif [ -x "${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" ]; then
			"${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" sign "$1" "com.ugg.installer"
		fi
	}
fi

FLAGS=(--target=arm64-apple-ios16.0 -isysroot "$IOS_SDK" -mcpu=cortex-a53
	-fno-jump-tables -mllvm -enable-machine-outliner=never -mllvm -align-all-functions=4
	"${LD_FLAGS[@]}")

mkdir -p "$OUT/IPAInstaller.app"

echo "mk-ios.sh: building ipainstall..."
"$CC" "${FLAGS[@]}" -fobjc-arc -O2 -I"$HERE/src" \
	-framework Foundation -framework MobileCoreServices -lz \
	-sectcreate __TEXT __info_plist "$HERE/src/ipainstall-Info.plist" \
	-o "$OUT/ipainstall" \
	"$HERE/src/ipainstall.m" "$HERE/src/adhoc_sign.c"
SIGN_ENT "$OUT/ipainstall" "$HERE/src/ipainstall.entitlements"

echo "mk-ios.sh: building IPAInstaller.app..."
"$CC" "${FLAGS[@]}" -fobjc-arc -O2 \
	-framework UIKit -framework Foundation -framework UniformTypeIdentifiers \
	-o "$OUT/IPAInstaller.app/IPAInstaller" \
	"$HERE/src/installer/main.m"
cp "$HERE/src/installer/Info.plist" "$OUT/IPAInstaller.app/"
cp -r "$HERE/src/installer/en.lproj" "$HERE/src/installer/zh-Hans.lproj" "$OUT/IPAInstaller.app/"
SIGN_PLAIN "$OUT/IPAInstaller.app/IPAInstaller"
cp "$HERE/com.ugg.apps.plist" "$OUT/"

echo "mk-ios.sh: DONE -> $OUT"
ls -lh "$OUT/ipainstall" "$OUT/IPAInstaller.app/IPAInstaller" "$OUT/com.ugg.apps.plist"
