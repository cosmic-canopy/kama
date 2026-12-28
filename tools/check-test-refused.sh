#!/bin/sh
# check-test-refused.sh — what `kama test` does beside running a test function (KR-747): the functions the compiler is to
# refuse, and the programs a test starts from outside.
#
#   1. `@test(refused:)` passes when the first error in the function holds the text, wherever the compiler reports it: at the
#      function, or at a generic it calls. A function it accepts and one it refuses with another error both fail, and say which;
#   2. such a function is in no check and no build, so a project that has some still passes one;
#   3. `std::test::program` finds the project's own executable and the ones `programs` lists, built as the tests are, release
#      or debug, and only when a test names one;
#   4. a program that does not build ends the run with status 2, and `--no-cache` leaves no project's `out/` behind.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-test-refused: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-test-refused: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }
TMPDIR="$tmp/scratch"; export TMPDIR; mkdir "$TMPDIR"

# run <status> <name> <args…>: `kama test` with those arguments, its output in $tmp/<name>.out
run() {
    want=$1; name=$2; shift 2; rc=0
    "$KAMA" test "$@" > "$tmp/$name.out" 2>&1 || rc=$?
    [ "$rc" = "$want" ] || fail "\`kama test $*\` answered $rc, not $want:" "$tmp/$name.out"
}
said() { grep -qF -- "$2" "$tmp/$1.out" || fail "the report does not say \`$2\`:" "$tmp/$1.out"; }

# ---- 1: refusals ----------------------------------------------------------------------------------
mkdir -p "$tmp/shop/src"
printf '{ "name": "shop", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$tmp/shop/kama.json"
cat > "$tmp/shop/src/shop.kama" <<'KAMA'
export { Till, twice, small, tiny };
type resource Till {
    int32 coins;
    public ctor make(int32 coins) { this.coins = coins; }
    ~Till() { }
    public const fn int32 count() { return this.coins; }
}
fn T twice<T: Additive<T>>(T x) { return x + x; }
fn void small<T>() { comptime assert(cond: sizeof(T) <= 4, msg: "too big"); }
fn void tiny<T>() { comptime assert(cond: sizeof(T) <= 1, msg: "not a byte"); }
KAMA
cat > "$tmp/shop/src/shop_test.kama" <<'KAMA'
file @compileFor(KAMA_TEST);
import { Till, twice, small, tiny };

@test fn void aRuns() { Till t = Till.make(coins: 3); assert(cond: t.count() == 3, msg: ""); }

@test(refused: "coins")
fn void bPrivateField() {
    Till t = Till.make(coins: 3);
    int32 n = t.coins;
}

@test(refused: "moved")
fn void bUsedAfterMove(int32 coins) {
    Till t = Till.make(coins: coins);
    Till u = give t;
    int32 n = t.count();
}
@test(refused: "Additive") fn Till bNoSum() { return twice(x: Till.make(coins: 1)); }
@test(refused: "too big") fn void bTooBig() { small::<int64>(); }
@test(refused: "too big") fn void bTooBigToo() { small::<float64>(); }
@test(refused: "not a byte") fn void bNotAByte() { tiny::<int32>(); }
@test(refused: "unknown function") fn void bOne() { nowhere(); } @test(refused: "a number was expected") fn void bTwo() { int32 n = "s"; }

@test(refused: "too big") fn void cAccepted() { small::<int32>(); }
@test(refused: "a string was expected") fn void cAnotherError() { int32 n = "s"; }
@test(refused: "too big", skip: "not yet") fn void cSkipped() { small::<int32>(); }
KAMA
run 0 refused "$tmp/shop/kama.json" --filter shop::b
said refused 'kama test: 8 passed in '
run 1 shop "$tmp/shop/kama.json"
said shop 'kama test: 9 passed, 2 failed, 1 skipped in '
said shop 'shop_test.kama:24): the compiler accepts it, and `refused:` says an error with "too big"'
said shop 'shop_test.kama:25): `refused:` says "a string was expected", and its first error is another'
said shop 'shop_test.kama:25: a local is declared `int32`, so it cannot be initialized with a `string`'
said shop 'shop_test.kama:26): not yet'
run 0 list "$tmp/shop/kama.json" --list --json --filter bUsedAfterMove
said list '"refused":"moved"'

