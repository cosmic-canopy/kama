#!/bin/sh
# check-web-worklet.sh — a web build that runs in an AudioWorklet starts there, with no file it cannot fetch (KR-528).
#
# An AudioWorklet has no `fetch`. A build whose `ENVIRONMENT` was `worklet` alone used to pack the program's files all the
# same: its release waited on the data file forever, without a word, and its debug started without them. Held here, with
# node standing in for the worklet (no `fetch`, no `XMLHttpRequest`, no `process`, an `AudioWorkletGlobalScope`):
#   - a build that runs only in a worklet packs no file (no `<name>.data`, no loader), spelled three ways: a package's
#     target the program adopts, a list `["worklet"]`, and `-sENVIRONMENT=worklet` in `ldflags`. Debug and release start
#     in the worklet, a file in `embedFiles` reads through std::fs, and std::asset answers `unsupported`, not `not found`;
#   - a build that may run on a page and in a worklet (`node,worklet`) packs `<name>.data`: under node, the page, the asset
#     reads; in the worklet both modes start, the loader tries no fetch, and std::asset answers `unsupported`.
# The project's `assets` and a dependency's `preloadFiles` join every build, so each build here is handed both.
#
# check-legs: wasm
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
fail() { echo "check-web-worklet: FAIL — $*" >&2; exit 1; }
emcc=${EMCC:-emcc}
command -v "$emcc" >/dev/null 2>&1 || fail "no emcc: this guard belongs to the wasm leg"
command -v node >/dev/null 2>&1 || fail "no node: this guard belongs to the wasm leg"

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
mods='"SINGLE_FILE": 1, "MODULARIZE": 1, "EXPORT_ES6": 1, "INVOKE_RUN": 0'

# A package declaring a worklet target, which preloads a file of its own into every build.
mkdir -p "$tmp/wk/src" "$tmp/wk/data"
printf 'from the package\n' > "$tmp/wk/data/p.txt"
cat > "$tmp/wk/kama.json" <<EOF
{ "name": "wk", "version": "0.1.0", "kind": "library", "preloadFiles": ["data@/pkgdata"],
  "modules": { ".": { "visibility": "public" } },
  "select": { "TARGET": { "WORKLET": { "triple": "wasm32-emscripten-none",
    "emSettings": { "ENVIRONMENT": "worklet", $mods } } } } }
EOF
cat > "$tmp/wk/src/base.kama" <<'EOF'
export { one };
fn int32 one() { return 1; }
EOF

# The program: an asset, an embedded file, and the package's target adopted beside three of its own.
p=$tmp/app
mkdir -p "$p/src" "$p/assets" "$p/inner"
printf 'hello\n' > "$p/assets/a.txt"
printf 'inner\n' > "$p/inner/e.txt"
cat > "$p/kama.json" <<EOF
{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "assets": "assets", "embedFiles": ["inner@/inner"],
  "dependencies": { "wk": { "path": "../wk" } },
  "modules": { ".": { "visibility": "internal" } },
  "select": { "TARGET": { "HOST": {},
    "WORKLET": { "from": "wk" },
    "LISTED": { "triple": "wasm32-emscripten-none", "emSettings": { "ENVIRONMENT": ["worklet"], $mods } },
    "FLAG": { "triple": "wasm32-emscripten-none", "emSettings": { $mods }, "ldflags": ["-sENVIRONMENT=worklet"] },
    "BOTH": { "triple": "wasm32-emscripten-none", "emSettings": { "ENVIRONMENT": "node,worklet", $mods } } } } }
EOF
cat > "$p/src/main.kama" <<'EOF'
import { core::println, std::asset::read, std::fs::readText, wk::one };

