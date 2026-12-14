#!/bin/bash
# ugg Metal: iOS arm64 (Cortex-A53) cross-build of:
#   - libugg.air.dylib           (Mesa 25.0.7 + AIR frontend + freedreno a5xx + santoni-graphics transport + ugg_gpu_bridge.c)
#   - libugg.metal.dylib         (UggMetalDevice / UggMetal* driver + ugg_drawable + ugg_mps)
#   - libugg.metal-loader.dylib  (per-app MTLAddDevice registration hook)
#   - ugg_metal_test             (on-device Metal / SantoniGraphics diagnostic)
#
# Works in BOTH environments:
#   1. Local WSL Ubuntu / Linux: set IOS_SDK=/path/to/iPhoneOS16.5.sdk (or THEOS=~/theos);
#      uses clang + ld64.lld + llvm-ar (and optional ldid for ad-hoc signing).
#   2. macOS / GitHub Actions (macos-15, Xcode 16.0): auto-detects xcrun --sdk iphoneos + codesign.
#
# Usage:
#   bash tools/ugg-metal/mk-ios.sh [--santoni /path/to/ios-santoni] [--out /path/to/out] [--sdk /path/to/iPhoneOS.sdk]
#                                  [--only-driver]
set -euo pipefail

HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
UGG_ROOT=$(cd "$HERE/../.." && pwd)
SANTONI=${SANTONI_REPO:-$(cd "$UGG_ROOT/../ios-santoni" 2>/dev/null && pwd || true)}
OUT=${UGG_METAL_OUT:-$HOME/ugg-metal-ios-out}
WORK=${UGG_METAL_IOS_WORK:-$HOME/ugg-metal-ios-build}
IOS_SDK=${IOS_SDK:-}
ONLY_DRIVER=0
JOBS=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}

MESA_VERSION=25.0.7
MESA_SHA256=592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6

while [ $# -gt 0 ]; do
	case "$1" in
	--santoni) SANTONI=$2; shift 2 ;;
	--out)     OUT=$2; shift 2 ;;
	--work)    WORK=$2; shift 2 ;;
	--sdk)     IOS_SDK=$2; shift 2 ;;
	--only-driver) ONLY_DRIVER=1; shift ;;
	-h|--help)
		sed -n '1,18p' "$0"; exit 0 ;;
	*) echo "mk-ios.sh: unknown option: $1" >&2; exit 2 ;;
	esac
done

# ---------------------------------------------------------------- toolchain detection
HOST_OS=$(uname -s)
if [ "$HOST_OS" = "Darwin" ]; then
	CC=$(xcrun --sdk iphoneos --find clang)
	CXX=$(xcrun --sdk iphoneos --find clang++)
	AR=$(xcrun --sdk iphoneos --find ar)
	RANLIB=$(xcrun --sdk iphoneos --find ranlib)
	NM=$(xcrun --sdk iphoneos --find nm)
	[ -n "$IOS_SDK" ] || IOS_SDK=$(xcrun --sdk iphoneos --show-sdk-path)
	LD_FLAGS=()
	SIGN_CMD() { codesign --force --sign - "$1"; }
else
	CC=${CC:-clang}
	CXX=${CXX:-clang++}
	AR=${AR:-llvm-ar}
	RANLIB=${RANLIB:-llvm-ranlib}
	NM=${NM:-llvm-nm}
	if [ -z "$IOS_SDK" ]; then
		for cand in \
			"${THEOS:-$HOME/theos}/sdks/iPhoneOS16.5.sdk" \
			"${THEOS:-$HOME/theos}/sdks/iPhoneOS16.4.sdk" \
			"${THEOS:-$HOME/theos}/sdks/iPhoneOS16.2.sdk" \
			"${THEOS:-$HOME/theos}/sdks/iPhoneOS16.0.sdk" \
			/opt/theos/sdks/iPhoneOS16*.sdk \
			"$HOME"/sdks/iPhoneOS*.sdk; do
			if [ -d "$cand" ]; then IOS_SDK=$cand; break; fi
		done
	fi
	if [ -z "$IOS_SDK" ] || [ ! -d "$IOS_SDK" ]; then
		echo "mk-ios.sh: no iPhoneOS SDK found. Set IOS_SDK=/path/to/iPhoneOS16.5.sdk (or install Theos SDKs in ~/theos/sdks)." >&2
		echo "           Example: git clone --depth 1 https://github.com/theos/sdks.git ~/theos/sdks" >&2
		exit 1
	fi
	command -v ld64.lld >/dev/null 2>&1 || { echo "mk-ios.sh: ld64.lld not found (apt install lld)" >&2; exit 1; }
	LD_FLAGS=(-fuse-ld=lld)
	SIGN_CMD() {
		if command -v ldid >/dev/null 2>&1; then
			ldid -S "$1"
		elif [ -x "${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" ]; then
			"${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}/ugg-adhoc-sign" sign "$1" "$(basename "$1")"
		else
			echo "mk-ios.sh: warning: neither ldid nor ugg-adhoc-sign found; $1 left unsigned" >&2
		fi
	}
