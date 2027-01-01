#!/bin/sh
# check-unchanged.sh — what a build leaves alone because nothing changed is what it would have made.
#
# The rule of every cache kama has: it may miss, and it never says "unchanged" when it is not so. check-obj-cache.sh and
# check-obj-cache-headers.sh hold it for one C file's object. This is the rest of a build.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-unchanged: $KAMA not built" >&2; exit 1; fi

WORK=$(mktemp -d)
trap 'kama_rm_tree "$WORK"' EXIT
fail=0
bad() { echo "check-unchanged: FAIL — $1" >&2; fail=1; }
ok()  { echo "  ok: $1"; }

# 1. An asset beside the program is the project's asset. The copy is skipped when it is still its source's, and a file's own
#    time does not say so: `cp -p`, `tar` and `rsync -t` put an older one in its place. Through 0.10.27 a replacement of the
#    same size with an older time kept the old copy, and the program shipped it.
P="$WORK/assets"
mkdir -p "$P/src" "$P/data"
echo '{ "name": "lays", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "assets": "data",
  "modules": { ".": { "visibility": "internal" } } }' > "$P/kama.json"
echo 'fn uint8 main() { return 0; }' > "$P/src/main.kama"
printf 'one' > "$P/data/a.txt"; printf 'same' > "$P/data/b.txt"
printf 'two' > "$WORK/older"; touch -t 202001010000 "$WORK/older"
lay() { ( cd "$P" && "$KAMA" build kama.json -o made/lays ) > "$WORK/log" 2>&1 || { sed 's/^/    /' "$WORK/log" >&2; bad "the build failed $1"; }; }
lay "with assets"
touch -t 203001010000 "$P/made/assets/b.txt"; touch -t 202901010000 "$WORK/mark"   # a time a second copy would take away
cp -p "$WORK/older" "$P/data/a.txt"
lay "after an asset was replaced"
if [ "$(cat "$P/made/assets/a.txt")" = two ]; then ok "an asset replaced by an older file of its size is copied again"
else bad "an asset replaced by an older file of its size kept its old copy"; fi
if [ -n "$(find "$P/made/assets/b.txt" -newer "$WORK/mark")" ]; then ok "one that did not change is not copied again"
else bad "an asset that did not change was copied again"; fi

[ "$fail" -eq 0 ] || exit 1
echo "check-unchanged: PASS"
