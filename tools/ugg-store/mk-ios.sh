#!/bin/bash
# Cross-build libugg.store.dylib and ugg_store_test for iOS 16 arm64 (Cortex-A53).
set -euo pipefail
HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
OUT=${UGG_STORE_IOS_OUT:-$HOME/ugg-store-ios-out}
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
	SIGN_PLAIN() { codesign --force --sign - "$1"; }
	SIGN_ENT() { codesign --force --sign - --entitlements "$2" "$1"; }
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
	[ -d "$IOS_SDK" ] || { echo "mk-ios.sh: no iPhoneOS SDK found" >&2; exit 1; }
	LD_FLAGS=(-fuse-ld=lld)
	SIGN_PLAIN() {
		if command -v ldid >/dev/null 2>&1; then
			ldid -S "$1"
		elif [ -x "${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" ]; then
			"${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" sign "$1" "$(basename "$1")"
		fi
	}
	SIGN_ENT() {
		if command -v ldid >/dev/null 2>&1; then
			ldid "-S$2" "$1"
		elif [ -x "${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" ]; then
			"${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" sign "$1" "com.ugg.store-test" "$2"
		fi
	}
fi

FLAGS=(--target=arm64-apple-ios16.0 -isysroot "$IOS_SDK" -mcpu=cortex-a53
	-fno-jump-tables -mllvm -enable-machine-outliner=never -mllvm -align-all-functions=4
	"${LD_FLAGS[@]}")

mkdir -p "$OUT"

echo "mk-ios.sh: building libugg.store.dylib..."
"$CC" "${FLAGS[@]}" -dynamiclib -O2 -fPIC -Wall -Wextra \
	-Wl,-install_name,/usr/local/lib/ugg-store/libugg.store.dylib \
	-framework CoreFoundation -lobjc \
	-o "$OUT/libugg.store.dylib" \
	"$HERE/ugg_store.c"
SIGN_PLAIN "$OUT/libugg.store.dylib"

echo "mk-ios.sh: building ugg_store_test..."
"$CC" "${FLAGS[@]}" -fobjc-arc -O2 -Wall -Wextra \
	-framework Foundation -framework Accounts \
	-o "$OUT/ugg_store_test" \
	"$HERE/ugg_store_test.m"
SIGN_ENT "$OUT/ugg_store_test" "$HERE/ugg_store_test.entitlements"

echo "mk-ios.sh: DONE -> $OUT"
ls -lh "$OUT/libugg.store.dylib" "$OUT/ugg_store_test"
