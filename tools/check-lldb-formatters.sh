#!/bin/sh
# check-lldb-formatters.sh — kama values inspect as kama values in a debugger.
#
# `include/kama_lldb.py` teaches LLDB the mapping back from the C lowering: a `string` is a pointer and
# two sizes, an `Optional` is a tag plus a union, a container is a pointer and a count, and every field
# the user declared carries the `k_` register. This drives a real debugger over a real binary and reads
# what it prints, because there is no cheaper way to know: the file is Python that LLDB loads and calls,
# so nothing about it is checked by compiling anything, and a typo in a provider degrades to "no
# formatter applied" rather than to an error.
#
# It is written against what was MEASURED, not what the SB API was assumed to do. Two findings are baked
# into the expectations here and into the module:
#   * a category defined `--language c` registers, reports enabled, and never applies — the providers
#     only took effect once the category was left unscoped;
#   * a summary REPLACES a value's children unless it is added with `-e`, so `len=2` with no elements
#     under it was strictly worse than the raw struct it replaced.
#
# ⚠️ Skips where there is no debugger that runs Python, and says so, as a guard that cannot run must rather than
# pass silently. msys2's lldb (23.1.3) is built without it: it sets breakpoints, and `command script import` answers
# "This script interpreter does not support importing modules", so the formatters cannot load there at all. CI's
# Linux and macOS legs never skip: Linux installs Ubuntu's `lldb` and `python3-lldb` for this guard, and both run it
# on every push, so a regression no longer waits for the scarce macOS runner.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-lldb-formatters: $KAMA not built" >&2; exit 1; fi

if ! command -v lldb >/dev/null 2>&1; then
    # CI's Linux leg installs lldb for this guard (ci.yml), so there a missing one is a broken install,
    # and skipping would turn the guard off on every push without a word.
    if [ -n "${GITHUB_ACTIONS:-}" ] && [ "$(uname -s)" = Linux ]; then
        echo "check-lldb-formatters: FAIL — CI's Linux leg has no lldb, which its install step puts there" >&2
        exit 1
    fi
    echo "check-lldb-formatters: SKIP (no lldb on this host)"
    exit 0
fi
# Only an lldb that SAYS so is skipped; any other runs the guard, so a misjudged one fails here rather than skipping.
if lldb -b -o 'script print(6*7)' 2>&1 | grep -qF 'built without scripting language support'; then
    echo "check-lldb-formatters: SKIP (this host's lldb was built without Python, which the formatters are written in)"
    exit 0
fi

# ⚠️ On a Mac whose developer mode is off (`DevToolsSecurity -status`, the default), a debugger may control a
# process only once an administrator's password authorizes it. Unanswered, the dialog held this guard 2,158 s and
# then failed the launch, so off CI the guard skips in a moment instead. CI never skips: GitHub's macOS runner has
# always let the debugger run, so a runner that stopped would fail the guard below rather than turn it off. Do not
# read `system.privilege.taskport` for this: the runner's says `authenticate-user` too, and its debugger runs.
if [ "$(uname -s)" = Darwin ] && [ -z "${GITHUB_ACTIONS:-}" ] \
        && DevToolsSecurity -status 2>/dev/null | grep -q disabled; then
    echo "check-lldb-formatters: SKIP (the debugger needs an administrator's password on this Mac; \`DevToolsSecurity -enable\` lets it run unattended)"
    exit 0
fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

fail() { echo "check-lldb-formatters: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }

# The compiler is the one that knows where its own formatters are (exe-relative, beside the runtime
# headers), and asking it here is also what asserts that surface exists and answers.
init=$("$KAMA" demangle --lldb-init 2>"$tmp/e") \
    || fail "\`kama demangle --lldb-init\` failed" "$tmp/e"
case "$init" in
    'command script import "'*'/kama_lldb.py"') ;;
    *) fail "--lldb-init printed something unexpected: $init" ;;
