#!/bin/sh
# check-release-loop.sh — in a release build, a loop that writes the bytes of an array held in a field reads the array's
# pointer once.
#
# Why this guard exists. `this.fb[i] = b` stores through a `uint8_t*`, which C lets change anything, the array's own
# pointer and size included, so clang loads both again after every byte. Through 0.9.1523 a renderer paid that for each
# byte of each pixel. The emitter now copies an array's header to a local ahead of a loop that only computes numbers
# (LoopScan, KR-796). Nothing else tells when it stops: every byte is still right, and the program is only slower.
#
# So this reads the IR, where a load of a pointer looks the same for every target. Two claims:
#   1. a loop that writes one field array and reads another loads two pointers, one an array, and no more;
#   2. so does the same loop inside a second one.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-release-loop: $KAMA not built" >&2; exit 1; fi
if ! command -v clang >/dev/null 2>&1; then echo "check-release-loop: SKIP (no clang on PATH)"; exit 0; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail=0

cat > "$tmp/loop.kama" <<'KAMA'
import { std::collections::FixedArray };
type resource Raster {
    FixedArray<uint8> fb; FixedArray<uint8> tex; int32 w; int32 h;
    public ctor make(int32 w, int32 h) {
        this.w = w; this.h = h;
        this.fb = FixedArray.filled(size: cast<isize>(w * h * 3), value: 0);
        this.tex = FixedArray.filled(size: cast<isize>(w * h * 3), value: 9);
    }
    public fn void span(isize n) {
        isize i = 0;
        while (i + 2 < n) {
            this.fb[i] = this.tex[i] / 2;
            this.fb[i + 1] = this.tex[i + 1] / 3;
            this.fb[i + 2] = this.tex[i + 2] / 5;
            i = i + 3;
        }
    }
    public fn void rect() {
        for (int32 y = 0; y < this.h; y++) {
            for (int32 x = 0; x < this.w; x++) {
                isize at = cast<isize>((y * this.w + x) * 3);
                this.fb[at] = this.tex[at] / 2;
                this.fb[at + 1] = this.tex[at + 1] / 3;
            }
        }
    }
}
fn uint8 main() { Raster r = Raster.make(w: 4, h: 4); r.span(n: 48); r.rect(); return 0; }
KAMA
"$KAMA" transpile "$tmp/loop.kama" -o "$tmp/loop.c" >/dev/null 2>"$tmp/transpile.err" || {
    echo "check-release-loop: FAIL — transpile failed on the probe" >&2; sed 's/^/  /' "$tmp/transpile.err" >&2; exit 1; }
# kama's release C flags, reproduced (kama.driver.cpp, the release block).
clang -std=c11 -O3 -DNDEBUG -fwrapv -fno-math-errno -I "$ROOT/include" -S -emit-llvm "$tmp/loop.c" -o "$tmp/loop.ll" 2>"$tmp/cc.err" || {
    echo "check-release-loop: FAIL — clang could not compile the probe" >&2; sed 's/^/  /' "$tmp/cc.err" >&2; exit 1; }

once() {   # <method>: it stores bytes, and loads two pointers (`ptr`, or `i8*` before clang 15)
    awk -v n="Raster__$1" '/^define / && index($0, n "(") { p = 1 } p { print } p && /^}/ { exit }' "$tmp/loop.ll" > "$tmp/$1.ll"
    grep -Eq 'store (i8|<[0-9]+ x i8>)' "$tmp/$1.ll" || {
        echo "check-release-loop: FAIL — no byte store found in $1, so nothing was checked" >&2; fail=1; return; }
    loads=$(grep -cE '= load (ptr|i8\*),' "$tmp/$1.ll" || true)
    [ "$loads" -eq 2 ] || {
        echo "check-release-loop: FAIL — $1 loads an array's pointer $loads times, not once for each of its two arrays" >&2; fail=1; }
}
once span
once rect

[ "$fail" -eq 0 ] || exit 1
echo "check-release-loop: PASS (a release loop over field arrays of bytes loads each array's pointer once)"
