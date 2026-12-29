#!/bin/sh
# check-test-fixtures.sh — a test's fixture and its `unless:` (KR-747): what makes the value, who is handed it, and when it
# goes. The value's own life is read from a log the suite writes, since a test that passes shows no output.
#
#   1. a fixture's value is made for the test and gone when it ends, however the test takes it: by `ref`, by value, through an
#      `Owned`, as a contract, out of a `Result`;
#   2. `shared: true` is one value for every test that names it, whichever file it is in: in order, one process, dropped once,
#      after the last. A test that fails ends that, and the rest have a value made again;
#   3. a set-up that answers `Err`, panics or ends the program fails its tests and is tried once, and a panic as the value
#      drops fails the test that had it last;
#   4. `unless:` is asked before any value is made, a value no test is left to use is not made, and `--no-skip` makes a skip a
#      failure, but for a `skip:`, which says the same on every machine;
#   5. each test of a shared value has its own time limit, its own output and its own `panics:`;
#   6. a fixture beside the code it serves may be exported to the project's test files, and is in no build.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-test-fixtures: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-test-fixtures: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }

mkdir -p "$tmp/fix/src" "$tmp/fix/ffi"
printf '{ "name": "fix", "version": "0.1.0", "kind": "tests", "cflags": ["-Iffi"], "csources": ["ffi/note.c"], "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/fix/kama.json"
printf '#pragma once\n#include <stdint.h>\nvoid note_line(const char* what, int32_t n);\nvoid note_leave(int code);\nvoid note_wait(int32_t ms);\n' > "$tmp/fix/ffi/note.h"
cat > "$tmp/fix/ffi/note.c" <<'C'
#include "note.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif
void note_line(const char* what, int32_t n)
{
    FILE* f = fopen("log.txt", "ab");
    if (f) { fprintf(f, "%s %d\n", what, (int)n); fclose(f); }
}
void note_leave(int code) { exit(code); }
void note_wait(int32_t ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&t, 0);
#endif
}
C
cat > "$tmp/fix/src/make.kama" <<'KAMA'
import { std::memory::Owned, std::memory::Shared };
export { Dev, Shape, Bad, note, leave, wait, dev, num, tried, boxed, shape, common, commonShape, noAdapter, bursts, quits, brittle, brittleShared, unused, pair, slow, again, uneven, mild };
extern "note.h";
extern fn void note_line(UnsafePtr<const uint8> what, int32 n);
extern fn void note_leave(int32 code);
extern fn void note_wait(int32 ms);
unsafe fn void note(string what, int32 n) { note_line(what: what.cstr(), n: n); }
unsafe fn void leave(int32 code) { note_leave(code: code); }
unsafe fn void wait(int32 ms) { note_wait(ms: ms); }

type resource Dev {
    int32 uses;
    bool  breaks;
    public ctor make(bool breaks) { this.uses = 0; this.breaks = breaks; note(what: "made", n: 0); }
    ~Dev() { note(what: "dropped", n: this.uses); assert(cond: !this.breaks, msg: "the device would not close"); }
    public fn int32 use() { this.uses = this.uses + 1; note(what: "used", n: this.uses); return this.uses; }
    public const fn int32 count() { return this.uses; }
}
type contract Shape for resource { fn int32 use(); }
type resource Plot implements Shape {
    int32 uses;
    public ctor make() { this.uses = 0; note(what: "drawn", n: 0); }
    ~Plot() { note(what: "erased", n: this.uses); }
    public fn int32 use() { this.uses = this.uses + 1; return this.uses; }
}
type enum Bad implements Error { NoAdapter; public const fn string message() { return "no adapter"; } }

