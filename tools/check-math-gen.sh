#!/bin/sh
# check-math-gen.sh — std::math's vectors, quaternions and matrices are GENERATED, so they must match their templates.
#
# tools/gen-math writes lib/std/math/{vec,quat,mat}_<element>.kama from one template per kind in tools/math-templates/
# (KR-343). The output is committed, so a reader, `kama query` and the language server see ordinary kama. That leaves
# room for a hand edit to one generated file: it compiles, its fixtures pass, and one element type quietly gets a
# surface or a fix the other five lack, which is the drift the generator exists to prevent. glam's CI runs the same
# check over its template-generated vector types.
#
# Regenerate into a temp dir and compare both ways: a generated file that differs, a committed one the generator no
# longer writes (a row taken out of its table), and one it writes that was never committed. No build is needed.
#
# Run standalone or from `./dev check` (which glob-enrolls every tools/check-*.sh).
set -eu
exec </dev/null

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"          # kama_rm_tree
MATH="$ROOT/lib/std/math"

tmp=$(mktemp -d); trap 'kama_rm_tree "$tmp"' EXIT
mkdir "$tmp/out"

sh "$ROOT/tools/gen-math" "$tmp/out" 2>"$tmp/generr" || {
    echo "check-math-gen: FAIL — tools/gen-math did not run" >&2
    sed 's/^/    /' "$tmp/generr" >&2
    exit 1; }

fail=0
for f in "$tmp"/out/*.kama; do
    n=$(basename "$f")
    if [ ! -f "$MATH/$n" ]; then
        echo "check-math-gen: FAIL — tools/gen-math writes lib/std/math/$n, which is not committed" >&2
        fail=1; continue
    fi
    if ! diff -u "$MATH/$n" "$f" > "$tmp/drift"; then
        echo "check-math-gen: FAIL — lib/std/math/$n differs from what its template generates" >&2
        sed -n '1,30p' "$tmp/drift" >&2
        _n=$(wc -l < "$tmp/drift")
        [ "$_n" -gt 30 ] && echo "  … $((_n - 30)) more diff lines" >&2
        fail=1
    fi
done
for f in "$MATH"/vec_*.kama "$MATH"/quat_*.kama "$MATH"/mat_*.kama; do
    [ -f "$f" ] || continue
    n=$(basename "$f")
    if [ ! -f "$tmp/out/$n" ]; then
        echo "check-math-gen: FAIL — lib/std/math/$n is committed, but tools/gen-math no longer writes it" >&2
        fail=1
    fi
done

if [ "$fail" -ne 0 ]; then
    echo "  Edit the template in tools/math-templates/, never a generated file, then regenerate and commit both:" >&2
    echo "  tools/gen-math" >&2
    exit 1
fi
echo "check-math-gen: PASS ($(ls "$tmp"/out | wc -l | tr -d ' ') files in lib/std/math match tools/math-templates/)"
