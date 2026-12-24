#!/bin/sh
# check-build-mark.sh — every program whose `main` is kama's carries the build mark, and a reader finds it with no tool.
#
# The defect this guards (KR-472, measured 2026-12-06 at 0.9.1074). The VS Code extension decided "is this binary kama's"
# and "which names does it hold" by running `nm`, and `nm` failed three ways:
#   * Windows has none: neither a bundled install nor msys2 off the Windows PATH carries one. A detected session showed
#     C names on both ABIs.
#   * An MSVC image has no symbol table, because its names are in the PDB. Even with `nm` the session was declined,
#     F5's opt-in included.
#   * A symbol table lists no types, so on every OS a local's type kept its defaulted arguments
#     (`DynamicArray<int32, kama::GlobalAllocator>`) where its frame dropped them.
# Since 0.9.1075 the emitter writes a mark beside the hosted `main`: `0xFF`, then `kama build:` and the version, in a
# section of its own (SPEC.md § *C names*). The extension reads it by section name (names.buildMark), and takes its
# table from `kama demangle --table`.
#
# What this holds:
#   1. Both tiers on the host carry exactly one mark. Release links collect unreferenced sections, and mingw's GNU ld
#      drops a `used` constant there; `main`'s read of the mark is what keeps it.
#   2. The MSVC ABI on a Windows host with Visual Studio, in both tiers: the image the old gate could not read.
#   3. A library with no `main` carries none: kama's `main` is not in it, so the program it ends up in is not kama's.
#   4. names.buildMark reads the version back, with every way node starts a process made to throw, and answers null
#      for the library. On macOS it also reads a universal binary.
#   5. `--table` gives a local's type and its frame one spelling.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-build-mark: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-build-mark: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }
ok()   { echo "  ok: $1"; }

version=$("$KAMA" --version | sed 's/^kama //')
exe=
dll=.so
case "$(uname -s 2>/dev/null || echo unknown)" in
    Darwin) host=macos; dll=.dylib ;;
    MINGW*|MSYS*|CYGWIN*) host=windows; exe=.exe; dll=.dll ;;
    *)      host=other ;;
esac

cat > "$tmp/probe.kama" <<'KAMA'
import { std::collections::DynamicArray };
fn uint8 main() {
    DynamicArray<int32> xs = DynamicArray.empty();
    xs.add(item: 42);
    if (xs.length() == 1) { return 42; }
    return 1;
}
KAMA
cat > "$tmp/lib.kama" <<'KAMA'
expose fn int32 answer() { return 42; }
KAMA

# How many marks a file holds. One per program: a second would mean two `main`s' worth of C were linked together.
marks() { LC_ALL=C grep -ao "$(printf '\377')kama build:" "$1" | wc -l | tr -d ' '; }

# `program <label> <out> <build flags...>`: build the probe, run it, and count its marks.
built=""
program() {
    label=$1; out=$2; shift 2
    "$KAMA" build "$tmp/probe.kama" "$@" -o "$out" > "$tmp/out" 2>&1 || return 1
    st=0; "$out$exe" > /dev/null 2>&1 || st=$?
    [ "$st" -eq 42 ] || fail "$label: the probe exited $st, not 42"
    n=$(marks "$out$exe")
    [ "$n" = 1 ] || fail "$label: the binary holds $n build marks, not 1"
    built="$built $out$exe"
    ok "$label: one mark"
}

# ---- 1. the host, both tiers -----------------------------------------------------------------------------------
program "host debug" "$tmp/dbg" || fail "the host debug build failed" "$tmp/out"
program "host release" "$tmp/rel" --release || fail "the host release build failed" "$tmp/out"

# ---- 2. the MSVC ABI -----------------------------------------------------------------------------------------------
if [ "$host" = windows ]; then
    if program "msvc debug" "$tmp/msvc_dbg" --target x86_64-windows-msvc; then
        program "msvc release" "$tmp/msvc_rel" --target x86_64-windows-msvc --release \
            || fail "the msvc release build failed" "$tmp/out"
    elif grep -qF 'no Visual Studio' "$tmp/out"; then
        echo "  skip: the MSVC ABI — no Visual Studio on this host"
    else
        fail "the msvc debug build failed" "$tmp/out"
    fi
fi

# ---- 3. a library with no `main` ---------------------------------------------------------------------------------
shared="$tmp/shared/lib$dll"
for kind in shared static; do
    mkdir -p "$tmp/$kind"
    case $kind in
        shared) set -- --shared -o "$shared" ;;
        static) set -- --select OUTPUT=STATIC -o "$tmp/static/lib" ;;
    esac
    "$KAMA" build "$tmp/lib.kama" "$@" > "$tmp/out" 2>&1 || fail "the $kind library build failed" "$tmp/out"
    for f in "$tmp/$kind"/*; do
        [ -f "$f" ] || continue
        n=$(marks "$f")
        [ "$n" = 0 ] || fail "$kind library: $(basename "$f") holds $n build marks; a library has no \`main\` of kama's"
    done
    ok "$kind library: no mark"
done
[ -f "$shared" ] || fail "the shared library build wrote no $(basename "$shared")"

# ---- 4 and 5. the extension's reader, with no tool, and the table ---------------------------------------------------
if ! command -v node >/dev/null 2>&1; then
    echo "check-build-mark: OK (marks only — no node on this host to run the extension's reader)"
    exit 0
fi
if [ "$host" = macos ] && command -v lipo >/dev/null 2>&1; then
    if lipo -create "$tmp/dbg" -output "$tmp/fat" 2>/dev/null; then built="$built $tmp/fat"; else echo "  skip: lipo made no universal binary"; fi
fi
"$KAMA" demangle "$tmp/probe.kama" --table > "$tmp/table" 2> "$tmp/out" || fail "\`kama demangle --table\` failed" "$tmp/out"
cat > "$tmp/read.js" <<'JS'
const [names, version, table, lib, ...bins] = process.argv.slice(2);
// No tool, by construction rather than by PATH: a reader that starts a process fails here on every host.
const cp = require('child_process');
for (const f of ['spawn', 'spawnSync', 'exec', 'execSync', 'execFile', 'execFileSync', 'fork'])
  cp[f] = () => { throw new Error('the build mark reader started a process (child_process.' + f + ')'); };
const { buildMark, parseTable, makeTable } = require(names);
const fs = require('fs');
let bad = 0;
const check = (got, want, what) => {
  if (got === want) { console.log('  ok: ' + what); return; }
  console.log('FAIL: ' + what + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want)); bad++;
};
for (const b of bins) check(buildMark(b), version, 'buildMark reads ' + require('path').basename(b) + ' with no tool');
check(buildMark(lib), null, 'buildMark: the shared library is not a kama program');
const t = makeTable(parseTable(fs.readFileSync(table, 'utf8')));
const DA = 'std__collections__DynamicArray__kama_of__int32__kama_and__kama__GlobalAllocator__kama_end';
check(t.type(DA), 'std::collections::DynamicArray<int32>', "--table: a local's type drops its defaulted argument");
check(t.frame(DA + '__add'), 'std::collections::DynamicArray<int32>::add', '--table: ...as its frame does');
process.exit(bad ? 1 : 0);
JS
# shellcheck disable=SC2086
if ! node "$tmp/read.js" "$ROOT/editor/vscode/names.js" "$version" "$tmp/table" "$shared" $built > "$tmp/read" 2>&1; then
    fail "the extension's reader does not see what kama wrote" "$tmp/read"
fi
cat "$tmp/read"
echo "check-build-mark: OK (one mark per program, none in a library; the extension reads it with no tool)"