fi

# Match ios-santoni/tools/build_santoni_graphics_gles.py Cortex-A53 codegen safety flags.
TARGET_FLAGS=(
	--target=arm64-apple-ios16.0
	-isysroot "$IOS_SDK"
	-mcpu=cortex-a53
	-fno-jump-tables
	-mllvm -enable-machine-outliner=never
	-mllvm -align-all-functions=4
)
LINK_FLAGS=("${TARGET_FLAGS[@]}" "${LD_FLAGS[@]}")

mkdir -p "$OUT" "$WORK"

# ---------------------------------------------------------------- 1. libugg.air.dylib (Mesa + AIR + santoni transport)
if [ "$ONLY_DRIVER" = 0 ]; then
	if [ -z "$SANTONI" ] || [ ! -d "$SANTONI/tools/santoni-graphics" ]; then
		echo "mk-ios.sh: --santoni /path/to/ios-santoni is required (missing tools/santoni-graphics)" >&2
		exit 1
	fi

	cd "$WORK"
	# Reuse host tarball if already downloaded by mk-host.sh
	if [ ! -f "mesa-$MESA_VERSION.tar.xz" ]; then
		if [ -f "${UGG_METAL_BUILD:-$HOME/ugg-metal-build}/mesa-$MESA_VERSION.tar.xz" ]; then
			ln -sf "${UGG_METAL_BUILD:-$HOME/ugg-metal-build}/mesa-$MESA_VERSION.tar.xz" "mesa-$MESA_VERSION.tar.xz"
		else
			curl -fsSL --retry 5 -o "mesa-$MESA_VERSION.tar.xz.part" "https://archive.mesa3d.org/mesa-$MESA_VERSION.tar.xz"
			mv "mesa-$MESA_VERSION.tar.xz.part" "mesa-$MESA_VERSION.tar.xz"
		fi
	fi
	echo "$MESA_SHA256  mesa-$MESA_VERSION.tar.xz" | sha256sum -c --quiet

	# Reconstruct santoni_gpu_graphics_uapi.h from ios-santoni's kernel patch series
	UAPI_DIR=$WORK/uapi-source
	if [ ! -f "$UAPI_DIR/bsd/dev/santoni_gpu_graphics_uapi.h" ]; then
		rm -rf "$UAPI_DIR"
		PYTHONPATH="$SANTONI" python3 - "$UAPI_DIR" <<-'PY'
			import sys
			from pathlib import Path
			from tests.reconstruct_santoni_touch import reconstruct
			reconstruct(Path(sys.argv[1]), targets=('bsd/dev/santoni_gpu_graphics_uapi.h',))
		PY
	fi

	# Stage santoni-graphics transport with our prime-import patch (without modifying ios-santoni in place)
	SGFX_STAGE=$WORK/santoni-graphics
	rm -rf "$SGFX_STAGE"
	cp -r "$SANTONI/tools/santoni-graphics" "$SGFX_STAGE"
	patch -s --no-backup-if-mismatch -d "$WORK" -p2 < "$HERE/ios/santoni-drm-prime-import.patch" || \
		patch -s --no-backup-if-mismatch -d "$SGFX_STAGE" -p3 < "$HERE/ios/santoni-drm-prime-import.patch"

	# Prepare patched Mesa source tree (santoni mesa-ios.patch + ugg-metal AIR/ir3/fd5 patches)
	METAL_PATCHES="air-frontend.patch air-ir3.patch ir3-round-default.patch ir3-shift-split.patch
		ir3-ssbo-subdword.patch ir3-cf-mixed-width.patch ir3-thread-grid-input.patch
		ir3-wavesize-require.patch air-metal.patch nir-phi-precision-8bit.patch
		ntt-array-writemask.patch fd5-compute-input.patch fd-gmem-bins.patch"

	PATCH_SUM=$( {
		cat "$SANTONI/tools/santoni-graphics/mesa-ios.patch"
		for p in $METAL_PATCHES; do cat "$HERE/mesa-patches/$p"; done
	} | sha256sum | cut -d' ' -f1 )

	SRC=$WORK/mesa-src
	if [ ! -d "$SRC" ] || [ "$(cat "$SRC/.ugg-ios-patches" 2>/dev/null)" != "$PATCH_SUM" ]; then
		rm -rf "$SRC" "$SRC.part" "$WORK/mesa-build"
		mkdir -p "$SRC.part"
		tar xJf "mesa-$MESA_VERSION.tar.xz" -C "$SRC.part" --strip-components=1
		echo "mk-ios.sh: applying santoni mesa-ios.patch"
		sed '/^index 0000000\.\./d' "$SANTONI/tools/santoni-graphics/mesa-ios.patch" | \
			patch -s --no-backup-if-mismatch -d "$SRC.part" -p1
		for p in $METAL_PATCHES; do
			echo "mk-ios.sh: applying $p"
			patch -s --no-backup-if-mismatch -d "$SRC.part" -p1 < "$HERE/mesa-patches/$p"
		done
		echo "$PATCH_SUM" > "$SRC.part/.ugg-ios-patches"
		mv "$SRC.part" "$SRC"
	fi
	rm -rf "$SRC/src/compiler/air"
	ln -sfn "$HERE/air" "$SRC/src/compiler/air"

	# Generate Meson cross file: pass lld via c_ld/cpp_ld/objc_ld (never -fuse-ld=lld on
	# compiler binaries, or Meson header probes fail with -Werror=unused-command-line-argument).
	MESON_CC_FLAGS=(--target=arm64-apple-ios16.0 -isysroot "$IOS_SDK" -mcpu=cortex-a53)
	MESON_LD=""
	[ "$HOST_OS" != "Darwin" ] && MESON_LD="lld"
	SGFX_DEFINES=(
		-fno-jump-tables
		-mllvm -enable-machine-outliner=never
		-mllvm -align-all-functions=4
		-DSANTONI_GFX_MESA=1
		-D_DARWIN_C_SOURCE=1
		-I"$SGFX_STAGE"
		-I"$SGFX_STAGE/include"
		-I"$UAPI_DIR/bsd/dev"
	)
	python3 - "$WORK/ios-cross.ini" "$CC" "$CXX" "$AR" "$RANLIB" "$MESON_LD" "${MESON_CC_FLAGS[@]}" -- "${SGFX_DEFINES[@]}" <<-'PY'
		import sys
		out, cc, cxx, ar, ranlib, ld = sys.argv[1:7]
		rest = sys.argv[7:]
		sep = rest.index('--')
		tflags = rest[:sep]
		defs = rest[sep+1:]
		arr = lambda xs: '[' + ', '.join(repr(x) for x in xs) + ']'
		ld_lines = f"c_ld = {ld!r}\ncpp_ld = {ld!r}\nobjc_ld = {ld!r}\n" if ld else ""
		text = (
		    "[binaries]\n"
		    f"c = {arr([cc, *tflags])}\n"
		    f"cpp = {arr([cxx, *tflags, '-fuse-cxa-atexit'])}\n"
		    f"objc = {arr([cc, *tflags])}\n"
		    f"{ld_lines}"
		    f"ar = {ar!r}\n"
		    f"ranlib = {ranlib!r}\n"
		    "pkg-config = 'false'\n\n"
		    "[built-in options]\n"
		    f"c_args = {arr(defs)}\n"
		    f"cpp_args = {arr(defs)}\n\n"
		    "[host_machine]\n"
		    "system = 'darwin'\n"
		    "subsystem = 'ios'\n"
		    "cpu_family = 'aarch64'\n"
		    "cpu = 'arm64'\n"
		    "endian = 'little'\n"
		)
		open(out, 'w').write(text)
	PY

	BUILD=$WORK/mesa-build
	if [ ! -f "$BUILD/build.ninja" ]; then
		meson setup "$BUILD" "$SRC" --cross-file "$WORK/ios-cross.ini" --wrap-mode=nofallback \
			--buildtype=release -Db_ndebug=true -Ddefault_library=static \
			-Dplatforms= -Degl=disabled -Dglx=disabled -Dgbm=disabled -Dshared-glapi=enabled \
			-Dgallium-drivers=softpipe,freedreno -Dvulkan-drivers= -Dfreedreno-kmds=msm \
			-Dllvm=disabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true \
			-Dzstd=disabled -Dzlib=disabled -Dexpat=disabled -Dxmlconfig=disabled \
			-Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled \
			-Dbuild-tests=false -Dshader-cache=disabled -Dperfetto=false \
			-Dgallium-va=disabled -Dgallium-vdpau=disabled -Dgallium-rusticl=false -Dtools= \
			-Dhtml-docs=disabled -Dteflon=false \
			> "$WORK/meson-ios.log" 2>&1 || { tail -40 "$WORK/meson-ios.log"; exit 1; }
	fi

	MESA_ARCHIVES=(
		src/compiler/air/libair.a
		src/gallium/auxiliary/libgallium.a
		src/gallium/auxiliary/libgalliumvl_stub.a
		src/gallium/drivers/freedreno/libfreedreno.a
		src/gallium/drivers/softpipe/libsoftpipe.a
		src/gallium/winsys/sw/null/libws_null.a
		src/gallium/winsys/freedreno/drm/libfreedrenowinsys.a
		src/freedreno/drm/libfreedreno_drm.a
		src/freedreno/ir3/libfreedreno_ir3.a
		src/freedreno/ir2/libfreedreno_ir2.a
		src/freedreno/fdl/libfreedreno_layout.a
		src/freedreno/common/libfreedreno_common.a
		src/freedreno/isa/libir3encode.a
		src/freedreno/isa/libir3decode.a
		src/compiler/isaspec/libisaspec.a
		src/freedreno/perfcntrs/libfreedreno_perfcntrs.a
		src/compiler/nir/libnir.a
		src/compiler/libcompiler.a
		src/util/libxmlconfig.a
		src/util/libmesa_util.a
		src/util/blake3/libblake3.a
		src/c11/impl/libmesa_util_c11.a
	)
	echo "mk-ios.sh: building Mesa static archives for iOS arm64..."
	ninja -j"$JOBS" -C "$BUILD" "${MESA_ARCHIVES[@]}" > "$WORK/ninja-ios.log" 2>&1 || {
		grep -E -B2 -A12 'FAILED|error:' "$WORK/ninja-ios.log" | head -80; exit 1
	}

	# Compile air_metal.c + santoni-graphics transport + ugg_gpu_bridge.c
	OBJ=$WORK/obj
	mkdir -p "$OBJ"
	MESA_INCS=(
		-I"$SRC/include" -I"$SRC/include/drm-uapi"
		-I"$SRC/src" -I"$SRC/src/mesa" -I"$SRC/src/mapi"
		-I"$SRC/src/gallium/include" -I"$SRC/src/gallium/auxiliary"
		-I"$SRC/src/gallium/drivers" -I"$SRC/src/gallium/winsys" -I"$SRC/src/gallium/winsys/sw"
		-I"$SRC/src/gallium/winsys/sw/null" -I"$SRC/src/freedreno"
		-I"$SRC/src/compiler" -I"$SRC/src/compiler/nir" -I"$SRC/src/compiler/air"
		-I"$BUILD/src" -I"$BUILD/src/util" -I"$BUILD/src/util/format"
		-I"$BUILD/src/compiler" -I"$BUILD/src/compiler/nir"
		-I"$BUILD/src/freedreno/common" -I"$BUILD/src/gallium/drivers/freedreno"
	)
	MESA_DEFS=(
		-DNDEBUG -DMESA_DEBUG=0 -DBUILDING_MESA
		-DGALLIUM_FREEDRENO=1 -DHAVE_FREEDRENO -DHAVE_SOFTPIPE -DHAVE_SWRAST
		-DHAVE_STRUCT_TIMESPEC -DHAVE_PTHREAD -DHAVE_DLFCN_H -DHAVE_POSIX_MEMALIGN
		-DHAVE_STRTOK_R -DHAVE_BSD_QSORT_R -DHAVE_STRTOF -DHAVE_FMEMOPEN
		-DUSE_GCC_ATOMIC_BUILTINS -DHAVE_UINT128
		-DHAVE___BUILTIN_BSWAP32 -DHAVE___BUILTIN_BSWAP64
		-DHAVE___BUILTIN_CLZ -DHAVE___BUILTIN_CLZLL -DHAVE___BUILTIN_CTZ
		-DHAVE___BUILTIN_EXPECT -DHAVE___BUILTIN_FFS -DHAVE___BUILTIN_FFSLL
		-DHAVE___BUILTIN_POPCOUNT -DHAVE___BUILTIN_POPCOUNTLL -DHAVE___BUILTIN_UNREACHABLE
		-DHAVE_FUNC_ATTRIBUTE_VISIBILITY -DHAVE_FUNC_ATTRIBUTE_UNUSED
		-DHAVE_FUNC_ATTRIBUTE_PACKED -DHAVE_FUNC_ATTRIBUTE_FORMAT
	)

	echo "mk-ios.sh: compiling air_metal.c and santoni-graphics transport..."
	"$CC" "${TARGET_FLAGS[@]}" -std=c11 -O2 -fPIC \
		"${MESA_DEFS[@]}" "${SGFX_DEFINES[@]}" "${MESA_INCS[@]}" \
		-c "$HERE/air/air_metal.c" -o "$OBJ/air_metal.o"

	for f in client commands msm drm ios; do
		"$CC" "${TARGET_FLAGS[@]}" -std=c11 -O2 -fPIC -DNDEBUG \
			"${SGFX_DEFINES[@]}" -I"$SRC/include" -I"$SRC/include/drm-uapi" \
			-c "$SGFX_STAGE/$f.c" -o "$OBJ/sgfx_$f.o"
	done

	"$CC" "${TARGET_FLAGS[@]}" -std=c11 -O2 -fPIC -DNDEBUG \
		"${SGFX_DEFINES[@]}" -I"$SRC/include" -I"$SRC/include/drm-uapi" \
		-c "$HERE/ios/ugg_gpu_bridge.c" -o "$OBJ/ugg_gpu_bridge.o"

	"$CC" "${TARGET_FLAGS[@]}" -std=c11 -O2 -fPIC \
		"${MESA_DEFS[@]}" "${SGFX_DEFINES[@]}" "${MESA_INCS[@]}" \
		-c "$SRC/src/gallium/auxiliary/renderonly/renderonly.c" -o "$OBJ/renderonly.o"

	echo "mk-ios.sh: linking libugg.air.dylib..."
	ARCHIVE_PATHS=()
	for a in "${MESA_ARCHIVES[@]}"; do ARCHIVE_PATHS+=("$BUILD/$a"); done
	"$CXX" "${LINK_FLAGS[@]}" -dynamiclib -Wl,-dead_strip \
		-Wl,-install_name,/usr/local/lib/ugg-metal/libugg.air.dylib \
		-o "$OUT/libugg.air.dylib" \
		"$OBJ/air_metal.o" "$OBJ/ugg_gpu_bridge.o" "$OBJ/renderonly.o" \
		"$OBJ/sgfx_client.o" "$OBJ/sgfx_commands.o" "$OBJ/sgfx_msm.o" "$OBJ/sgfx_drm.o" "$OBJ/sgfx_ios.o" \
		"${ARCHIVE_PATHS[@]}" \
		-framework IOKit -framework CoreFoundation -lz -lm
	SIGN_CMD "$OUT/libugg.air.dylib"
	"$NM" -gU "$OUT/libugg.air.dylib" > "$OUT/libugg.air.exports.txt" 2>/dev/null || true
	echo "mk-ios.sh: built $OUT/libugg.air.dylib ($(wc -c < "$OUT/libugg.air.dylib") bytes)"