esac
py=$("$KAMA" demangle --lldb-init-path)
[ -f "$py" ] || fail "--lldb-init-path named $py, which does not exist"

cat > "$tmp/probe.kama" <<'KAMA'
import { std::collections::DynamicArray, std::collections::Map, std::memory::Shared, std::memory::Weak };

type value Point { public int32 x; public int32 y;
                   public ctor make(int32 x, int32 y) { this.x = x; this.y = y; return this; } }
type resource Leaf { int32 v; public ctor make(int32 v) { this.v = v; } ~Leaf(){}
                     public fn int32 get() { return this.v; } }

fnptr int32 Op(int32 x);
fn int32 bump(int32 x) { return x + 1; }

fn int32 probe(int32 near)
{
    string s = "hello";
    Optional<string> some = Optional::Some(value: "inside");
    Optional<string> none = Optional::None;
    Optional<Op> op = Optional::Some(value: bump);
    Optional<Op> noOp = Optional::None;
    Point pt = Point.make(x: 3, y: 4);
    DynamicArray<string> xs = DynamicArray.empty();
    xs.add(item: "ab"); xs.add(item: "cde");
    Map<string, int32> m = Map.empty();
    m.put(key: "kk", value: 5);
    Shared<Leaf> sh = new Leaf.make(v: 9);
    Shared<Leaf> sh2 = sh;
    Weak<Leaf> w = sh.downgrade();
    return near + pt.x + cast<int32>(xs.length()) + cast<int32>(m.length()) + sh2.get();
}
fn uint8 main() { return cast<uint8>(probe(near: 1)); }
KAMA
BPLINE=27   # the `return` — every local above it is live by then

"$KAMA" build "$tmp/probe.kama" -o "$tmp/probe" > "$tmp/b" 2>&1 || fail "the probe did not build" "$tmp/b"

DEBUGINFOD_URLS= lldb -b -o "$init" \
     -o "br set -f probe.kama -l $BPLINE" \
     -o run -o 'frame variable' -o 'bt' "$tmp/probe" > "$tmp/out" 2>&1 || true

grep -q 'kama: value formatters loaded' "$tmp/out" \
    || fail "the formatter module did not load" "$tmp/out"
# Without this the run stopped somewhere else (or not at all) and every assertion below would be
# vacuous — a `frame variable` at the wrong stop prints uninitialized locals that match nothing. The stop
# itself is what is checked: `br set` already prints `probe.kama:22`, so a run that never stopped matched
# that, and its failure surfaced one assertion later under the wrong name. The one breakpoint is the line's.
grep -q 'stop reason = breakpoint 1\.' "$tmp/out" \
    || fail "never stopped at probe.kama:$BPLINE, so the rest proves nothing" "$tmp/out"

# `want <description> <fixed string>` — the rendering, as a reader sees it.
want() {
    grep -qF -- "$2" "$tmp/out" || fail "$1 — expected to find: $2" "$tmp/out"
    echo "  ok: $1"
}

want 'a string reads as its text'            'k_s = "hello"'
want 'a present Optional reads as Some(...)' 'k_some = Some("inside")'
want 'an absent Optional reads as None'      'k_none = None'
want 'an Optional callback names its function' 'k_op = Some('
grep -q 'k_op = Some(.*bump)' "$tmp/out" || fail 'an Optional callback does not name its function' "$tmp/out"
want 'an absent callback reads as None'      'k_noOp = None'
want "a user type's fields lose the k_"      'k_pt = (x = 3, y = 4)'
want 'a container reads as its length'       'k_xs = len=2'
want '...and expands to its elements'        '[0] = "ab"'
want '...in order'                           '[1] = "cde"'
want 'a Map is keyed by its key, not a slot' '["kk"] = 5'
want 'a Shared reports its refcounts'        'k_sh = strong=2 weak=1'
want 'a Shared expands to its pointee'       '* = (v = 9)'

