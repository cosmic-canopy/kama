#!/bin/sh
# check-release-fill.sh — in a release build, `FixedArray.filled` over plain data is a bulk fill, never a checked loop.
#
# Why this guard exists. `fillCopies` places each element in a loop, and what makes that cheap is clang seeing one
# plain store per turn: it turns the loop into `memset`, and `malloc` plus a zero fill into `calloc`. 0.9.1311 changed
# the store to `copyElements(count: 1)`, which checks for overlap at every call. The check never fires there and clang
# cannot prove so, so every fill became a byte at a time. No fixture noticed, since each element was still right: a
# program that filled a 691,200-byte framebuffer each frame ran at 82% of its speed until 0.9.1391.
#
# So this reads the asm, as check-release-arith.sh does. Three claims, for `uint8`:
#   1. a fill with zero calls `calloc` (or `memset`);
#   2. a fill with a value known only at run time calls `memset`;
#   3. neither function holds the overlap check.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-release-fill: $KAMA not built" >&2; exit 1; fi
if ! command -v clang >/dev/null 2>&1; then echo "check-release-fill: SKIP (no clang on PATH)"; exit 0; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail=0

cat > "$tmp/fill.kama" <<'KAMA'
import { std::collections::FixedArray };
expose fn int32 fillzero(int32 n) {
    FixedArray<uint8> a = FixedArray.filled(size: cast<isize>(n), value: 0);
    return cast<int32>(a[cast<isize>(n - 1)]);
}
expose fn int32 fillbyte(int32 n, uint8 b) {
    FixedArray<uint8> a = FixedArray.filled(size: cast<isize>(n), value: b);
    return cast<int32>(a[cast<isize>(n - 1)]);
}
fn uint8 main() { return 0; }
KAMA
"$KAMA" transpile "$tmp/fill.kama" -o "$tmp/fill.c" >/dev/null 2>"$tmp/transpile.err" || {
    echo "check-release-fill: FAIL — transpile failed on the probe" >&2; sed 's/^/  /' "$tmp/transpile.err" >&2; exit 1; }
# kama's release C flags, reproduced (kama.driver.cpp, the release block).
clang -std=c11 -O3 -DNDEBUG -fwrapv -fno-math-errno -I "$ROOT/include" -S "$tmp/fill.c" -o "$tmp/fill.s" 2>"$tmp/cc.err" || {
    echo "check-release-fill: FAIL — clang could not compile the probe" >&2; sed 's/^/  /' "$tmp/cc.err" >&2; exit 1; }

# One function's asm: from its label (its module's name before its own, `fill_fillzero:`, with a `_` ahead on Mach-O) to
# the next function's end marker.
body() { awk -v n="$1" '$0 ~ "^_?fill_" n ":" { p = 1 } p { print } p && /(Lfunc_end|\.size|\.cfi_endproc|\.seh_endproc)/ { exit }' "$tmp/fill.s"; }

expect() {   # <function> <calls that prove a bulk fill, as a regex>
    body "$1" > "$tmp/$1.s"
    [ -s "$tmp/$1.s" ] || { echo "check-release-fill: FAIL — no asm found for $1, so nothing was checked" >&2; fail=1; return; }
    grep -Eq "(call|bl|jmp|b)[a-z]*[[:space:]]+_?($2)" "$tmp/$1.s" || {
        echo "check-release-fill: FAIL — $1 calls none of $2: the fill is an element at a time again" >&2; fail=1; }
    if grep -q 'copy_elements_check' "$tmp/$1.s"; then
        echo "check-release-fill: FAIL — $1 carries copyElements's overlap check; fillCopies must store each element plainly" >&2; fail=1
    fi
}
expect fillzero 'calloc|memset|bzero'
expect fillbyte 'memset'

[ "$fail" -eq 0 ] || exit 1
echo "check-release-fill: PASS (a FixedArray of bytes fills by calloc or memset in a release build)"