@testFixture fn Dev dev() { return Dev.make(breaks: false); }
@testFixture fn int32 num() { return 7; }
@testFixture fn Result<Dev, Bad> tried() { return Result::Ok(value: Dev.make(breaks: false)); }
@testFixture fn Result<Owned<Dev>, Bad> boxed() { return Result::Ok(value: new Dev.make(breaks: false)); }
@testFixture fn Owned<Shape> shape() { return new Plot.make(); }
@testFixture(shared: true) fn Result<Dev, Bad> common() { return Result::Ok(value: Dev.make(breaks: false)); }
@testFixture(shared: true) fn Shared<Shape> commonShape() { return new Plot.make(); }
@testFixture(shared: true) fn Result<Dev, Bad> noAdapter() { note(what: "tried", n: 0); return Result::Err(error: Bad::NoAdapter); }
@testFixture(shared: true) fn Dev bursts() { note(what: "tried", n: 0); panic(msg: "no driver"); }
@testFixture(shared: true) fn Dev quits() { note(what: "tried", n: 0); leave(code: 0); return Dev.make(breaks: false); }
@testFixture fn Dev brittle() { return Dev.make(breaks: true); }
@testFixture(shared: true) fn Dev brittleShared() { return Dev.make(breaks: true); }
@testFixture(shared: true) fn Dev pair() { return Dev.make(breaks: false); }
@testFixture(shared: true) fn Dev slow() { return Dev.make(breaks: false); }
@testFixture(shared: true) fn Dev again() { return Dev.make(breaks: false); }
@testFixture(shared: true) fn Dev uneven() { return Dev.make(breaks: false); }
@testFixture(shared: true) fn Dev mild() { return Dev.make(breaks: false); }
@testFixture(shared: true) fn Dev unused() { return Dev.make(breaks: false); }
KAMA
cat > "$tmp/fix/src/a.kama" <<'KAMA'
import { core::println, std::memory::Owned, Dev, Shape, Bad, note, leave, wait, dev, num, tried, boxed, shape, common, commonShape, noAdapter, bursts, quits, brittle, brittleShared, unused };

@test(fixture: dev)   fn void freshRef(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: dev)   fn void freshConst(const ref Dev d) { assert(cond: d.count() == 0, msg: ""); }
@test(fixture: dev)   fn void freshTaken(Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: dev)   fn Result<Unit, Bad> freshErr(ref Dev d) { return Result::Err(error: Bad::NoAdapter); }
@test(fixture: tried) fn Result<Unit, Bad> freshTried(ref Dev d) { assert(cond: d.use() == 1, msg: ""); return Result::Ok(value: Unit::Unit); }
@test(fixture: tried) fn Result<Unit, Bad> freshTriedTaken(Dev d) { assert(cond: d.use() == 1, msg: ""); return Result::Ok(value: Unit::Unit); }
@test(fixture: boxed) fn void freshBoxed(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: boxed) fn void freshBoxTaken(Owned<Dev> d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: shape) fn void freshShape(Shape s) { assert(cond: s.use() == 1, msg: ""); }
@test(fixture: shape) fn void freshShapeTaken(Owned<Shape> s) { assert(cond: s.use() == 1, msg: ""); }
@test(fixture: num)   fn void freshNumber(int32 n) { assert(cond: n == 7, msg: ""); }
@test(fixture: num)   fn void freshNumberRef(ref int32 n) { n = n + 1; assert(cond: n == 8, msg: ""); }

@test(fixture: common)  fn void together1(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: common)  fn void together2(ref Dev d) { assert(cond: d.use() == 2, msg: ""); }
@test(fixture: common)  fn void together3(const ref Dev d) { println(s: "said by 3"); assert(cond: d.count() == 9, msg: ""); }
@test(fixture: commonShape) fn void drawn1(Shape s) { assert(cond: s.use() == 1, msg: ""); }
@test(fixture: commonShape) fn void drawn2(Shape s) { assert(cond: s.use() == 2, msg: ""); }

@test(fixture: noAdapter) fn void failsSet1(ref Dev d) { note(what: "ran", n: 1); }
@test(fixture: noAdapter) fn void failsSet2(ref Dev d) { note(what: "ran", n: 2); }
@test(fixture: bursts)    fn void failsBurst1(ref Dev d) { note(what: "ran", n: 1); }
@test(fixture: bursts, panics: "no driver") fn void failsBurst2(ref Dev d) { note(what: "ran", n: 2); }
@test(fixture: quits)     fn void failsQuit(ref Dev d) { note(what: "ran", n: 1); }
@test(fixture: brittle)   fn void failsDrop(ref Dev d) { }
@test(fixture: brittle)   fn void failsDropTaken(Dev d) { }
@test(fixture: brittleShared) fn void failsDropLast1(ref Dev d) { }
@test(fixture: brittleShared) fn void failsDropLast2(ref Dev d) { }
KAMA
cat > "$tmp/fix/src/b.kama" <<'KAMA'
import { core::println, Dev, Bad, note, leave, wait, common, unused, pair, slow, again, uneven, mild };

@test(fixture: common)  fn void together4(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: common)  fn Result<Unit, Bad> together5(const ref Dev d) { println(s: "said by 5"); return Result::Err(error: Bad::NoAdapter); }
@test(fixture: common, panics: "on purpose") fn void together6(ref Dev d) { assert(cond: d.use() == 1, msg: ""); panic(msg: "on purpose"); }
@test(fixture: common)  fn void together7(ref Dev d) { assert(cond: d.use() == 1, msg: ""); leave(code: 0); }
@test(fixture: common)  fn void together8(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }

fn Optional<string> here() { note(what: "asked", n: 1); return Optional::None; }
fn Optional<string> noScreen() { note(what: "asked", n: 2); return Optional::Some(value: "there is no screen"); }
fn Optional<string> unsure() { panic(msg: "cannot tell"); }
@test(unless: here) fn void mayRun() { note(what: "ran", n: 1); }
@test(unless: noScreen) fn void mayNot() { note(what: "ran", n: 2); }
@test(unless: unsure) fn void mayAsk() { note(what: "ran", n: 3); }
@test(skip: "not written") fn void mayNever() { note(what: "ran", n: 4); }
@test(unless: noScreen, fixture: unused) fn void idle1(ref Dev d) { note(what: "ran", n: 5); }
@test(unless: noScreen, fixture: unused) fn void idle2(ref Dev d) { note(what: "ran", n: 6); }

@test(fixture: pair, unless: noScreen) fn void apart1(ref Dev d) { note(what: "ran", n: 7); }
@test(fixture: pair, unless: here) fn void apart2(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: pair) fn void apart3(ref Dev d) { assert(cond: d.use() == 2, msg: ""); }

@test(fixture: slow, timeout: 2) fn void slow1(ref Dev d) { println(s: "slow 1"); wait(ms: 1200); }
@test(fixture: slow, timeout: 2) fn void slow2(ref Dev d) { println(s: "slow 2"); wait(ms: 1200); }
@test(fixture: slow, timeout: 1) fn void slow3(ref Dev d) { println(s: "slow 3"); wait(ms: 60000); }
@test(fixture: slow) fn void slow4(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }

@test(fixture: again) fn void again1(ref Dev d) { panic(msg: "the first"); }
@test(fixture: again, unless: here) fn void again2(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: uneven, timeout: 50) fn void uneven1(ref Dev d) { }
@test(fixture: uneven, timeout: 1) fn void uneven2(ref Dev d) { wait(ms: 60000); }
@test(fixture: mild, panics: "closed twice") fn void mild1(ref Dev d) { }
@test(fixture: mild) fn void mild2(ref Dev d) { }
KAMA

export TMPDIR="$tmp/scratch"; mkdir "$TMPDIR"
run() {   # run <status> <out> <words...>: and what the values did, in $tmp/<out>.log
    want=$1; out=$2; shift 2; rc=0
    rm -f "$tmp/fix/log.txt"; : > "$tmp/fix/log.txt"
    "$KAMA" test "$tmp/fix/kama.json" "$@" > "$tmp/$out.out" 2> "$tmp/$out.err" || rc=$?
    [ "$rc" = "$want" ] || fail "[kama test $*] answered $rc, not $want:" "$tmp/$out.err" "$tmp/$out.out"
    tr '\n' ' ' < "$tmp/fix/log.txt" | tr -d '\r' > "$tmp/$out.log"
}
said() { grep -qF -- "$2" "$tmp/$1.out" || fail "the report of [$1] does not say: $2" "$tmp/$1.out"; }
lived() {   # lived <out> <what the log holds, on one line>
    [ "$(cat "$tmp/$1.log")" = "$2 " ] || fail "[$1]: the values lived otherwise than '$2':" "$tmp/$1.log" "$tmp/$1.out"
}

# ---- 1: a value each ------------------------------------------------------------------------------
run 1 fresh --filter fresh --jobs 1
said fresh 'kama test: 11 passed, 1 failed in ' && said fresh ': it returned an `Err`: no adapter'
one='made 0 used 1 dropped 1'
lived fresh "$one made 0 dropped 0 $one made 0 dropped 0 $one $one $one $one drawn 0 erased 1 drawn 0 erased 1"

# ---- 2: one value ---------------------------------------------------------------------------------
run 1 together --filter together --jobs 1
said together 'kama test: 5 passed, 3 failed in '
said together 'src/a.kama:18): assertion failed: d.count() == 9' && said together 'said by 3'
said together 'src/b.kama:4): it returned an `Err`: no adapter' && said together 'said by 5'
said together 'src/b.kama:6): the program ended with status 0 before the test did'
# 1 to 3 have a value, which the panic in 3 leaves as it was; 4 and 5 the next, which an `Err` drops; 6, 7 and 8 one each.
lived together 'made 0 used 1 used 2 made 0 used 1 dropped 1 made 0 used 1 made 0 used 1 made 0 used 1 dropped 1'
run 0 drawn --filter drawn
lived drawn 'drawn 0 erased 2'

