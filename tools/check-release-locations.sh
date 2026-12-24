#!/bin/sh
# check-release-locations.sh — `"release": { "locations": false }` leaves every `file:line` out of a release build (KR-548).
#
# A trap names its `file:line` in every build by default (SPEC § *clean trap*), so an edit that changes no code, such as
# a comment above it, moves a line and changes the build's bytes. A program that holds its web build's size to the byte
# says `"release": { "locations": false }` in its root manifest, or in one target's entry. Held here:
#   * a release build with it: a bounds miss, a `panic`, an `assert` and an access conflict each print their message
#     alone, a panic handler is handed `""` and 0, and no source file's name is in the binary;
#   * the same program with two lines added above it builds the same bytes;
#   * every `@trackCaller` route still builds and runs, with no hidden location to pass, and the C behind an
#     `@trackCaller extern fn` is handed `""` and 0: an isolate's panic raised again by a join or a `scope` names none;
#   * a debug build of the same project still names the location (a release build without the key is
#     check-panic-locations' to hold);
#   * a target's entry decides for that target alone: WASM's `false` leaves its wasm and JS the same bytes after the
#     shift, and the native build of the same manifest keeps its lines. That half runs where emcc is, the wasm leg.
#
# check-legs: native wasm
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-release-locations: $KAMA not built" >&2; exit 1; fi
tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-release-locations: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }

# project <name> <release object or ""> [<select object>] — a project whose source the caller writes into src/main.kama.
project() {
    mkdir -p "$tmp/$1/src"
    printf '{ "name": "probe", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",\n  "modules": { ".": { "visibility": "internal" } }%s%s }\n' \
        "${2:+, \"release\": $2}" "${3:+, \"select\": $3}" > "$tmp/$1/kama.json"
}
build() {   # <name> <out> [kama build flags...]
    n=$1; o=$2; shift 2
    "$KAMA" build "$tmp/$n/kama.json" "$@" -o "$o" > "$tmp/$n.build" 2>&1 || fail "$n did not build ($*)" "$tmp/$n.build"
}
# The program is `exec`ed, so no shell is left to write an abort's job notice into the stderr captured here: dash
# prints `Aborted (core dumped)` while a command's own `2>` is still in place. The outer shell's notice goes to
# /dev/null, from the braces: dash applies a subshell's own `2>` in the child. From $tmp, so a core file lands there.
run() { { (cd "$tmp" && sh -c 'exec "$1" >/dev/null 2>"$2"' _ "$1" "$tmp/run.err") || true; } 2>/dev/null; }
# stderr_is <case> <expected stderr, lines joined by `|`>
stderr_is() {
    got=$(tr -d '\r' < "$tmp/run.err" | tr '\n' '|')
    [ "$got" = "$2|" ] || fail "$1: stderr is not \`$2\`" "$tmp/run.err"
    echo "  ok: $1"
}
# A source file's name in a binary: a stem before `.kama`. The build mark's own section is named `.kama`, which is not one.
names_no_file() { ! LC_ALL=C grep -aqE '[A-Za-z0-9_-]\.kama' "$1" || fail "$2 still names a source file" ; }
# Two builds of one source differ on Windows in the PE header's TimeDateStamp and CheckSum: the link's clock, and a sum
# over the file. Both are zeroed before comparing, and nothing else is.
same_bytes() {
    cp "$1" "$tmp/x1"; cp "$2" "$tmp/x2"
    if [ "$(head -c 2 "$tmp/x1")" = MZ ]; then
        for f in "$tmp/x1" "$tmp/x2"; do
            pe=$(od -An -tu4 -j60 -N4 "$f" | tr -d ' ')
            for off in $((pe + 8)) $((pe + 88)); do
                printf '\000\000\000\000' | dd of="$f" bs=1 seek="$off" conv=notrunc 2>/dev/null
            done
        done
    fi
    cmp -s "$tmp/x1" "$tmp/x2"
}

