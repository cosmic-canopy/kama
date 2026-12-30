#!/bin/sh
# check-test-command.sh — `kama test` (KR-747), and what its words mean to every other command.
#
#   1. `KAMA_TEST` is a fact about the project under test and about nothing it is built from: on in its files, off in a
#      dependency's, whose tests are its own project's; `kama check` analyzes both sides of a gate on it;
#   2. a file gated on it may import a dev-dependency with no `--dev`, and an ungated file that does is told so;
#   3. a build is byte for byte the program it would be with no tests written;
#   4. a failed `assert` in the project under test says what its two sides were, and a build's does not;
#   5. a panic, a failed `assert`, a crash in C, a hang, an `exit(0)` and an `Err` each cost one test and are told apart; what
#      a test started ends with it, a run leaves no file, and `--jobs 1` answers what the default does;
#   6. `--filter`, `--list`, `--json`, `--release`, the words after `--`, and the statuses 0, 1 and 2;
#   7. a project of kind "tests" is refused by every command that makes a program of it, and a workspace runs every member's
#      tests whichever fail.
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


# ---- 4: every way a test ends, told apart ---------------------------------------------------------
# A project of tests beside the dependency, with C in it to crash with and to leave a process behind.
pkg suite suite '"kind": "tests", "dependencies": { "dep": { "path": "../dep" } }, "cflags": ["-Iffi"], "csources": ["ffi/ends.c"],'
mkdir "$tmp/suite/ffi"
printf '#pragma once\nvoid ends_crash(void);\nvoid ends_leave(int code);\nvoid ends_child(void);\nvoid ends_flood(void);\n' > "$tmp/suite/ffi/ends.h"
cat > "$tmp/suite/ffi/ends.c" <<'C'
#include "ends.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <unistd.h>
#endif
void ends_crash(void) { volatile int* p = 0; *p = 1; }
void ends_leave(int code) { exit(code); }
/* A child that outlives its test unless somebody ends it, its process id in a file. */
void ends_child(void)
{
    long pid;
#ifdef _WIN32
    intptr_t h = _spawnlp(_P_NOWAIT, "ping", "ping", "-n", "300", "127.0.0.1", NULL);
    pid = (long)GetProcessId((HANDLE)h);
#else
    pid = (long)fork();
    if (pid == 0) { execlp("sleep", "sleep", "300", (char*)0); _exit(1); }
#endif
    FILE* f = fopen("child.pid", "w");
    if (f) { fprintf(f, "%ld\n", pid); fclose(f); }
}
void ends_flood(void) { for (int i = 0; i < 200000; ++i) printf("line %d\n", i); fflush(stdout); }
C
cat > "$tmp/suite/src/ends.kama" <<'KAMA'
import { dep::three, core::env::args };
extern "ends.h";
extern fn void ends_crash();
extern fn void ends_leave(int32 code);
extern fn void ends_child();
extern fn void ends_flood();
unsafe fn void crash() { ends_crash(); }
unsafe fn void leave(int32 code) { ends_leave(code: code); }
unsafe fn void child() { ends_child(); }
unsafe fn void flood() { ends_flood(); }
fn int32 spin(int32 from) { int32 n = from; while (n != 1000003) { n = n == 1000002 ? 0 : n + 1; } return n; }

type enum Broken implements Error {
    Because(string why);
    public const fn string message() { return match (this) { case Because(why: w): "because ${w}"; }; }
}

