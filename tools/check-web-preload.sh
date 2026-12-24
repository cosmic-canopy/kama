#!/bin/sh
# check-web-preload.sh — a web build names its preloaded data file as the page fetches it, by its name and never by the
# folder it was built in, and kama's packing of `preloadFiles` stays emscripten's own (KR-479).
#
# emcc's file packager records the data file in the JS by the path the link's `-o` gave it, three times, while the
# page fetches it by its name alone: a release carried its builder's folders, a user name among them, and its bytes
# changed with the folder it was built in. kama runs the packager itself, from the output's folder, with what emcc
# gives it, and links its script where emcc does. That copy of emcc's `package_files` would go stale in silence the
# day an emsdk changed it, so this holds it to emcc's own:
#   - kama's debug build and emcc's own, linked from the output's folder (`-o x.js`), carry the same `--pre-js`
#     blocks byte for byte: the packager's script and emcc's ASSERTIONS check around the rest. Again with what reaches
#     the packager from the settings and flags (`ENVIRONMENT` without node, `LZ4`, `--use-preload-cache`);
#   - a release (Closure) built from another folder into an absolute `-o`, and a build from the project's own folder
#     with its manifest and `-o` spelled relative, name `x.data` and no folder of the build, and load it under node;
#   - a `--preload-file` in `ldflags` is refused, naming `preloadFiles`.
#
# check-legs: wasm
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
fail() { echo "check-web-preload: FAIL — $*" >&2; exit 1; }
emcc=${EMCC:-emcc}
command -v "$emcc" >/dev/null 2>&1 || fail "no emcc: this guard belongs to the wasm leg"

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
tag=$(basename "$tmp")   # in every path this guard builds into, so a JS that names one of them names it
p=$tmp/proj
mkdir -p "$p/src" "$p/data"
printf 'hello\n' > "$p/data/a.txt"
cat > "$p/src/main.kama" <<'EOF'
import { core::println, std::fs::readText };

fn string textOf(const ref string path) {
    return match (readText(path: path)) { case Ok(value: t): give t; case Err(error: e): "<unreadable>"; };
}

fn uint8 main() { println(s: "data: " + textOf(path: "/data/a.txt")); return 0; }
EOF
manifest() {   # manifest [EXTRA-KEYS]
    printf '{ "name": "pre", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "preloadFiles": ["data@/data"]%s,
  "modules": { ".": { "visibility": "internal" } } }\n' "${1:-}" > "$p/kama.json"
}
printf 'int main(void) { return 0; }\n' > "$tmp/m.c"
data=$(kama_native_path "$p/data")