# The NEGATIVE half, and the part most likely to rot: a provider that silently stops applying leaves the
# raw C behind, and every `want` above would still pass if the formatter merely ADDED to it. These name
# the lowering that must no longer be visible.
for raw in 'kama_data = ' 'kama_len = ' 'kama_tag = ' 'k_x = 3' 'k_data = 0x'; do
    ! grep -qF -- "$raw" "$tmp/out" \
        || fail "the C lowering is still showing: \`$raw\` — a provider stopped applying" "$tmp/out"
done
echo "  ok: none of the C lowering is visible"

# --- FRAME NAMES, which are LLDB's half of the name problem ---------------------------------------
# `frame-format` takes a `${script.frame:…}` hook, so the CALL STACK is fixable without an editor: a
# plain `lldb`, a terminal `bt` and every editor that is not VS Code get readable frames from this. It
# is lexical — it cannot render `Pair<int32>` — and an editor running the name layer upgrades it; this
# is the floor, not the ceiling.
want 'a frame reads as the kama function'   'probe(near=1)'
want '...and the entry point is `main`'     '`main()'
# ⚠️ The hook replaces ${function.name-with-args} for EVERY frame in the process, not just kama's, so
# a frame belonging to anything else must come through untouched: its name, its arguments, its
# `+ offset`. "Untouched" is measured against the same stop with no formatters loaded, frame by frame,
# because which foreign frames a stack holds is the host's business (dyld's `start` on macOS; glibc's
# `__libc_start_call_main`, with its arguments when libc6-dbg is installed, on Linux). A frame the hook
# rewrote must be one of kama's registers; every other frame must read exactly as plain lldb reads it.
# Pointers are masked: the two runs need not lay out their stacks alike. `DEBUGINFOD_URLS` is cleared for
# both runs, so neither fetches a library's debug info over the network.
DEBUGINFOD_URLS= lldb -b -o "br set -f probe.kama -l $BPLINE" -o run -o 'bt' "$tmp/probe" > "$tmp/plain" 2>&1 || true
grep -q 'stop reason = breakpoint 1\.' "$tmp/plain" \
    || fail "the run with no formatters never stopped at probe.kama:$BPLINE, so the frames have nothing to be compared with" "$tmp/plain"
frames() { sed -n 's/^[ *]*frame #[0-9][0-9]*: //p' "$1" | sed 's/0x[0-9a-f]*/0x_/g'; }
frames "$tmp/plain" > "$tmp/frames.plain"
frames "$tmp/out" > "$tmp/frames.out"
[ "$(wc -l < "$tmp/frames.plain")" -eq "$(wc -l < "$tmp/frames.out")" ] && [ -s "$tmp/frames.plain" ] \
    || fail "the two runs printed different stacks" "$tmp/plain" "$tmp/out"
foreign=0
while IFS='	' read -r plain shown; do
    [ "$plain" = "$shown" ] && { foreign=$((foreign + 1)); continue; }
    sym=$(printf '%s\n' "$plain" | sed 's/^[^`]*`//; s/[( ].*//')
    # kama's registers, and a module path as SPEC § *C names* lets kama join one (`std__collections__Map`).
    printf '%s\n' "$sym" \
        | grep -qE '^(kF_|kU_|kS_|kama__|kama_main$)|^[A-Za-z0-9]+(_[A-Za-z0-9]+)*(__[A-Za-z0-9]+(_[A-Za-z0-9]+)*)+$' \
        || fail "a frame that is not kama's was rewritten: \`$plain\` became \`$shown\`" "$tmp/plain" "$tmp/out"
done <<EOF
$(paste "$tmp/frames.plain" "$tmp/frames.out")
EOF
[ "$foreign" -gt 0 ] || fail "no frame came through unrewritten, so nothing showed a foreign frame left alone" "$tmp/plain" "$tmp/out"
echo "  ok: every frame that is not kama's reads as plain lldb reads it ($foreign of $(wc -l < "$tmp/frames.plain"))"

echo "check-lldb-formatters: OK (a real lldb over a real binary renders kama values AND frames as kama)"
