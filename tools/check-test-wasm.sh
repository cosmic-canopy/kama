#!/bin/sh
# check-test-wasm.sh — `kama test --target WASM` runs each test in a browser page of its own (KR-747).
#
#   1. a test ends on a page as it does in a process, and the report says so: it returns, panics, returns an `Err`, ends the
#      program, traps, throws from JS, leaves its page, runs past its limit, or panics on a worker;
#   2. a page has statics of its own; tests that share a value share a page, and one that fails costs the others nothing;
#   3. the words after `--`, `unless:`, a release build (Closure renames what is not quoted), and `--json`;
#   4. a run that is stopped, and one whose browser cannot run a page, end by name, and no run leaves a file or a browser.
#
# `check-wasm-run.sh` holds the page itself, which `kama run` opens the same way. This runs Firefox as well as the browser
# kama picks, wherever Firefox is on PATH, and on a Mac `./dev` runs it on the Mac's own browsers too.
#
# check-legs: wasm
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
command -v "${EMCC:-emcc}" >/dev/null 2>&1 || { echo "check-test-wasm: FAIL — no emcc: this guard belongs to the wasm leg" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-test-wasm: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }
mkdir -p "$tmp/runs" "$tmp/web/src"
TMPDIR=$(kama_native_path "$tmp/runs"); export TMPDIR

cat > "$tmp/web/kama.json" <<'J'
{ "name": "web", "version": "0.1.0", "kind": "library", "cincludes": ["src"], "modules": { ".": { "visibility": "public" } } }
J
cat > "$tmp/web/src/js.h" <<'C'
#pragma once
#include <emscripten.h>
static inline void run_js(const char* s) { emscripten_run_script(s); }
static inline void trap_now(void) { __builtin_trap(); }
C
cat > "$tmp/web/src/web.kama" <<'KAMA'
import { core::println, core::env::args, std::app::quit };
extern "js.h";
extern fn void run_js(UnsafePtr<const cchar> s);
extern fn void trap_now();
unsafe fn void js(string s) { run_js(s: s.cstr()); }
unsafe fn void trap() { trap_now(); }

type enum Bad implements Error { NoAdapter; public const fn string message() { return "no adapter"; } }
type resource Dev {
    int32 uses;
    public ctor make() { this.uses = 0; }
    public fn int32 use() { this.uses = this.uses + 1; return this.uses; }
}
@testFixture(shared: true) fn Dev dev() { return Dev.make(); }
@test(fixture: dev) fn void share1(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: dev) fn void share2(ref Dev d) { println(s: "said by é 2"); assert(cond: d.use() == 9, msg: ""); }
@test(fixture: dev) fn void share3(ref Dev d) { assert(cond: d.use() == 1, msg: ""); }
@test(fixture: dev) fn void share4(ref Dev d) { assert(cond: d.use() == 2, msg: ""); }

static int32 n = 0;
@test fn void own1() { n = n + 1; assert(cond: n == 1, msg: ""); }
@test fn void own2() { n = n + 1; assert(cond: n == 1, msg: ""); }

@test(panics: "on purpose") fn void panics() { panic(msg: "on purpose"); }
@test fn Result<Unit, Bad> errs() { return Result::Err(error: Bad::NoAdapter); }
@test fn void quits() { println(s: "leaving"); quit(code: 0); }
@test fn void traps() { trap(); }
@test fn void throws() { js(s: "throw new Error('from js')"); }
@test fn void navigates() { js(s: "location.href = 'about:blank'; throw 'unwind'"); }
@test(timeout: 2) fn void hangs() { while (true) { } }
@test fn void after() { }

fn Optional<string> noScreen() { return Optional::Some(value: "there is no screen"); }
@test(unless: noScreen) fn void draws() { panic(msg: "it ran"); }
@test fn void words() {
    int32 k = 0;
    foreach (string s in args()) { k = k + 1; assert(cond: k == 1 ? s == "a" : s == "b c&d", msg: ""); }
    assert(cond: k == 2, msg: "");
}
KAMA
# A program with a thread form runs its `main` on a worker, so its reports come from there and from the isolate's.
cat > "$tmp/work.kama" <<'KAMA'
import { core::println, std::concurrent::Isolate };
fn void burst(int32 code) { panic(msg: "in an isolate"); }
fn void calm(int32 code) { println(s: "calm ${code}"); }
@test fn void bursts() { Isolate a = spawn burst(code: 1); }
@test fn void isCalm() { scope { spawn calm(code: 1); } }
@test fn void fails() { scope { spawn calm(code: 2); } assert(cond: 1 + 1 == 3, msg: ""); }
@test(timeout: 2) fn void spins() { while (true) { } }
@test fn void after() { }
KAMA