# ---- 2: in no other command -----------------------------------------------------------------------
for verb in check "build -o $tmp/shop/libshop.a"; do
    "$KAMA" $verb "$tmp/shop/kama.json" >/dev/null 2>"$tmp/verb.err" || fail "[kama $verb] read a function that is there to be refused:" "$tmp/verb.err"
done

# ---- 3: the programs the tests start --------------------------------------------------------------
mkdir -p "$tmp/tool/src" "$tmp/tool/helper/src" "$tmp/tool/idle/src" "$tmp/tool/tests/src"
printf '{ "name": "tool", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "flags": { "LOUD": {} }, "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/tool/kama.json"
printf '{ "name": "helper", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/tool/helper/kama.json"
printf '{ "name": "idle", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/tool/idle/kama.json"
printf '{ "name": "tool_tests", "version": "0.1.0", "kind": "tests", "programs": { "tool": "..", "helper": "../helper", "idle": "../idle" }, "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/tool/tests/kama.json"
cat > "$tmp/tool/src/main.kama" <<'KAMA'
@compileFor(!LOUD) fn uint8 more() { return 0; }
@compileFor(LOUD) fn uint8 more() { return 100; }
@compileFor(RELEASE) fn uint8 mode() { return 20; }
@compileFor(DEBUG) fn uint8 mode() { return 10; }
fn uint8 main() { return mode() + more(); }
KAMA
printf 'fn uint8 main() { return 7; }\n' > "$tmp/tool/helper/src/main.kama"
printf 'fn uint8 main() { this does not compile }\n' > "$tmp/tool/idle/src/main.kama"
cat > "$tmp/ends.kama" <<'KAMA'
import { std::process::Command, std::process::ExitStatus, std::test::program };
@compileFor(KAMA_TEST)
fn string ends(string path) {
    Command c = Command.make(program: give path);
    return match (c.run()) {
        case Ok(value: o): match (o.status()) { case Exited(code: n): "${n}"; case _: "a signal"; };
        case Err(error: _): "no start";
    };
}
KAMA
{ cat "$tmp/ends.kama"; echo '@test fn void starts() { assert(cond: ends(path: program(name: "tool")) == "10", msg: ""); }'; } > "$tmp/tool/src/main_test.kama"
{ cat "$tmp/ends.kama"
  echo '@test fn void startsTheTool() { assert(cond: ends(path: program(name: "tool")) == "10", msg: ""); }'
  echo '@test fn void startsAnother() { assert(cond: ends(path: program(name: "helper")) == "7", msg: ""); }'; } > "$tmp/tool/tests/src/all.kama"
run 0 nocache "$tmp/tool/tests/kama.json" --no-cache
said nocache 'kama test: 2 passed in '
[ -z "$(find "$tmp/tool" -name out)" ] || fail "\`--no-cache\` built a program into a project's folder: $(find "$tmp/tool" -name out)"
run 0 own "$tmp/tool/kama.json"
said own 'kama test: 1 passed in '
run 0 outside "$tmp/tool/tests/kama.json"
said outside 'kama test: 2 passed in '
run 1 release "$tmp/tool/tests/kama.json" --release
said release 'ends(path: program(name: "tool")) = "20"'
run 1 defined "$tmp/tool/kama.json" --define LOUD
said defined 'ends(path: program(name: "tool")) = "110"'
[ ! -d "$tmp/tool/idle/out" ] || fail "a program no test names was built"

# ---- 4: one that does not build -------------------------------------------------------------------
echo '@test fn void startsIdle() { string p = program(name: "idle"); }' >> "$tmp/tool/tests/src/all.kama"
run 2 broken "$tmp/tool/tests/kama.json"
said broken 'kama test: `idle`, which the tests start, did not build'
[ -z "$(ls -A "$TMPDIR")" ] || fail "the runs left files in the temporary folder: $(ls "$TMPDIR")"

echo "check-test-refused: OK (a refusal is judged by the first error in the function, or at the generic it calls, and is in no check or build; a test finds the project's program and the ones it lists, built as it is)"