unsafe fn string embedded() {
    return match (readText(path: "/inner/e.txt")) { case Ok(value: t): t.trim(); case Err(error: e): "<" + e.kind().message() + ">"; };
}
unsafe fn string asset() {
    return match (read(name: "a.txt")) { case Ok(value: b): { isize n = b.length(); return "read ${n} bytes"; } case Err(error: e): e.kind().message(); };
}
fn uint8 main() {
    println(s: "embedded: " + embedded());
    println(s: "asset: " + asset());
    return cast<uint8>(one() - 1);
}
EOF
"$KAMA" pkg install "$p/kama.json" >"$tmp/install.log" 2>&1 || { cat "$tmp/install.log" >&2; fail "pkg install failed"; }

# node run.mjs <dir> page|worklet: imports <dir>/engine.mjs, runs `main` and says how it went. The worklet has no fetch,
# no XMLHttpRequest and no process; a rejection the module leaves unhandled is printed, as a worklet's console shows it.
cat > "$tmp/run.mjs" <<'EOF'
import { pathToFileURL } from "node:url";
const [dir, where] = process.argv.slice(2);
const later = globalThis.setTimeout, exit = process.exit.bind(process);
process.on("unhandledRejection", (e) => console.log(`unhandled rejection: ${e && e.message}`));
if (where === "worklet") {
    delete globalThis.fetch; delete globalThis.XMLHttpRequest;
    globalThis.AudioWorkletGlobalScope = function () {};
    Object.defineProperty(globalThis, "process", { value: undefined, configurable: true, writable: true });
}
const mod = await import(pathToFileURL(`${dir}/engine.mjs`).href);
let done = false;
mod.default({}).then((m) => { done = true; console.log(`started; main returned ${m._main(0, 0)}`); },
                     (e) => { done = true; console.log(`rejected: ${e && e.message}`); });
later(() => { if (!done) console.log("still pending after 3 s"); exit(0); }, 3000);
EOF

# build TARGET MODE: into $tmp/out/TARGET-MODE, the JS copied to engine.mjs for node to import as a module.
build() {
    o=$tmp/out/$1-$2
    mkdir -p "$o"
    flag=""; [ "$2" = release ] && flag=--release
    # shellcheck disable=SC2086
    "$KAMA" build "$p/kama.json" --target "$1" $flag -o "$o/engine.js" >"$o.log" 2>&1 \
        || { cat "$o.log" >&2; fail "$1, $2: the build failed"; }
    cp "$o/engine.js" "$o/engine.mjs"
}
# run TARGET MODE WHERE EXPECTED-ASSET: the run starts, reads the embedded file, gets EXPECTED-ASSET, and tries no fetch.
run() {
    o=$tmp/out/$1-$2
    got=$(cd "$o" && node "$tmp/run.mjs" "$o" "$3" 2>&1) || { printf '%s\n' "$got" >&2; fail "$1, $2, $3: node failed"; }
    want="embedded: inner
asset: $4
started; main returned 0"
    [ "$got" = "$want" ] || { printf 'got:\n%s\nwanted:\n%s\n' "$got" "$want" >&2; fail "$1, $2, $3: the run did not go as it should"; }
}

for t in WORKLET LISTED FLAG; do
    for m in debug release; do
        build "$t" "$m"
        o=$tmp/out/$t-$m
        [ ! -e "$o/engine.data" ] || fail "$t, $m: a build that runs only in a worklet packed engine.data"
        ! grep -q "datafile_" "$o/engine.js" || fail "$t, $m: a build that runs only in a worklet carries the data file's loader"
        run "$t" "$m" worklet unsupported
    done
done
for m in debug release; do
    build BOTH "$m"
    [ -f "$tmp/out/BOTH-$m/engine.data" ] || fail "BOTH, $m: a build that may run on a page packed no engine.data"
    run BOTH "$m" page "read 6 bytes"
    run BOTH "$m" worklet unsupported
done

echo "check-web-worklet: OK (a worklet-only build packs nothing and starts, three spellings, debug and release; a page-and-worklet build reads on the page and starts in the worklet with no fetch; std::asset answers unsupported there)"