# run <status> <out> <file> <words...>
run() {
    want=$1; out=$2; what=$3; shift 3; rc=0
    "$KAMA" test "$tmp/$what" --target WASM "$@" >"$tmp/$out.out" 2>"$tmp/$out.err" || rc=$?
    [ "$rc" = "$want" ] || fail "[kama test $what --target WASM $*] answered $rc, not $want:" "$tmp/$out.err" "$tmp/$out.out"
    [ -z "$(ls -A "$tmp/runs")" ] || fail "[kama test $what --target WASM $*] left $(ls -A "$tmp/runs")" "$tmp/$out.err"
}
said() { grep -qF -- "$2" "$tmp/$1.out" || fail "the report of [$1] does not say: $2" "$tmp/$1.out" "$tmp/$1.err"; }
all() {   # all <out> <options...>
    o=$1; shift
    run 1 "$o" web/kama.json "$@" -- a "b c&d"
    said "$o" 'src/web.kama:16): assertion failed: d.use() == 9' && said "$o" 'said by é 2' && said "$o" 'd.use() = 2'
    said "$o" 'src/web.kama:25): it returned an `Err`: no adapter'
    said "$o" 'src/web.kama:26): the program ended with status 0 before the test did' && said "$o" '    leaving'
    said "$o" 'src/web.kama:27): it was ended by an error that nothing caught'
    said "$o" 'src/web.kama:28): it was ended by an error that nothing caught' && said "$o" 'from js'
    said "$o" 'src/web.kama:29): it was ended by its page going away'
    said "$o" 'src/web.kama:30): stopped after 2 seconds'
    said "$o" 'src/web.kama:34): there is no screen'
    said "$o" 'kama test: 8 passed, 7 failed, 1 skipped in '
    run 1 "$o" work.kama "$@"
    said "$o" 'work.kama:4): it panicked: in an isolate'
    said "$o" 'work.kama:6): assertion failed: 1 + 1 == 3' && said "$o" 'calm 2'
    said "$o" 'work.kama:7): stopped after 2 seconds'
    said "$o" 'kama test: 2 passed, 3 failed in '
}
all pick
all release --release
for b in firefox; do
    command -v "$b" >/dev/null 2>&1 || continue
    ( KAMA_BROWSER=$b; export KAMA_BROWSER; all "$b" )
done

run 0 json web/kama.json --filter own --json
grep -qF '"ok":true' "$tmp/json.out" && grep -qF '"passed":2' "$tmp/json.out" || fail "--json said otherwise:" "$tmp/json.out"

# ---- a run that ends early ------------------------------------------------------------------------
rc=0; "$KAMA" test "$tmp/web/kama.json" --target WASM --headless >"$tmp/h.out" 2>&1 || rc=$?
[ "$rc" = 2 ] && grep -qF 'opens no window' "$tmp/h.out" || fail "--headless was not refused by name ($rc):" "$tmp/h.out"
rc=0; KAMA_BROWSER=false "$KAMA" test "$tmp/web/kama.json" --target WASM --filter own >"$tmp/b.out" 2>&1 || rc=$?
[ "$rc" = 2 ] && grep -qF 'ended before it asked for the page' "$tmp/b.out" || fail "a browser that cannot run a page answered $rc:" "$tmp/b.out"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *)
    "$KAMA" test "$tmp/web/kama.json" --target WASM --filter hangs --timeout 200 >"$tmp/s.out" 2>&1 & p=$!
    # Stopped once its page is up, which its first report shows.
    i=0; until ls "$tmp"/runs/*/1.say >/dev/null 2>&1; do i=$((i + 1)); [ "$i" -lt 600 ] || break; sleep 0.1; done
    kill -TERM "$p"; rc=0; wait "$p" || rc=$?
    [ "$rc" = 143 ] && grep -qF 'kama test: stopped, with 0 of 1 tests done' "$tmp/s.out" || fail "a run that was stopped answered $rc:" "$tmp/s.out"
    i=0; while ps -eo args | grep -F "$(basename "$tmp")" | grep -qv grep; do i=$((i + 1)); [ "$i" -lt 50 ] || fail "a run that was stopped left a browser running"; sleep 0.1; done ;;
esac
[ -z "$(ls -A "$tmp/runs")" ] || fail "a run that ended early left $(ls -A "$tmp/runs")"

echo "check-test-wasm: OK (each way a test ends is told apart on a page, on a worker and in a release build; a page a test, or one for those that share a value; a browser that cannot run, and a run that is stopped, leave nothing)"
