#!/bin/sh
# check-debug-optimize.sh — `"debug": { "optimize": [...] }` compiles the named packages at the release level in a
# debug build, and changes nothing else (KR-128).
#
# A debug build compiles at -O0, and a dependency's `cflags` reach the whole program, so before 0.9.564 nothing
# could optimize one package alone: a DSP ran ~95x slower in debug. This builds a project whose manifest names its
# dependency `voice`, through a --cc shim that records every invocation and then runs the real compiler. It checks
# that `voice`'s unit compiles at -O3 while the program's own stays at -O0; that no unit gets -DNDEBUG; that an
# overflow inside the optimized package still TRAPS, since kama's checks are emitted C, not -O; and that an entry
# naming nothing is refused. Then that `*` lifts every unit, std's included, and still traps; that `--debug-optimize`
# gives the same list on the command line, a loose file's build included; and that it is refused in a release build,
# as a level written in `--cc` or `--cxx` is.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-debug-optimize: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-debug-optimize: FAIL — $1" >&2; exit 1; }

mkdir -p "$tmp/voice/src" "$tmp/app/src"
cat > "$tmp/voice/kama.json" <<'JSON'
{ "name": "voice", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$tmp/voice/src/voice.kama" <<'K'
export { mix, wrap };
fn int64 mix(int64 n) { int64 s = 0i64; int64 i = 0i64; while (i < n) { s = s + i * 3i64; i = i + 1i64; } return s; }
fn int32 wrap(int32 x) { return x + 2147483647; }
K
cat > "$tmp/app/kama.json" <<'JSON'
{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "voice": { "path": "../voice" } },
  "debug": { "optimize": ["voice"] } }
JSON
printf 'import { voice::mix, voice::wrap };\nfn uint8 main() { if (mix(n: 10i64) != 135i64) { return 1; } return cast<uint8>(wrap(x: 1)); }\n' \
    > "$tmp/app/src/main.kama"

# The shim answers the driver's `-v` family question the way the real compiler does, records a compile, and runs it.
cat > "$tmp/spy" <<'SH'
#!/bin/sh
case " $* " in *" -v "*) exec ${REALCC:-cc} "$@" ;; esac
echo "$*" >> "$SPYLOG"
exec ${REALCC:-cc} "$@"
SH
chmod +x "$tmp/spy"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) SPY="sh $(kama_native_path "$tmp")/spy" ;;
    *)                    SPY="$tmp/spy" ;;
esac
SPYLOG="$(kama_native_path "$tmp")/spy.log"; export SPYLOG

"$KAMA" pkg install "$tmp/app/kama.json" >"$tmp/i.log" 2>&1 || { cat "$tmp/i.log" >&2; fail "the project did not install"; }
"$KAMA" build "$tmp/app/kama.json" -o "$tmp/out/app" --cc "$SPY" >"$tmp/b.log" 2>&1 \
    || { sed 's/^/  /' "$tmp/b.log" >&2; fail "the debug build failed"; }
grep -q 'voice__voice\.c' "$tmp/spy.log" || fail "no compile of the \`voice\` unit was recorded"
grep 'voice__voice\.c' "$tmp/spy.log" | grep -q -- '-O3' || fail "\`voice\`, named by debug.optimize, was not compiled at -O3"
grep 'voice__voice\.c' "$tmp/spy.log" | grep -q -- ' -g ' || fail "the optimized unit lost -g"
grep 'app__main\.c' "$tmp/spy.log" | grep -q -- '-O0' || fail "the program's own unit was not left at -O0"
grep -q -- '-DNDEBUG' "$tmp/spy.log" && fail "a debug build passed -DNDEBUG — kama's checks would go"
# Under a shell that cannot exec it away (the trailing `:`), so the "Abort trap" job notice is that shell's.
rc=0; sh -c '"$1" >/dev/null 2>"$2"; echo $? > "$3"' _ "$tmp/out/app" "$tmp/run.err" "$tmp/rc" 2>/dev/null; rc=$(cat "$tmp/rc")
[ "$rc" != 0 ] && grep -q 'overflow' "$tmp/run.err" \
    || fail "an overflow inside the optimized package did not trap (rc $rc) — kama's own checks must stay"

# setkey LIST: the manifest's `debug.optimize` becomes LIST (a JSON array's insides).
setkey() { sed "s/\"optimize\": \[[^]]*\]/\"optimize\": [$1]/" "$tmp/app/kama.json" > "$tmp/app/k2" && mv "$tmp/app/k2" "$tmp/app/kama.json"; }
# allAt LEVEL NAME: every recorded compile of a `.c` kama emitted ran at LEVEL, with -g.
allAt() {
    grep -E '\.c"? ' "$tmp/spy.log" | grep -- ' -c ' > "$tmp/c.log" || fail "$2: no compile was recorded"
    grep -v -- " $1 " "$tmp/c.log" | grep -q . && { sed 's/^/  /' "$tmp/c.log" >&2; fail "$2: a unit was not compiled at $1"; }
    grep -v -- ' -g ' "$tmp/c.log" | grep -q . && fail "$2: a unit lost -g"
    return 0
}