@test fn void aPasses() { println(s: "a test that passes is quiet"); assert(cond: three() == 3, msg: ""); }
@test fn void bPanics() { println(s: "said on the way"); panic(msg: "on purpose"); }
@test fn void cAsserts() { assert(cond: three() == 4, msg: "three"); }
@test fn void dCrashes() { crash(); }
@test(timeout: 1) fn void eHangs() { child(); assert(cond: spin(from: 0) == 1, msg: ""); }
@test fn void fStopsHalfway() { leave(code: 0); assert(cond: false, msg: "not reached"); }
@test fn Result<Unit, Broken> gErrs() { return Result::Err(error: Broken::Because(why: "it broke")); }
@test fn Result<Unit, Broken> hIsOk() { return Result::Ok(value: Unit::Unit); }
@test(panics: "on purpose") fn void iPanicsAsItSays() { panic(msg: "it was on purpose"); }
@test(panics: "on purpose") fn void jPanicsOtherwise() { panic(msg: "by mistake"); }
@test(panics: "on purpose") fn void kDoesNotPanic() { }
@test(skip: "no device here") fn void lIsSkipped() { crash(); }
@test(alone: true) fn void mHasItsWords() { assert(cond: args().count() == 0, msg: "the runner's own word was left in"); }
@test fn void nFloods() { flood(); panic(msg: "after all that"); }
KAMA
sed -i.bak '1s/.*/import { dep::three, core::env::args, core::println };/' "$tmp/suite/src/ends.kama" && rm "$tmp/suite/src/ends.kama.bak"
"$KAMA" pkg install "$tmp/suite/kama.json" >/dev/null 2>"$tmp/install.err" || fail "could not install the project of tests:" "$tmp/install.err"

export TMPDIR="$tmp/scratch"; mkdir "$TMPDIR"
run() {   # run <status> <out> <words...>
    want=$1; out=$2; shift 2; rc=0
    "$KAMA" test "$@" > "$tmp/$out.out" 2> "$tmp/$out.err" || rc=$?
    [ "$rc" = "$want" ] || fail "[kama test $*] answered $rc, not $want:" "$tmp/$out.err" "$tmp/$out.out"
}
run 1 ends "$tmp/suite/kama.json"
said() { grep -qF -- "$2" "$tmp/$1.out" || fail "the report of [$1] does not say: $2" "$tmp/$1.out"; }
said ends 'bPanics (' && said ends ': it panicked: on purpose ('
said ends '    said on the way'
said ends ': assertion failed: three() == 4'
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) crashed='by an access violation' ;; *) crashed='it was ended by SIG' ;; esac
grep 'dCrashes (' "$tmp/ends.out" | grep -qF "$crashed" || fail "a crash in C is not told as one:" "$tmp/ends.out"
said ends ': stopped after 1 second'
said ends ': the program ended with status 0 before the test did'
said ends ': it returned an `Err`: because it broke'
said ends ': `panics:` says "on purpose", and it panicked: by mistake ('
said ends ': it ended with no panic, and `panics:` says one with "on purpose"'
said ends 'lIsSkipped (' && said ends ': no device here'
said ends ': it panicked: after all that (' && said ends '    line 199999'
said ends ' bytes before this are left out)'
said ends 'kama test: 4 passed, 9 failed, 1 skipped in '
! grep -q 'aPasses\|a test that passes' "$tmp/ends.out" || fail "a test that passed is in the report:" "$tmp/ends.out"
[ "$(grep -c ^FAIL "$tmp/ends.out")" = 9 ] || fail "nine tests fail, and the report has another number:" "$tmp/ends.out"

# Nothing outlives the run: the process eHangs left behind, and the run's own files. Asked before anything else is started,
# and of the program's name as well as its number: a number is given out again, and other guards start processes beside this one.
[ -s "$tmp/suite/child.pid" ] || fail "eHangs did not leave its child's process id in the project's folder"
! grep -qF "cannot be put in a job" "$tmp/ends.err" || fail "a test's process was in no job, so what it started may outlive it:" "$tmp/ends.err"
left() {   # the process under that number, when it is the one eHangs started
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) tasklist //NH //FI "PID eq $1" //FI "IMAGENAME eq ping.exe" | grep -w "$1" ;;
        *) kill -0 "$1" 2>/dev/null && { ! command -v ps >/dev/null || ps -o pid=,lstart=,comm= -p "$1" | grep sleep; } ;;
    esac
}
tries=0
while left "$(cat "$tmp/suite/child.pid")" > "$tmp/left.out"; do
    tries=$((tries + 1)); [ $tries -lt 50 ] || fail "a process a test started was still running after the run:" "$tmp/left.out"
    sleep 0.1
