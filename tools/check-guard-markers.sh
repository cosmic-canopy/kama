#!/bin/sh
# check-guard-markers.sh — the guard runner reads a guard's markers from its whole header, and refuses one below it (KR-574).
#
# tools/run-checks.sh reads `check-legs` and `check-heavy` from a guard's header. Until 2026-12-19 it read the first 40
# lines, and check-compiler-asan.sh had its `check-heavy` on line 41 from the day it landed, so the guard meant to run
# alone, under `./dev check`, ran in every run_tests.sh pool: on CI's Linux leg it grew to 8,124 s and pushed the test
# step past its 180 minutes. Nothing said the marker was lost. Held here, on a tree of the runner and three guards:
#   * a marker on line 45 of a long header is read: the guard is heavy, left out of the default set, and in `--all`'s;
#   * a marker line below a guard's first line of code stops the run, naming the guard and the line;
#   * a guard with no marker runs on the native leg alone.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"          # kama_rm_tree
tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-guard-markers: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }

mkdir -p "$tmp/tools"
cp "$ROOT/tools/run-checks.sh" "$ROOT/tools/kama-bin.sh" "$ROOT/tools/platform.sh" "$tmp/tools/"
# A marker is spelled through printf: a line of this file that began with one would be read as this guard's own.
mark() { printf '# check-%s: %s\n' "$1" "$2"; }
{ echo '#!/bin/sh'; i=2; while [ $i -le 44 ]; do echo "# line $i of a long header"; i=$((i + 1)); done
  mark heavy yes; echo 'echo heavy'; } > "$tmp/tools/check-long.sh"
{ echo '#!/bin/sh'; echo '# no marker'; echo 'echo plain'; } > "$tmp/tools/check-plain.sh"

list() { KAMA="$ROOT/kama" sh "$tmp/tools/run-checks.sh" --list "$@" > "$tmp/list" 2> "$tmp/err"; }
list || fail "the runner refused a tree with no stray marker" "$tmp/err"
[ "$(tr '\n' ' ' < "$tmp/list")" = "tools/check-plain.sh " ] \
    || fail "the default set is not the plain guard alone: a header's line-45 marker was not read" "$tmp/list"
echo "  ok: a marker on line 45 of a header is read, and leaves the heavy guard out of the default set"
list --all || fail "the runner refused --all" "$tmp/err"
[ "$(tr '\n' ' ' < "$tmp/list")" = "tools/check-long.sh tools/check-plain.sh " ] || fail "--all does not hold both" "$tmp/list"
list --leg san || fail "the runner refused --leg san" "$tmp/err"
[ ! -s "$tmp/list" ] || fail "a guard with no marker joined the san leg" "$tmp/list"
echo "  ok: --all adds it, and a guard with no marker runs on the native leg alone"

{ echo '#!/bin/sh'; echo '# a guard'; echo 'echo body'; mark heavy yes; } > "$tmp/tools/check-stray.sh"
st=0; list || st=$?
[ "$st" = 2 ] || fail "a marker below the code did not stop the run (exit $st)" "$tmp/err"
grep -q 'tools/check-stray.sh declares a marker on line 4, below its header (lines 1-2)' "$tmp/err" \
    || fail "the refusal does not name the guard and the line" "$tmp/err"
echo "  ok: a marker below a guard's first line of code stops the run, naming the guard and the line"

echo "check-guard-markers: OK (the runner reads a guard's whole header, and refuses a marker below it)"