# `*` is every unit, the program's own and std's included: the whole program at the release level, its checks kept.
setkey '"*"'; : > "$tmp/spy.log"
"$KAMA" build "$tmp/app/kama.json" -o "$tmp/out3/app" --cc "$SPY" >"$tmp/b.log" 2>&1 \
    || { sed 's/^/  /' "$tmp/b.log" >&2; fail "the debug build at \`*\` failed"; }
allAt -O3 "debug.optimize [\"*\"]"
rc=0; sh -c '"$1" >/dev/null 2>"$2"; echo $? > "$3"' _ "$tmp/out3/app" "$tmp/run.err" "$tmp/rc" 2>/dev/null; rc=$(cat "$tmp/rc")
[ "$rc" != 0 ] && grep -q 'overflow' "$tmp/run.err" || fail "an overflow in a build at \`*\` did not trap (rc $rc)"

# `--debug-optimize` is the key's list on the command line, for a build with no manifest as well.
setkey ''; : > "$tmp/spy.log"
"$KAMA" build "$tmp/app/kama.json" -o "$tmp/out4/app" --cc "$SPY" --debug-optimize voice >"$tmp/b.log" 2>&1 \
    || { sed 's/^/  /' "$tmp/b.log" >&2; fail "the debug build at --debug-optimize voice failed"; }
grep 'voice__voice\.c' "$tmp/spy.log" | grep -q -- ' -O3 ' || fail "\`voice\`, named by --debug-optimize, was not compiled at -O3"
grep 'app__main\.c' "$tmp/spy.log" | grep -q -- ' -O0 ' || fail "--debug-optimize voice lifted the program's own unit too"
setkey '"voice"'; : > "$tmp/spy.log"   # the flag's entries join the key's
"$KAMA" build "$tmp/app/kama.json" -o "$tmp/out4b/app" --cc "$SPY" --debug-optimize app >"$tmp/b.log" 2>&1 \
    || { sed 's/^/  /' "$tmp/b.log" >&2; fail "the debug build at the key's voice and --debug-optimize app failed"; }
grep 'voice__voice\.c' "$tmp/spy.log" | grep -q -- ' -O3 ' || fail "the key's \`voice\` was dropped beside --debug-optimize"
grep 'app__main\.c' "$tmp/spy.log" | grep -q -- ' -O3 ' || fail "--debug-optimize app did not lift the program's own unit"
setkey ''
printf 'fn int32 bump(int32 x) { return x + 1; }\nfn uint8 main() { return cast<uint8>(bump(x: -1)); }\n' > "$tmp/m.kama"
: > "$tmp/spy.log"
"$KAMA" build "$tmp/m.kama" -o "$tmp/out5/m" --cc "$SPY" --debug-optimize '*' >"$tmp/b.log" 2>&1 \
    || { sed 's/^/  /' "$tmp/b.log" >&2; fail "a loose file at --debug-optimize '*' failed"; }
allAt -O3 "a loose file at --debug-optimize '*'"

# refused NAME TEXT ARGS...: the build is refused, and says TEXT.
refused() {
    name=$1; text=$2; shift 2
    if "$KAMA" build "$@" >"$tmp/e.log" 2>&1; then fail "$name was accepted"; fi
    grep -qF -- "$text" "$tmp/e.log" || { sed 's/^/  /' "$tmp/e.log" >&2; fail "$name: the refusal does not say \"$text\""; }
}
refused "--debug-optimize naming nothing" "\`--debug-optimize\` names \`voic\`, which is no package or module" \
    "$tmp/app/kama.json" -o "$tmp/out6/app" --debug-optimize voic
refused "--debug-optimize in a release build" "a release build already compiles every unit" \
    "$tmp/m.kama" -o "$tmp/out6/m" --release --debug-optimize '*'
# A level in a compiler command was overridden by kama's own, which comes after it, until 0.9.1339 (KR-722).
refused "a level in --cc" "\`--cc\` word \`-O1\` sets the optimization level" "$tmp/m.kama" -o "$tmp/out6/m" --cc "$SPY -O1"
refused "a level in --cxx" "\`--cxx\` word \`-O2\` sets the optimization level" "$tmp/m.kama" -o "$tmp/out6/m" --cxx "c++ -O2"

setkey '"voic"'
refused "an entry naming nothing" "names \`voic\`, which is no package or module" "$tmp/app/kama.json" -o "$tmp/out/app2"
echo "check-debug-optimize: PASS (a named package compiles at -O3 with -g in a debug build, the rest at -O0, no -DNDEBUG, an overflow still traps; \`*\` lifts every unit; --debug-optimize says the same on the command line; an unknown entry, the flag in a release build, and a level in --cc or --cxx are refused)"
