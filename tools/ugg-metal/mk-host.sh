#!/bin/bash
# ugg Metal, host check (x86_64 Linux / WSL): Mesa 25.0.7 + the AIR (Metal) frontend ported from
# xiongnemo/hakios-alioth (tools/mesa/metal, MIT), built for the HOST so that
#   ir3_compiler --gpu 505 X.metallib   compiles Metal shaders for the Adreno 505 (a5xx ir3), and
#   air_metal_test                      drives libugg.air exactly as the Metal driver does, on softpipe.
# Nothing here runs on the phone; this is the gate before the iOS cross build (mk-ios.sh).
#
#   bash tools/ugg-metal/mk-host.sh [deps] [build] [test]     (default: build test)
#
# Build dir: $UGG_METAL_BUILD (default ~/ugg-metal-build, keep it on the Linux file system, not /mnt).
set -euo pipefail
HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
B=${UGG_METAL_BUILD:-$HOME/ugg-metal-build}
JOBS=${JOBS:-$(nproc)}
MESA_VERSION=25.0.7
MESA_SHA256=592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6
STEPS=${*:-build test}

# Order matters (each applies on top of the previous): the frontend, ir3's AIR reader + air_run,
# the ir3/NIR fixes the Metal path needs (all generation-independent), then the library itself.
# Left out on purpose: alioth's fd6-*.patch (a6xx only, kept in upstream-a6xx-only/ for reference).
PATCHES="air-frontend.patch air-ir3.patch ir3-round-default.patch ir3-shift-split.patch
	ir3-ssbo-subdword.patch ir3-cf-mixed-width.patch ir3-thread-grid-input.patch
	ir3-wavesize-require.patch air-metal.patch nir-phi-precision-8bit.patch
	ntt-array-writemask.patch fd5-compute-input.patch fd-gmem-bins.patch"

deps() {
	export DEBIAN_FRONTEND=noninteractive
	apt-get update -qq
	apt-get install -y -qq build-essential meson ninja-build pkg-config bison flex python3-mako \
		python3-yaml python3-packaging libdrm-dev zlib1g-dev curl xz-utils patch >/dev/null
}

tree() {
	local src=$B/src sum
	sum=$( { for p in $PATCHES; do cat "$HERE/mesa-patches/$p"; done; } | sha256sum | cut -d' ' -f1)
	if [ ! -d "$src" ] || [ "$(cat "$src/.ugg-patches" 2>/dev/null)" != "$sum" ]; then
		rm -rf "$src" "$src.part" "$B"/build-*
		mkdir -p "$src.part"
		tar xJf "$B/mesa-$MESA_VERSION.tar.xz" -C "$src.part" --strip-components=1
		for p in $PATCHES; do
			echo "mk-host.sh: $p"
			patch -s --no-backup-if-mismatch -d "$src.part" -p1 < "$HERE/mesa-patches/$p"
		done
		# glibc 2.43+ <stdlib.h> declares call_once / once_flag, which Mesa 25.0's src/c11 defines too
		# (the same fix alioth's tools/air/ci/mk-mesa.sh makes)
		python3 -I - "$src.part" <<-'PY'
			import sys, subprocess, re
			root = sys.argv[1]
			v = subprocess.run(['ldd', '--version'], capture_output=True, text=True).stdout.splitlines()[0]
			m = re.search(r'(\d+)\.(\d+)$', v)
			if m and (int(m.group(1)), int(m.group(2))) >= (2, 43):
			    p = root + '/src/c11/threads.h'
			    s = open(p).read()
			    old = "typedef pthread_once_t  once_flag;\n#  define ONCE_FLAG_INIT PTHREAD_ONCE_INIT\n"
			    new = ("#  if defined(__GLIBC__) && __GLIBC_USE(ISOC23) && !defined(__cplusplus)\n"
			           "#    define C11_LIBC_HAS_CALL_ONCE 1\n#  else\n" + old.replace("#  define", "#    define") +
			           "#  endif\n")
			    if old in s:
			        open(p, 'w').write(s.replace(old, new))
			    p = root + '/src/c11/impl/threads_posix.c'
			    s = open(p).read()
			    old = "call_once(once_flag *flag, void (*func)(void))\n{\n    pthread_once(flag, func);\n}\n"
			    if old in s and 'C11_LIBC_HAS_CALL_ONCE' not in s:
			        i = s.index(old)
			        j = s.rfind('\n\n', 0, i)
			        s = s[:j] + "\n\n#ifndef C11_LIBC_HAS_CALL_ONCE" + s[j:i + len(old)] + "#endif\n" + s[i + len(old):]
			        open(p, 'w').write(s)
		PY
		echo "$sum" > "$src.part/.ugg-patches"
		mv "$src.part" "$src"
	fi
	# the frontend is linked, not copied: an edit in tools/ugg-metal/air is in the next ninja run
	rm -rf "$src/src/compiler/air"
	ln -sfn "$HERE/air" "$src/src/compiler/air"
}

