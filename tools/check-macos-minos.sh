#!/bin/sh
# check-macos-minos.sh — a macOS binary is stamped with the minimum macOS it was asked for, on both of the Mac's arches
# and by every compiler route (KR-455). Its `minos` (LC_BUILD_VERSION) decides whether dyld loads it at all: a slice
# stamped 13.0 does not start on macOS 12, and nothing warns. Through 0.9.1058 only Apple's clang on the host's arch
# honoured MACOSX_DEPLOYMENT_TARGET: the other arch crossed with kama's own triple, no `apple` vendor and no version, so
# zig stamped 13.0 and Apple's clang the Mac's own version, and zig on the host's arch (a bundled install's host
# compiler) was handed no triple and stamped the running macOS. Built here at 12.0 for both arches by the default route
# (Apple's clang, whose linker writes tool 3), by `--cc "zig cc"`, and by a bundled install, whose own zig builds both
# arches (its linker is not Apple's); each must say 12.0 with no warning. Needs Apple's toolchain, so macOS only.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ "$(uname -s)" != Darwin ]; then echo "check-macos-minos: SKIP (macOS only)"; exit 0; fi
if [ ! -x "$KAMA" ]; then echo "check-macos-minos: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-macos-minos: FAIL — $1" >&2; [ $# -lt 2 ] || sed 's/^/  /' "$2" >&2; exit 1; }

cat > "$tmp/hello.kama" <<'KAMA'
import { core::println };
fn uint8 main() { println(s: "hello"); return 0; }
KAMA

minos() { otool -l "$1" | awk '/LC_BUILD_VERSION/ { f = 1 } f && /minos/ { print $2; exit }'; }
linker() { otool -l "$1" | awk '/LC_BUILD_VERSION/ { f = 1 } f && /^ *tool / { print $2; exit }'; }

built=""
stamp() {   # <label> <kama> <arch> <apple|other> [kama build flags…]
    label=$1; kama=$2; arch=$3; want_ld=$4; shift 4
    out="$tmp/$label"
    MACOSX_DEPLOYMENT_TARGET=12.0 "$kama" build "$tmp/hello.kama" --target "$arch-macos-none" "$@" -o "$out" \
        >"$out.log" 2>&1 || fail "$label did not build:" "$out.log"
    if grep -qi 'warning' "$out.log"; then fail "$label built with a warning:" "$out.log"; fi
    m=$(minos "$out")
    [ "$m" = 12.0 ] || fail "$label is stamped minos ${m:-none}, where MACOSX_DEPLOYMENT_TARGET asked for 12.0"
    a=$(lipo -archs "$out")
    want=$arch; [ "$arch" = aarch64 ] && want=arm64
    [ "$a" = "$want" ] || fail "$label is a $a binary, not $want"
    t=$(linker "$out")
    if [ "$want_ld" = apple ]; then [ "$t" = 3 ] || fail "$label was not linked by Apple's ld (tool ${t:-none}), so not by Apple's clang"
    else [ "$t" != 3 ] || fail "$label was linked by Apple's ld, not by the zig it was given"; fi
    built="$built $label"
}
stamp arm64 "$KAMA" aarch64 apple
stamp x86_64 "$KAMA" x86_64 apple
if command -v zig >/dev/null 2>&1; then
    stamp arm64-zig "$KAMA" aarch64 other --cc "zig cc"
    stamp x86_64-zig "$KAMA" x86_64 other --cc "zig cc"
    # A bundled install: <prefix>/bin/kama beside <prefix>/libexec/zig/zig, which is its host compiler.
    mkdir -p "$tmp/inst/bin" "$tmp/inst/libexec/zig"
    cp "$KAMA" "$tmp/inst/bin/kama"
    ln -s "$ROOT/include" "$tmp/inst/include"   # the runtime headers an install ships beside bin/
    ln -s "$(command -v zig)" "$tmp/inst/libexec/zig/zig"
    stamp arm64-bundled "$tmp/inst/bin/kama" aarch64 other
    stamp x86_64-bundled "$tmp/inst/bin/kama" x86_64 other
fi

echo "check-macos-minos: PASS (minos 12.0 on$built)"