done
[ -z "$(ls -A "$TMPDIR")" ] || fail "the run left files in the temporary folder: $(ls "$TMPDIR")"

said ends '    three() = 3'

# What a failed `assert` says of its two sides: each evaluated once, in the order written, a literal's not repeated, from a
# file that holds no test of its own too. A test that passes says nothing, and one that fails drops what it held.
cat > "$tmp/sides.kama" <<'KAMA'
import { core::println };
@generate(Equatable, Formattable) type value Point { public int32 x; public int32 y; public ctor make(int32 x, int32 y) { this.x = x; this.y = y; } }
type resource Name implements Equatable<This>, Formattable {
    string text;
    public ctor make(string text) { this.text = give text; }
    ~Name() { println(s: "drop ${this.text}"); }
    public const fn bool equals(const ref This other) { return this.text == other.text; }
    public const fn void format(ref Formatter f) { f.writeStr(s: ref this.text); }
}
type enum Plain { One, Two }
static int32 calls = 0;
fn int32 next() { calls = calls + 1; return calls; }
fn string shout(const ref string w) { return "${w}!\n"; }
fn Point at(int32 x) { return Point.make(x: x, y: 2); }
fn Name named(string n) { return Name.make(text: give n); }
fn Plain plain() { return Plain::Two; }
fn uint64 big() { return 18446744073709551615; }
@test fn void once() { assert(cond: next() == next(), msg: "called ${calls} times"); }
@test fn void strings() { string s = "a \"b\""; assert(cond: s == shout(w: s), msg: ""); }
@test fn void numbers() { assert(cond: big() < 5, msg: ""); }
@test fn void narrow() { int8 a = -3; assert(cond: a == 4, msg: ""); }
@test fn void sizes() { usize u = 3; isize i = -4; assert(cond: cast<isize>(u) == i, msg: ""); }
@test fn void truths() { int32 x = 4; assert(cond: x == 4 == false, msg: ""); }
@test fn void floats() { float64 d = 0.1; assert(cond: d + 0.2 == 0.3, msg: ""); }
@test fn void chars() { char c = 'é'; assert(cond: c == 'x', msg: ""); }
@test fn void values() { assert(cond: at(x: 1) == Point.make(x: 1, y: 3), msg: ""); }
@test fn void owners() { Name n = Name.make(text: "n"); assert(cond: n == named(n: "m"), msg: ""); }
@test fn void element() { InlineArray<int32>#(3) xs = [4, 5, 6]; assert(cond: xs[next()] == 4, msg: ""); }
@test fn void unshowable() { assert(cond: plain() == Plain::One, msg: ""); }
@test fn void holds() { Name n = Name.make(text: "n"); assert(cond: n == named(n: "n"), msg: ""); assert(cond: next() == 1, msg: ""); assert(cond: calls == 1, msg: ""); }
KAMA
run 1 sides "$tmp/sides.kama"
sed -n '/^FAIL/s/.*assertion failed: \(.*\) (sides.kama:[0-9]*)$/> \1/p; s/^    /  /p' "$tmp/sides.out" > "$tmp/sides.got"
cat > "$tmp/sides.want" <<'WANT'
> next() == next() — called 2 times
  next() = 1
  next() = 2
> s == shout(w: s)
  s = "a \"b\""
  shout(w: s) = "a \"b\"!\n"
> big() < 5
  big() = 18446744073709551615
> a == 4
  a = -3
> cast<isize>(u) == i
  cast<isize>(u) = 3
  i = -4
> x == 4 == false
  x == 4 = true
> d + 0.2 == 0.3
  d + 0.2 = 0.30000000000000004
> c == 'x'
  c = 'é'
> at(x: 1) == Point.make(x: 1, y: 3)
  at(x: 1) = Point { x: 1, y: 2 }
  Point.make(x: 1, y: 3) = Point { x: 1, y: 3 }
> n == named(n: "m")
  n = n
  named(n: "m") = m
> xs[next()] == 4
  xs[next()] = 5
> plain() == Plain::One
WANT
cmp -s "$tmp/sides.got" "$tmp/sides.want" || { diff "$tmp/sides.want" "$tmp/sides.got" >&2 || true; fail "a failed assert does not say its two sides as it should"; }
# ...and without a heap, everything but what a `Formattable` would build a string for.
{ sed -n '2p' "$tmp/sides.kama"; grep '^fn Point at\|void floats\|void values' "$tmp/sides.kama"; } > "$tmp/noheap.kama"
run 1 noheap "$tmp/noheap.kama" --no-heap
said noheap '    d + 0.2 = 0.30000000000000004' && ! grep -q '^    at(' "$tmp/noheap.out" || fail "a no-heap test formatted a value:" "$tmp/noheap.out"
printf 'fn uint8 main() { int32 got = 7; assert(cond: got == 3, msg: ""); return 0; }\n' > "$tmp/plain.kama"
"$KAMA" build "$tmp/plain.kama" -o "$tmp/plain" >/dev/null 2>&1 || fail "a program with an assert did not build"
( "$tmp/plain"; exit $? ) 2> "$tmp/plain.err" && fail "a false assert passed"
! grep -q 'got = ' "$tmp/plain.err" || fail "a build's assert says its sides, as only a test's does:" "$tmp/plain.err"

# How a test ended is what the program says of it apart from its output, so no text a test prints is taken for an end, and
# none of its output is taken for another's. Each line of the file says what it holds.
cat > "$tmp/words.kama" <<'KAMA'
import { core::print, core::println, std::app::quit };
@onPanic fn void contained(string s) { panic(msg: s); }
@test(panics: "boom") fn void aMidLine() { print(s: "working..."); panic(msg: "boom"); }
@test(panics: "second") fn void bTwoLines() { panic(msg: "first\nsecond"); }
@test fn void cRecovers() { contained(s: "boom"); }
@test(panics: "boom") fn void dPrintsOne() { println(s: "kama: panic: boom"); quit(code: 3); }
@test(panics: "boom") fn void eRecoversThenLeaves() { contained(s: "boom"); quit(code: 1); }
@test(panics: "boom") fn void fRecoversThenOther() { contained(s: "boom"); panic(msg: "other"); }
@test(panics: "words.kama") fn void gNamesItsFile() { panic(msg: "other"); }
@test fn void hHasANul() { println(s: "a\u{0}b"); println(s: "after it"); panic(msg: "x\u{0}y\nz"); }
KAMA
run 1 words "$tmp/words.kama"
said words 'kama test: 3 passed, 5 failed in '
said words 'words.kama:6): the program ended with status 3 before the test did'
said words 'words.kama:7): the program ended with status 1 before the test did'
said words 'words.kama:8): `panics:` says "boom", and it panicked: other (words.kama:8)'
said words 'words.kama:9): `panics:` says "words.kama", and it panicked: other (words.kama:9)'
tr '\000' '@' < "$tmp/words.out" > "$tmp/nul.out"
said nul 'words.kama:10): it panicked: x@y z (words.kama:10)' && said nul '    a@b' && said nul '    after it'

# Each test's process is an isolate of its own, so what one does is not held against another; `kama check` judges them the
# same way, a test that shares a value with another as one isolate; and a name of the user's is not one of the command's.
cat > "$tmp/isolates.kama" <<'KAMA'
import { std::concurrent::Fiber, std::concurrent::Isolate, std::memory::Shared, std::collections::DynamicArray };
fn int32 child(int32 n) { return n; }
fn void quiet(int32 n) { }
type resource Box {
    DynamicArray<int32> xs;
    public ctor make() { this.xs = DynamicArray::<int32>.empty(); this.xs.add(item: 1); }
    public fn void waits() { foreach (int32 x in this.xs) { Isolate f = spawn quiet(n: x); give f.join(); } }
}
@testFixture fn Shared<Box> box() { return new Box.make(); }
@test(fixture: box) fn void noFibers(ref Box b) { b.waits(); }
@test(fixture: box) fn void withFiber(ref Box b) { Fiber<int32> w = spawn fiber child(n: 1); int32 r = give w.join(); assert(cond: r == 1, msg: ""); }
KAMA
"$KAMA" check "$tmp/isolates.kama" >/dev/null 2>"$tmp/verb.err" || fail "a check held one test's fibers against another:" "$tmp/verb.err"
run 0 isolates "$tmp/isolates.kama"
sed 's/@testFixture fn/@testFixture(shared: true) fn/' "$tmp/isolates.kama" > "$tmp/together.kama"
run 2 together "$tmp/together.kama"
grep -qF 'on an isolate that runs fibers' "$tmp/together.err" || fail "two tests in one process were judged apart:" "$tmp/together.err"
if "$KAMA" check "$tmp/together.kama" >/dev/null 2>"$tmp/verb.err"; then fail "a check passed what a test run refuses"; fi
grep -qF 'on an isolate that runs fibers' "$tmp/verb.err" || fail "a check refused a test for another reason:" "$tmp/verb.err"
printf '@test fn void a() { }\nfn void my_kama_test_helper() { a(); }\n@test fn void b() { my_kama_test_helper(); }\n' > "$tmp/calls.kama"
run 2 calls "$tmp/calls.kama"
grep -qF '`a` is a `@test`, which only `kama test` calls' "$tmp/calls.err" || fail "a call of a test was let through by its caller's name:" "$tmp/calls.err"
printf 'import { std::collections::ConstView };\nstatic InlineArray<int32>#(3) table = [1, 2, 3];\n@testFixture fn ConstView<int32> all() { return table.view(); }\n@test(fixture: all) fn void a(ConstView<int32> v) { }\n' > "$tmp/viewed.kama"
run 2 viewed "$tmp/viewed.kama"
! grep -q 'kama_' "$tmp/viewed.err" || fail "an error names a function kama wrote:" "$tmp/viewed.err"

# One at a time answers what many at once do, and what a report counts is not a matter of when a test ended.
run 1 serial "$tmp/suite/kama.json" --jobs 1
results() { grep -a '^FAIL\|^skip\|^kama test' "$tmp/$1.out" | sed 's/ in [0-9.]* s$//'; }
[ "$(results ends)" = "$(results serial)" ] || fail "[--jobs 1] answered otherwise than the default:" "$tmp/serial.out"

# ---- 5: the options, the statuses and the machine's form ------------------------------------------
run 0 some "$tmp/suite/kama.json" --filter Is
said some 'kama test: 1 passed, 1 skipped in ' && said some ', 12 left out by --filter'
run 1 none "$tmp/suite/kama.json" --filter nothingIsNamedThis
grep -qF "no test's name holds" "$tmp/none.err" || fail "a filter that matches nothing was not said to:" "$tmp/none.err"
run 0 list "$tmp/suite/kama.json" --list
[ "$(wc -l < "$tmp/list.out" | tr -d ' ')" = 14 ] && said list 'suite::aPasses  ' || fail "[--list] does not name the 14 tests:" "$tmp/list.out"
run 1 json "$tmp/suite/kama.json" --json
run 0 listed "$tmp/suite/kama.json" --json --list
! command -v node >/dev/null 2>&1 || node - "$tmp/json.out" "$tmp/listed.out" <<'JS' || fail "[--json] is not what docs/packages.md says it is"
const fs = require("fs"), assert = require("assert");
const [run, list] = process.argv.slice(2).map((p) => JSON.parse(fs.readFileSync(p, "utf8")));
assert.deepStrictEqual([run.ok, run.passed, run.failed, run.skipped, run.results.length], [false, 4, 9, 1, 14]);
const of = (n) => run.results.find((r) => r.name === "suite::" + n);
assert.strictEqual(of("aPasses").status, "passed");
assert.strictEqual(of("lIsSkipped").why, "no device here");
assert.ok(of("bPanics").output.startsWith("said on the way\n") && of("bPanics").why.startsWith("it panicked: on purpose"));
assert.strictEqual(list.results.length, 14);
assert.ok(require("path").isAbsolute(of("aPasses").file) && of("aPasses").line === 18);
assert.deepStrictEqual(list.results.find((r) => r.name === "suite::eHangs").timeout, 1);
JS

# The program's own `main` is not what runs, its dev-dependency is there with no `--dev`, and words after `--` reach a test.
cp -R "$tmp/ungated" "$tmp/tool"
printf 'file @compileFor(KAMA_TEST);\nimport { helper::near, total, core::env::args };\n@test fn void isNear() { assert(cond: near(a: total(), b: 5), msg: ""); }\n@test fn void isTold() { foreach (string a in args()) { assert(cond: a == "two words", msg: ""); } assert(cond: args().count() == 1, msg: ""); }\n' > "$tmp/tool/src/main_test.kama"
run 0 tool "$tmp/tool/kama.json" -- "two words"
said tool 'kama test: 3 passed in '
run 0 released "$tmp/tool/kama.json" --release --filter i -- "two words"
said released 'kama test: 2 passed in '

# ...and what the project's `main` alone may reach is no error in a program that has not got it.
printf 'type resource Secret { int32 n; friend main[make]; ctor make() { this.n = 1; } }\nfn uint8 main() { Secret s = Secret.make(); return 0; }\n@test fn void besideIt() { }\n' > "$tmp/befriended.kama"
run 0 befriended "$tmp/befriended.kama"

# A loose file, one that does not build, one with no tests, and one that says too much.
printf '@test fn void holds() { }\n' > "$tmp/loose.kama"
run 0 loose "$tmp/loose.kama"
printf '@test fn void holds() { int32 n = "text"; }\n' > "$tmp/broken.kama"
run 2 broken "$tmp/broken.kama"
printf 'fn uint8 main() { return 0; }\n' > "$tmp/bare.kama"
run 1 bare "$tmp/bare.kama"
grep -qF 'has no tests' "$tmp/bare.err" || fail "a program with no tests was not said to have none:" "$tmp/bare.err"

# What a process each costs: a hundred tests that do nothing, as the run times them. Printed for CI's slowest start (Windows).
i=0; while [ $i -lt 100 ]; do echo "@test fn void nothing$i() { }"; i=$((i + 1)); done > "$tmp/hundred.kama"
run 0 hundred "$tmp/hundred.kama" --jobs 1
cost=$(sed -n 's/^kama test: 100 passed in \([0-9.]*\) s$/\1/p' "$tmp/hundred.out")
[ -n "$cost" ] || fail "a hundred empty tests did not all pass:" "$tmp/hundred.out"

# ---- 6: a project of tests is no program, and a workspace is every member's tests -------------------
for verb in build run; do
    if "$KAMA" $verb "$tmp/suite/kama.json" >/dev/null 2>"$tmp/verb.err"; then fail "[kama $verb] took a project of kind \"tests\""; fi
    grep -qF 'kama test' "$tmp/verb.err" || fail "[kama $verb] on a project of tests does not point at [kama test]:" "$tmp/verb.err"
done
if "$KAMA" publish "$tmp/suite/kama.json" --dry-run >/dev/null 2>"$tmp/verb.err"; then fail "[kama publish] took a project of kind \"tests\""; fi
grep -qF 'nothing can depend on it' "$tmp/verb.err" || fail "[kama publish] did not say why it refuses a project of tests:" "$tmp/verb.err"
pkg mained mained '"kind": "tests",'
printf 'fn uint8 main() { return 0; }\n' > "$tmp/mained/src/mained.kama"
run 2 mained "$tmp/mained/kama.json"
grep -qF 'has no `main`' "$tmp/mained.err" || fail "a \`main\` in a project of tests was not refused:" "$tmp/mained.err"

mkdir "$tmp/ws"
for m in one two three; do cp -R "$tmp/dep" "$tmp/ws/$m"; sed -i.bak "s/\"dep\"/\"$m\"/" "$tmp/ws/$m/kama.json"; rm -f "$tmp/ws/$m/kama.json.bak" "$tmp/ws/$m/src/dep_test.kama"; done
grep -v '^@test' "$tmp/dep/src/dep.kama" > "$tmp/ws/three/src/dep.kama"
sed -i.bak 's/"kind": "library"/"kind": "tests"/; s/"modules"/"dependencies": { "one": { "path": "..\/one" } }, "modules"/' "$tmp/ws/two/kama.json" && rm "$tmp/ws/two/kama.json.bak"
cp "$tmp/loose.kama" "$tmp/ws/two/src/dep.kama"
printf '{ "projects": { "one": { "optional": false }, "two": { "optional": false }, "three": { "optional": false } } }\n' > "$tmp/ws/kama_workspace.json"
"$KAMA" pkg install "$tmp/ws/two/kama.json" >/dev/null 2>"$tmp/install.err" || fail "could not install a member:" "$tmp/install.err"
run 0 ws "$tmp/ws/kama_workspace.json"
[ "$(grep -c '^kama test: 1 passed' "$tmp/ws.out")" = 2 ] && said ws 'every project of ' || fail "a workspace did not run two members' tests:" "$tmp/ws.out"
run 1 wsnone "$tmp/ws/kama_workspace.json" --filter nothingIsNamedThis
printf '@test fn void fails() { panic(msg: "in one"); }\n' >> "$tmp/ws/one/src/dep.kama"
run 1 wsfail "$tmp/ws/kama_workspace.json"
said wsfail 'one::fails (' && said wsfail 'kama test: failed in ' && [ "$(grep -c '^kama test: 1 passed' "$tmp/wsfail.out")" = 2 ] \
    || fail "a member's failed test stopped the others:" "$tmp/wsfail.out"
printf 'fn int32 wrong() { return "text"; }\n' >> "$tmp/ws/three/src/dep.kama"
run 2 wsbroken "$tmp/ws/kama_workspace.json"
said wsbroken 'one::fails ('
"$KAMA" build "$tmp/ws/kama_workspace.json" >/dev/null 2>&1 && fail "a workspace with a broken member built"
printf 'export { three };\nfn int32 three() { return 3; }\n' > "$tmp/ws/three/src/dep.kama"
"$KAMA" build "$tmp/ws/kama_workspace.json" >/dev/null 2>"$tmp/verb.err" || fail "a workspace build did not pass over its project of tests:" "$tmp/verb.err"

# Stopped halfway, it stops what it started and leaves nothing.
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *)
    rm "$tmp/suite/child.pid"
    sed -i.bak 's/timeout: 1)/timeout: 100)/' "$tmp/suite/src/ends.kama" && rm "$tmp/suite/src/ends.kama.bak"
    "$KAMA" test "$tmp/suite/kama.json" --filter eHangs >/dev/null 2>"$tmp/stop.err" & runner=$!
    tries=0
    until [ -s "$tmp/suite/child.pid" ]; do tries=$((tries + 1)); [ $tries -lt 300 ] || fail "eHangs never started" "$tmp/stop.err"; sleep 0.1; done
    kill -TERM $runner; rc=0; wait $runner || rc=$?
    [ "$rc" = 143 ] || fail "a run stopped by SIGTERM answered $rc, not 143:" "$tmp/stop.err"
    tries=0
    while left "$(cat "$tmp/suite/child.pid")" > "$tmp/left.out"; do tries=$((tries + 1)); [ $tries -lt 50 ] || fail "a stopped run left a process behind:" "$tmp/left.out"; sleep 0.1; done
    [ -z "$(ls -A "$TMPDIR")" ] || fail "a stopped run left files in the temporary folder: $(ls "$TMPDIR")" ;;
esac

echo "check-test-command: OK (KAMA_TEST reaches the project under test alone; every way a test ends is told apart and costs one test; a failed assert says its two sides; projects, loose files and workspaces; a build is the same without its tests; 100 processes one at a time in $cost s)"