BOUNDS='import { core::setPanicHandler, core::PanicInfo, core::eprintln };
unsafe fn void onPanic(const ref PanicInfo info) { string f = info.file(); int32 l = info.line(); eprintln(s: "hook [${f}] ${l}"); }
unsafe fn void install() { setPanicHandler(handler: onPanic); }
@trackCaller fn int32 at(InlineArray<int32>#(2) xs, isize i) { return xs[i]; }
fn uint8 main() { install(); InlineArray<int32>#(2) xs = [1, 2]; return cast<uint8>(at(xs: xs, i: 8)); }'

# One project built twice into two folders under one name, its source moved down two lines in between, so the two
# builds differ in the source's lines alone. Two projects linked to two names differed on CI's macOS leg (#634), where
# the linker signs every arm64 binary ad hoc and the signature carries the output's file name.
project bounds '{ "locations": false }'
mkdir -p "$tmp/b1" "$tmp/b2"
printf '%s\n' "$BOUNDS" > "$tmp/bounds/src/main.kama"
build bounds "$tmp/b1/probe.exe" --release
{ printf '// two lines above the code move every line, and no byte\n\n'; printf '%s\n' "$BOUNDS"; } > "$tmp/bounds/src/main.kama"
build bounds "$tmp/b2/probe.exe" --release
printf '%s\n' "$BOUNDS" > "$tmp/bounds/src/main.kama"   # back, for the debug build's line 5 below
run "$tmp/b1/probe.exe"
stderr_is 'a bounds miss prints its message alone, and the handler is handed "" and 0' \
    'kama: index 8 is out of bounds for length 2|hook [] 0'
names_no_file "$tmp/b1/probe.exe" "the release build"
echo "  ok: no source file is named in the binary"
if ! same_bytes "$tmp/b1/probe.exe" "$tmp/b2/probe.exe"; then
    n=$(cmp -l "$tmp/x1" "$tmp/x2" 2>/dev/null | wc -l | tr -d ' ')
    cmp -l "$tmp/x1" "$tmp/x2" 2>&1 | head -20 > "$tmp/diff" || true
    fail "two lines added above the code changed $n of the release build's bytes; the first (offset from 1, octal):" "$tmp/diff"
fi
echo "  ok: two lines added above the code change no byte"
build bounds "$tmp/bounds-debug.exe"
run "$tmp/bounds-debug.exe"
stderr_is 'a debug build of the same project still names the location' \
    'kama: index 8 is out of bounds for length 2 (probe/main.kama:5)|hook [probe/main.kama] 5'

project panic '{ "locations": false }'
printf 'fn uint8 main() {\n    panic(msg: "here");\n}\n' > "$tmp/panic/src/main.kama"
build panic "$tmp/panic.exe" --release; run "$tmp/panic.exe"
stderr_is 'a panic prints its message alone' 'kama: panic: here'

project assert '{ "locations": false }'
printf 'fn uint8 main() {\n    int32 n = 0;\n    assert(cond: n == 1, msg: "");\n    return 0;\n}\n' > "$tmp/assert/src/main.kama"
build assert "$tmp/assert.exe" --release; run "$tmp/assert.exe"
stderr_is 'an assert prints its condition alone' 'assertion failed: n == 1'

project conflict '{ "locations": false }'
cp "$ROOT/tests/trap/shared_ref_into_heap.kama" "$tmp/conflict/src/main.kama"
build conflict "$tmp/conflict.exe" --release; run "$tmp/conflict.exe"
stderr_is 'an access conflict names neither site' \
    'kama: panic: a `Shared` value is accessed while a mutation of it is in progress — the mutation may free what the access points into'
names_no_file "$tmp/conflict.exe" "the access conflict's release build"

project track '{ "locations": false }'
cp "$ROOT/tests/track_caller_ok.kama" "$tmp/track/src/main.kama"
build track "$tmp/track.exe" --release
st=0; "$tmp/track.exe" >/dev/null 2>&1 || st=$?
[ "$st" = 42 ] || fail "every \`@trackCaller\` route, built with no location to pass, exited $st, not 42"
echo "  ok: every @trackCaller route builds and runs with no location to pass"

# An isolate's panic raised again by `join()`, whose C is an `@trackCaller extern fn`: its two arguments are fixed, so it
# is handed `""` and 0. The line keeps how the panic came back, and names no join, as a `scope`'s brace names none.
for kase in join scope; do
    project "$kase" '{ "locations": false }'
    cp "$ROOT/tests/trap/onpanic_isolate_$kase.kama" "$tmp/$kase/src/main.kama"
    build "$kase" "$tmp/$kase.exe" --release; run "$tmp/$kase.exe"
    how=$([ "$kase" = join ] && echo 'the join' || echo 'the `scope`')
    [ "$(tr -d '\r' < "$tmp/run.err" | tail -1)" = "kama: division by zero, raised again by $how" ] \
        && ! grep -q 'kama:[0-9]' "$tmp/run.err" || fail "an isolate's panic raised again by $how names a line" "$tmp/run.err"
    echo "  ok: an isolate's panic raised again by $how names no line"
    names_no_file "$tmp/$kase.exe" "the $kase's release build"
done

if command -v "${EMCC:-emcc}" >/dev/null 2>&1 && command -v node >/dev/null 2>&1; then
    WASM_ONLY='{ "TARGET": { "WASM": { "release": { "locations": false } } } }'
    MAIN='fn int32 at(InlineArray<int32>#(2) xs, isize i) { return xs[i]; }
fn uint8 main() { InlineArray<int32>#(2) xs = [1, 2]; return cast<uint8>(at(xs: xs, i: 8)); }'
    project web '' "$WASM_ONLY"; printf '%s\n' "$MAIN" > "$tmp/web/src/main.kama"
    project webshift '' "$WASM_ONLY"; { printf '// moved\n\n'; printf '%s\n' "$MAIN"; } > "$tmp/webshift/src/main.kama"
    mkdir -p "$tmp/w1" "$tmp/w2"
    build web "$tmp/w1/probe.js" --target wasm --cc "${EMCC:-emcc}" --release
    build webshift "$tmp/w2/probe.js" --target wasm --cc "${EMCC:-emcc}" --release
    for f in probe.js probe.wasm; do
        cmp -s "$tmp/w1/$f" "$tmp/w2/$f" || fail "two lines added above the code changed the wasm release build's $f"
    done
    names_no_file "$tmp/w1/probe.wasm" "the wasm release build"
    echo "  ok: a WASM entry's \`false\`: the wasm and the JS are the same bytes after the shift, and name no file"
    (cd "$tmp/w1" && node probe.js) >/dev/null 2>"$tmp/run.err" || true
    [ "$(head -1 "$tmp/run.err" | tr -d '\r')" = 'kama: index 8 is out of bounds for length 2' ] \
        || fail "the wasm build's trap does not print its message alone" "$tmp/run.err"
    echo "  ok: ...and its trap prints its message alone"
    build web "$tmp/native.exe" --release; run "$tmp/native.exe"
    stderr_is "...while the native build of the same manifest keeps its lines" \
        'kama: index 8 is out of bounds for length 2 (probe/main.kama:1)'
else
    echo "  (the WASM entry's half needs emcc and node, which the wasm leg has; not run here)"
fi

echo "check-release-locations: OK (with release.locations false, every trap prints its message alone and an edit that moves code moves no byte)"