# The bodies of the include blocks a debug JS marks with a path, the `--pre-js` files, numbered in order. emscripten's
# own parts (shell.js, preamble.js) are marked by a bare name.
blocks() {
    awk 'match($0, /^ *\/\/ (end )?include: /) {
             f = substr($0, RLENGTH + 1)
             if (f ~ /[\/:]/ || index(f, "\\")) { if ($0 ~ /end include: /) inb = 0; else { inb = 1; n++ }; next }
         }
         inb { print n ": " $0 }' "$1"
}
# same NAME KAMA-KEYS [EMCC-FLAGS…]: kama's debug build and emcc's own, linked from the output's folder, pack alike.
same() {
    name=$1; keys=$2; shift 2
    manifest "$keys"
    mkdir -p "$tmp/$name/k" "$tmp/$name/e"
    "$KAMA" build "$p/kama.json" --target WASM -o "$tmp/$name/k/x.js" >"$tmp/$name/k.log" 2>&1 \
        || { cat "$tmp/$name/k.log" >&2; fail "$name: kama's build failed"; }
    # `--output-eol linux` as kama's link passes it, so the two compare on a Windows host too.
    ( cd "$tmp/$name/e" && "$emcc" "$tmp/m.c" -o x.js --preload-file "$data@/data" --output-eol linux "$@" ) >"$tmp/$name/e.log" 2>&1 \
        || { cat "$tmp/$name/e.log" >&2; fail "$name: emcc's own build failed"; }
    blocks "$tmp/$name/e/x.js" > "$tmp/$name/e.blk"
    blocks "$tmp/$name/k/x.js" > "$tmp/$name/k.blk"
    [ -s "$tmp/$name/e.blk" ] || fail "$name: emcc's JS marks no --pre-js block, so there is nothing to compare"
    diff "$tmp/$name/e.blk" "$tmp/$name/k.blk" > "$tmp/$name/diff" \
        || { head -20 "$tmp/$name/diff" >&2
             fail "$name: kama's packing differs from emcc $("$emcc" --version | head -1 | sed 's/.*) //')'s own (< emcc, > kama).
      The packer's script is emscripten's own, so a difference there is in what kama hands the packager. The
      ASSERTIONS check (blocks 2 and last) is a copy in src/kama.driver.cpp that follows the emsdk CI installs, the
      latest: update the copy when this emsdk is newer, or this emsdk when it is older"; }
}
same default ""
same settings ', "emSettings": { "ENVIRONMENT": ["web"], "LZ4": 1 }, "ldflags": ["--use-preload-cache"]' \
    -sENVIRONMENT=web -sLZ4 --use-preload-cache
grep -q "indexedDB" "$tmp/settings/k/x.js" && grep -q "LZ4" "$tmp/settings/k/x.js" \
    && ! grep -q "require('fs')" "$tmp/settings/k/x.js" \
    || fail "the settings case compared equal without the preload cache, LZ4 and --no-node reaching the packager"

# loads DIR WHAT: the build in DIR names its data file x.data and no folder it was built in (outside a debug build's
# include marks, which name the files emcc read), and the page loads it under node, which reads it from where it runs.
loads() {
    grep -q "datafile_x\.data" "$1/x.js" || fail "$2: the JS does not name its data file x.data"
    if grep -v '// \(end \)\{0,1\}include: ' "$1/x.js" | grep -q "$tag"; then
        grep -v '// \(end \)\{0,1\}include: ' "$1/x.js" | grep -o "[^'\"]*$tag[^'\"]*" | head -3 >&2
        fail "$2: the JS names a folder it was built in"
    fi
    out=$(cd "$1" && node x.js 2>&1) || { printf '%s\n' "$out" >&2; fail "$2: node could not run it"; }
    [ "$out" = "data: hello" ] || { printf '%s\n' "$out" >&2; fail "$2: the page did not load its data"; }
}
manifest ""
mkdir -p "$tmp/rel"
( cd / && "$KAMA" build "$p/kama.json" --target WASM --release -o "$tmp/rel/x.js" ) >"$tmp/rel.log" 2>&1 \
    || { cat "$tmp/rel.log" >&2; fail "the release build failed"; }
loads "$tmp/rel" "a release built from / into an absolute -o"
( cd "$p" && "$KAMA" build kama.json --target WASM -o out/x.js ) >"$tmp/relative.log" 2>&1 \
    || { cat "$tmp/relative.log" >&2; fail "the build with a relative manifest and -o failed"; }
loads "$p/out" "a build whose manifest and -o are relative"

manifest ', "ldflags": ["--preload-file", "data@/data"]'
if "$KAMA" build "$p/kama.json" --target WASM -o "$tmp/refused/x.js" >"$tmp/refused.out" 2>"$tmp/refused.err"; then
    fail "a --preload-file in ldflags was accepted"
fi
grep -qF 'name the file in `preloadFiles`' "$tmp/refused.err" \
    || { cat "$tmp/refused.err" >&2; fail "a --preload-file in ldflags was refused for the wrong reason"; }

echo "check-web-preload: OK (kama packs as emcc does, twice; a release from / and a relative build name x.data and load it; --preload-file in ldflags refused)"
