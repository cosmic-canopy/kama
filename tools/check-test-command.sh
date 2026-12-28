#!/bin/sh
# check-test-command.sh — `kama test` (KR-747), and what its words mean to every other command.
#
#   1. `KAMA_TEST` is a fact about the project under test and about nothing it is built from: on in its files, off in a
#      dependency's, whose tests are its own project's; `kama check` analyzes both sides of a gate on it;
#   2. a file gated on it may import a dev-dependency with no `--dev`, and an ungated file that does is told so;
#   3. a build is byte for byte the program it would be with no tests written.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-test-command: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-test-command: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }

# A project with a dependency and a dev-dependency, each a project beside it.
pkg() {   # pkg <dir> <name> <extra keys>
    mkdir -p "$tmp/$1/src"
    printf '{ "name": "%s", "version": "0.1.0", %s "modules": { ".": { "visibility": "public" } } }\n' "$2" "$3" > "$tmp/$1/kama.json"
}
pkg dep dep '"kind": "library",'
cat > "$tmp/dep/src/dep.kama" <<'KAMA'
export { three, whose };
fn int32 three() { return 3; }
@compileFor(KAMA_TEST)  fn int32 whose() { return 100; }
@compileFor(!KAMA_TEST) fn int32 whose() { return 1; }
@test fn void depsOwn() { assert(cond: three() == 3, msg: ""); }
KAMA
cat > "$tmp/dep/src/dep_test.kama" <<'KAMA'
file @compileFor(KAMA_TEST);
@test fn void needsWhatOnlyDepHas() { assert(cond: notInstalledHere() == 3, msg: ""); }
KAMA
pkg helper helper '"kind": "library",'
printf 'export { near };\nfn bool near(int32 a, int32 b) { return a - b < 2 && b - a < 2; }\n' > "$tmp/helper/src/helper.kama"
pkg app app '"kind": "executable", "entry": "src/main.kama", "dependencies": { "dep": { "path": "../dep" } }, "dev-dependencies": { "helper": { "path": "../helper" } },'
cat > "$tmp/app/src/main.kama" <<'KAMA'
import { dep::three, dep::whose };
export { total };
fn int32 total() { return three() + whose(); }
fn uint8 main() { return cast<uint8>(total()); }
@test fn void addsUp() { assert(cond: total() == 4, msg: ""); }
KAMA
cat > "$tmp/app/src/main_test.kama" <<'KAMA'
file @compileFor(KAMA_TEST);
import { helper::near, total };
@test fn void isNear() { assert(cond: near(a: total(), b: 5), msg: ""); }
KAMA
"$KAMA" pkg install "$tmp/app/kama.json" >/dev/null 2>"$tmp/install.err" || fail "could not install the project:" "$tmp/install.err"

# ---- 1 + 2: the flag's reach ----------------------------------------------------------------------
"$KAMA" check "$tmp/app/kama.json" >/dev/null 2>"$tmp/check.err" \
    || fail "a project whose test file uses a dev-dependency did not pass its check:" "$tmp/check.err"
grep -q "2 configurations" "$tmp/check.err" || fail "the check did not analyze the tests' configuration:" "$tmp/check.err"
if "$KAMA" check "$tmp/dep/kama.json" >/dev/null 2>"$tmp/dep.err"; then
    fail "the dependency's own check passed over an error in its own test file" "$tmp/dep.err"
fi
grep -qF "notInstalledHere" "$tmp/dep.err" && grep -qF "[kama test]" "$tmp/dep.err" \
    || fail "the dependency's own error was not reported under [kama test]:" "$tmp/dep.err"

# ...and a query answers about a test, gated file and all, as the editor does.
"$KAMA" query "$tmp/app/kama.json" "$tmp/app/src/main_test.kama" --search isNear --diagnostics > "$tmp/query.out" 2>&1 || true
grep -qF "function isNear" "$tmp/query.out" || fail "a query did not find a test by its name:" "$tmp/query.out"
! grep -q "error" "$tmp/query.out" || fail "a query reported a correct test file as broken:" "$tmp/query.out"

cp -R "$tmp/app" "$tmp/ungated"
sed -i.bak '1d' "$tmp/ungated/src/main_test.kama" && rm "$tmp/ungated/src/main_test.kama.bak"
if "$KAMA" build "$tmp/ungated/kama.json" -o "$tmp/ungated.bin" >/dev/null 2>"$tmp/ungated.err"; then
    fail "a build resolved a dev-dependency for an ungated file" "$tmp/ungated.err"
fi
grep -qF 'file @compileFor(KAMA_TEST);' "$tmp/ungated.err" \
    || fail "an ungated file importing a dev-dependency was not told about the gate:" "$tmp/ungated.err"

# ---- 3: a build is the same with tests and without them -------------------------------------------
"$KAMA" build "$tmp/app/kama.json" --release -o "$tmp/with/app" >/dev/null 2>"$tmp/build.err" || fail "the project did not build:" "$tmp/build.err"
rc=0; "$tmp/with/app" || rc=$?
[ "$rc" = 4 ] || fail "the program answered $rc, not 4: a dependency's gate followed KAMA_TEST in a build"
rm "$tmp/app/src/main_test.kama"
grep -v '^@test' "$tmp/app/src/main.kama" > "$tmp/m" && cp "$tmp/m" "$tmp/app/src/main.kama"
"$KAMA" build "$tmp/app/kama.json" --release -o "$tmp/without/app" >/dev/null 2>"$tmp/build.err" || fail "the project did not build without its tests:" "$tmp/build.err"
cmp -s "$tmp/with/app" "$tmp/without/app" || fail "a release build differs by the tests written beside it"

echo "check-test-command: OK (KAMA_TEST reaches the project under test alone, dev-dependencies resolve there, and a build is the same without its tests)"