# ---- 3: a value that is not made, or does not go --------------------------------------------------
run 1 set --filter failsSet
[ "$(grep -c 'its fixture `noAdapter` was not made: it returned an `Err`: no adapter' "$tmp/set.out")" = 2 ] || fail "a set-up's \`Err\` did not fail both of its tests:" "$tmp/set.out"
lived set 'tried 0'
run 1 burst --filter failsBurst
[ "$(grep -c 'its fixture `bursts` was not made: it panicked: no driver' "$tmp/burst.out")" = 2 ] || fail "a set-up's panic did not fail both of its tests:" "$tmp/burst.out"
lived burst 'tried 0'
run 1 quit --filter failsQuit
said quit 'its fixture `quits` was not made: the program ended with status 0'
run 1 drop --filter failsDrop --jobs 1
said drop 'kama test: 1 passed, 3 failed in '
said drop 'src/a.kama:27): what its fixture `brittle` made did not drop: assertion failed: !this.breaks'
said drop 'src/a.kama:28): assertion failed: !this.breaks'
said drop 'src/a.kama:30): what its fixture `brittleShared` made did not drop: assertion failed: !this.breaks'

# ---- 4: a test that cannot run here ---------------------------------------------------------------
run 1 may --filter may --jobs 1
said may 'kama test: 1 passed, 1 failed, 2 skipped in '
said may '): there is no screen' && said may '): not written'
said may 'its `unless:` function `unsure` did not answer: it panicked: cannot tell'
lived may 'asked 1 ran 1 asked 2'
run 0 idle --filter idle
said idle 'kama test: 0 passed, 2 skipped in '
lived idle 'asked 2 asked 2'
run 0 apart --filter apart
said apart 'kama test: 2 passed, 1 skipped in '
lived apart 'asked 2 asked 1 made 0 used 1 used 2 dropped 2'
# ...and asked once, though the first test's panic leaves the second for another process.
run 1 again --filter again --jobs 1
said again 'kama test: 1 passed, 1 failed in '
lived again 'asked 1 made 0 made 0 used 1 dropped 1'
run 1 strict --filter apart --no-skip
said strict '`noScreen` skips it, and `--no-skip` was given: there is no screen' && said strict 'kama test: 2 passed, 1 failed in '
run 0 written --filter mayNever --no-skip
said written '): not written'

# ---- 5: a limit and an output for each ------------------------------------------------------------
run 1 slow --filter slow
said slow 'kama test: 3 passed, 1 failed in ' && said slow 'src/b.kama:25): stopped after 1 second' && said slow '    slow 3'
! grep -q 'slow 2' "$tmp/slow.out" || fail "a test's report holds what the one before it printed:" "$tmp/slow.out"
run 1 uneven --filter uneven
said uneven 'src/b.kama:31): stopped after 1 second'
took=$(sed -n 's/^kama test: 1 passed, 1 failed in \([0-9]*\)\..* s, .*/\1/p' "$tmp/uneven.out")
[ -n "$took" ] && [ "$took" -lt 20 ] || fail "a test was given the time limit of the one before it:" "$tmp/uneven.out"
run 1 mild --filter mild
said mild 'src/b.kama:32): it ended with no panic, and `panics:` says one with "closed twice"' && said mild 'kama test: 1 passed, 1 failed in '

# All of it at once answers the same.
run 1 all
said all 'kama test: 28 passed, 17 failed, 5 skipped in '

# ---- 6: a fixture that a file a build reads exports -----------------------------------------------
mkdir -p "$tmp/app/src"
printf '{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/app/kama.json"
printf 'export { twice, seven };\nfn int32 twice(int32 n) { return n + n; }\n@testFixture fn int32 seven() { return 7; }\nfn uint8 main() { return 0; }\n' > "$tmp/app/src/main.kama"
printf 'file @compileFor(KAMA_TEST);\nimport { twice, seven };\n@test(fixture: seven) fn void doubles(int32 n) { assert(cond: twice(n: n) == 14, msg: ""); }\n' > "$tmp/app/src/main_test.kama"
for verb in check "build -o $tmp/app/app"; do
    "$KAMA" $verb "$tmp/app/kama.json" >/dev/null 2>"$tmp/verb.err" || fail "[kama $verb] refused a project whose test file imports a fixture:" "$tmp/verb.err"
done
"$KAMA" test "$tmp/app/kama.json" > "$tmp/app.out" 2>&1 || fail "a test could not use a fixture another file exports:" "$tmp/app.out"
said app 'kama test: 1 passed in '
[ -z "$(ls -A "$TMPDIR")" ] || fail "the run left files in the temporary folder: $(ls "$TMPDIR")"

echo "check-test-fixtures: OK (a value each, or one for the tests that share it, dropped when the last is over; a set-up or a drop that fails; unless: and --no-skip; a limit, an output and a \`panics:\` for each test)"