fi

# ---------------------------------------------------------------- 2. libugg.metal.dylib + loader + metal_test
echo "mk-ios.sh: building libugg.metal.dylib..."
# Manual retain/release (no -fobjc-arc), linking Metal's private _MTLDevice class symbol dynamically.
"$CC" "${LINK_FLAGS[@]}" -dynamiclib -O2 -fPIC -Wno-deprecated-declarations \
	-Wl,-install_name,/usr/local/lib/ugg-metal/libugg.metal.dylib \
	-Wl,-undefined,dynamic_lookup \
	-I"$HERE/driver" \
	-framework Foundation -framework IOKit -framework Metal -lobjc \
	-o "$OUT/libugg.metal.dylib" \
	"$HERE/driver/ugg_metal.m" "$HERE/driver/ugg_drawable.m" "$HERE/driver/ugg_mps.m"
SIGN_CMD "$OUT/libugg.metal.dylib"

echo "mk-ios.sh: building libugg.metal-loader.dylib..."
"$CC" "${LINK_FLAGS[@]}" -dynamiclib -O2 -fPIC \
	-Wl,-install_name,/usr/local/lib/ugg-metal/libugg.metal-loader.dylib \
	-lobjc -o "$OUT/libugg.metal-loader.dylib" \
	"$HERE/driver/ugg_metal_loader.c"
SIGN_CMD "$OUT/libugg.metal-loader.dylib"

echo "mk-ios.sh: building ugg_metal_test..."
"$CC" "${LINK_FLAGS[@]}" -fobjc-arc -O2 -Wno-deprecated-declarations \
	-Wl,-undefined,dynamic_lookup \
	-framework Foundation -framework CoreGraphics -framework CoreImage \
	-framework IOKit -framework Metal -framework OpenGLES -lobjc \
	-o "$OUT/ugg_metal_test" \
	"$HERE/driver/ugg_metal_test.m"
SIGN_CMD "$OUT/ugg_metal_test"

echo "mk-ios.sh: DONE -> $OUT"
ls -lh "$OUT"/libugg.* "$OUT"/ugg_metal_test 2>/dev/null || true
