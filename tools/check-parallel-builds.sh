#!/bin/sh
# check-parallel-builds.sh — builds at once into one output directory each build their own program (KR-586).
#
# Why this guard exists. Through 0.9.1242 a build's generated C went into `dirname(-o)`, named for its modules (`main.c`,
# `std__ptr__ptr.c`), so `kama build x/main.kama -o out/x & kama build y/main.kama -o out/y` wrote one `out/main.c` twice
# before clang read it: each build said `built`, and both binaries were the same program, 10 of 10 runs on 0.9.1223. The
# build lock is per binary, so two binaries never waited for each other, and a loose file takes none. A debug and a
# release build side by side, or two programs of one project, could test or ship the wrong one. Since 0.9.1243 a build's
# generated files live in its own `.kama-cache/<binary>/`, one directory per output (Go's private work directory, and
# Nim's nimcache per program, at a fixed path).
#
# What it holds down: two programs that differ only in the code they exit with, built at once into one directory, as
# loose files, as two projects, and as two binaries of one project (a `--define` apart, so they share the project's
# name and its host header's), several times over; each binary must exit with its own code. A loose build still leaves
# nothing beside its output but what it built and the object cache (check-clean-tree holds the rest).
#
# Hermetic: a private mktemp dir, the compiler through $KAMA.
set -eu
exec </dev/null

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-parallel-builds: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d); trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-parallel-builds: FAIL — $*" >&2; exit 1; }

for d in x y; do
    code=11; [ $d = y ] && code=22
    mkdir -p "$tmp/$d" "$tmp/p$d/src"
    printf 'fn uint8 main() { return %s; }\n' "$code" > "$tmp/$d/main.kama"
    cp "$tmp/$d/main.kama" "$tmp/p$d/src/main.kama"
    printf '{ "name": "p%s", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } } }\n' "$d" > "$tmp/p$d/kama.json"
done
# One project, two binaries: `--define BIG` picks the other `code`.
mkdir -p "$tmp/pz/src"
printf '{ "name": "pz", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "flags": { "BIG": {} }, "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/pz/kama.json"
cat > "$tmp/pz/src/main.kama" <<'EOF'
@compileFor(BIG) fn uint8 code() { return 11; }
@compileFor(!BIG) fn uint8 code() { return 22; }
fn uint8 main() { return code(); }
EOF

# pair <label> <out dir> — builds $XARGS -o <out>/x and $YARGS -o <out>/y at once; x must exit 11 and y 22.
pair() {
    out=$2; kama_rm_tree "$out"; mkdir -p "$out"
    # shellcheck disable=SC2086  # the arguments are words, paths under mktemp's directory
    "$KAMA" build $XARGS -o "$out/x" > "$out.x.log" 2>&1 & px=$!
    "$KAMA" build $YARGS -o "$out/y" > "$out.y.log" 2>&1 & py=$!
    wait $px || { cat "$out.x.log" >&2; fail "$1: the build of x failed"; }
    wait $py || { cat "$out.y.log" >&2; fail "$1: the build of y failed"; }
    set +e; "$out/x"; rx=$?; "$out/y"; ry=$?; set -e
    [ $rx = 11 ] && [ $ry = 22 ] || fail "$1: x exited $rx and y $ry, where 11 and 22: one build compiled the other's C"
}

i=1
while [ $i -le 5 ]; do
    XARGS="$tmp/x/main.kama"; YARGS="$tmp/y/main.kama"; pair "loose files, round $i" "$tmp/out$i"
    left=$(cd "$tmp/out$i" && ls -A | grep -v '\.dSYM$' | grep -v '^\.kama-cache$' | LC_ALL=C sort | tr '\n' ' ')
    case "$left" in "x y "|"x.exe y.exe ") ;; *) fail "loose files, round $i: the output directory holds $left where only x and y";; esac
    XARGS="$tmp/px/kama.json"; YARGS="$tmp/py/kama.json"; pair "two projects, round $i" "$tmp/pout$i"
    XARGS="$tmp/pz/kama.json --define BIG"; YARGS="$tmp/pz/kama.json"; pair "one project's two binaries, round $i" "$tmp/zout$i"
    i=$((i + 1))
done
echo "check-parallel-builds: PASS (two programs built at once into one directory: loose files, two projects and one project's two binaries, 5 rounds each)"