build() {
	mkdir -p "$B"
	cd "$B"
	if [ ! -f mesa-$MESA_VERSION.tar.xz ]; then
		curl -fsSL --retry 5 -o mesa-$MESA_VERSION.tar.xz.part https://archive.mesa3d.org/mesa-$MESA_VERSION.tar.xz
		mv mesa-$MESA_VERSION.tar.xz.part mesa-$MESA_VERSION.tar.xz
	fi
	echo "$MESA_SHA256  mesa-$MESA_VERSION.tar.xz" | sha256sum -c --quiet
	tree
	local bd=build-host
	if [ ! -f $bd/build.ninja ]; then
		meson setup $bd src --buildtype=debugoptimized -Db_ndebug=false \
			-Dgallium-drivers=softpipe,freedreno -Dfreedreno-kmds=msm -Dllvm=disabled -Dgles2=enabled \
			-Dbuild-tests=true -Dplatforms= -Dvulkan-drivers= -Dglx=disabled -Degl=disabled -Dgbm=disabled \
			-Dopengl=true -Dshader-cache=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dglvnd=disabled \
			-Dvideo-codecs= -Dtools= -Dgallium-vdpau=disabled -Dgallium-va=disabled -Dgallium-xa=disabled \
			-Dlmsensors=disabled -Dzstd=disabled -Dxmlconfig=disabled -Dexpat=disabled \
			> meson-$bd.log 2>&1 || { tail -40 meson-$bd.log; exit 1; }
	fi
	local FD=src/gallium/drivers/freedreno
	ninja -j"$JOBS" -C $bd src/compiler/air/air2nir $FD/ir3_compiler $FD/libugg.air.so $FD/air_metal_test $FD/air_run \
		> ninja-$bd.log 2>&1 || { grep -E -B2 -A12 'FAILED|error:' ninja-$bd.log | head -100; exit 1; }
	echo "mk-host.sh: built $B/$bd/$FD/{ir3_compiler,libugg.air.so,air_metal_test,air_run}"
}

test_() {
	local FD=$B/build-host/src/gallium/drivers/freedreno
	local AIR2NIR=$B/build-host/src/compiler/air/air2nir
	local nsym
	nsym=$(nm -gD "$FD/libugg.air.so" | grep -c ' T rwa_' || true)
	echo "mk-host.sh: libugg.air.so exports $nsym rwa_* symbols"
	[ "$nsym" -ge 40 ] || { echo "mk-host.sh: expected >= 40 rwa_* symbols, got $nsym" >&2; exit 1; }
	"$FD/ir3_compiler" --help >/dev/null
	"$AIR2NIR" --help >/dev/null || true
	if [ -n "${UGG_METALLIB:-}" ] && [ -f "$UGG_METALLIB" ]; then
		echo "mk-host.sh: compiling all functions of $UGG_METALLIB for Adreno 505 (--gpu 505)"
		"$AIR2NIR" --list "$UGG_METALLIB" | awk 'NF>=2 {print $1}' | while read -r fn; do
			"$FD/ir3_compiler" --gpu 505 "$UGG_METALLIB" "$fn" >/dev/null
			echo "  OK a505: $fn"
		done
	fi
	echo "mk-host.sh: host verification PASSED"
}

for s in $STEPS; do
	case $s in
	deps) deps ;;
	build) build ;;
	test) test_ ;;
	*) echo "usage: mk-host.sh [deps] [build] [test]"; exit 2 ;;
	esac
done
