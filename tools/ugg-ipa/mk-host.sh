#!/bin/bash
# Build ugg-adhoc-sign natively on Linux/WSL/macOS (no iOS SDK required).
set -euo pipefail
HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
OUT=${UGG_IPA_HOST_BUILD:-$HOME/ugg-ipa-build}
mkdir -p "$OUT"
CC=${CC:-cc}
"$CC" -std=c11 -D_GNU_SOURCE -O2 -Wall -Wextra -I"$HERE/src" \
	-o "$OUT/ugg-adhoc-sign" \
	"$HERE/src/adhoc_sign.c" "$HERE/src/adhoc_sign_cli.c"
echo "mk-host.sh: built $OUT/ugg-adhoc-sign ($(wc -c < "$OUT/ugg-adhoc-sign") bytes)"
