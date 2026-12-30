#!/bin/sh
# check-onpanic-disarm.sh — guard for KR-494 O1: which bodies turn `@onPanic` recovery off, read off the emitted C.
#
# A recovered panic is a longjmp to the region's prologue, sound only across frames the region's gate proved. A destructor
# in progress and a body C can enter are not such frames, so in a program that declares a region each one turns recovery
# off for its extent (`kama__dg_<body>`, defined at its unit's end once the call graph says so). An interrupt handler is
# the case no fixture can run: it is entered from no kama frame at all, and on `--target embedded` the recovery slot is
# one plain global it shares with the code it interrupts, so a fault in it would longjmp out of handler mode. The C a
# transpile writes is the C a bare-metal build compiles (the target is a C macro there), so it is asserted here.
#
# Differential, so neither half can pass by emitting nothing: the handler and a destructor the region reaches are SET;
# a helper nothing crosses into and a destructor no region reaches are NOT.
#
# The guard is also what the panic says of a recovery it did not get (KR-763), a line no fixture can show to be absent: it
# is printed inside a region and nowhere else, and an embedded target, which prints none, carries no text of it.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-onpanic-disarm: $KAMA not built" >&2; exit 1; fi

TMP=$(mktemp -d)
trap 'kama_rm_tree "$TMP"' EXIT
cat > "$TMP/isr.kama" <<'K'
import { std::collections::DynamicArray };
static int32 ticks = 0;
static int32 div = 1;
type resource Reached { int32 v; public ctor make(int32 v) { this.v = v; } ~Reached() { ticks = ticks + 1; } }
type resource Unreached { int32 v; public ctor make(int32 v) { this.v = v; } ~Unreached() { ticks = ticks + 2; } }
fn int32 helper(int32 n) { return n + 1; }
@linkName("SysTick_Handler") @interrupt expose fn void onSysTick() { ticks = ticks + 10 / div; }
@onPanic(recover: 1)
fn int32 tick(int32 n) {
    DynamicArray<Reached> xs = DynamicArray.empty();
    xs.add(item: Reached.make(v: n));
    xs.clear();
    return helper(n: n);
}
fn uint8 main() {
    Unreached u = Unreached.make(v: 2);
    return cast<uint8>(tick(n: 1));
}
K
"$KAMA" transpile "$TMP/isr.kama" -o "$TMP/isr.c" >"$TMP/err" 2>&1 \
    || { echo "check-onpanic-disarm: transpile failed" >&2; cat "$TMP/err" >&2; exit 1; }
C=$(grep -v '^#line' "$TMP/isr.c")
fail=0
say() { echo "check-onpanic-disarm: $1" >&2; fail=1; }

HANDLER=$(printf '%s\n' "$C" | awk '/SysTick_Handler\(void\)$/,/^}/')
# A body C entered marks the slot disarmed (KR-734), where a destructor empties it: both are off, for a panic.
printf '%s\n' "$HANDLER" | grep -q 'if (kama__dg_SysTick_Handler) { kama__held = kama_recover_top; kama_recover_top = kama__disarm(&kama__dg_SysTick_Handler); }' \
    || say "the interrupt handler does not turn recovery off on entry"
printf '%s\n' "$HANDLER" | grep -q 'if (kama__dg_SysTick_Handler) kama_recover_top = kama__held;' \
    || say "the interrupt handler does not turn recovery back on at its exit"
printf '%s\n' "$C" | grep -q '^static KAMA_UNUSED const char\* const kama__dg_SysTick_Handler = KAMA_DISARM_WHY("C can call `SysTick_Handler`, and a recovery cannot cross C.s frames");' \
    || say "the interrupt handler's guard is not set — a fault in it would longjmp out of handler mode"
printf '%s\n' "$C" | grep -Eq '^static KAMA_UNUSED const char\* const kama__dg_[A-Za-z0-9_]*Reached__kama_dtor = "";' \
    || say "the destructor the region reaches (Reached) does not turn recovery off"
printf '%s\n' "$C" | grep -Eq '^static KAMA_UNUSED const char\* const kama__dg_[A-Za-z0-9_]*Unreached__kama_dtor = ' \
    && say "a destructor no region reaches (Unreached) turns recovery off — it should cost nothing"
printf '%s\n' "$C" | grep -Eq '^static KAMA_UNUSED const char\* const kama__dg_[A-Za-z0-9_]*helper = ' \
    && say "a helper no C can enter turns recovery off — a fault in it must still be recovered"
printf '%s\n' "$C" | grep -Eq 'kama__dg_[A-Za-z0-9_]*__tick\b' \
    && say "the region root carries a guard — it arms recovery, it does not turn it off"

cat > "$TMP/out.kama" <<'K'
type resource Cell {
    int32 a; int32 b;
    public ctor make() { this.a = 0; this.b = 0; }
    public unsafe const fn int32 set(int32 d) {
        UnsafePtr<int32> p = cast<UnsafePtr<int32>>(addr(of: this.a));
        UnsafePtr<int32> q = cast<UnsafePtr<int32>>(addr(of: this.b));
        p[0] = 1;
        int32 x = 10 / d;
        q[0] = 1;
        return x;
    }
}
@onPanic(recover: 7)
fn int32 region(const ref Cell c, int32 d) { return c.set(d: d); }
fn uint8 main() { Cell c = Cell.make(); return cast<uint8>(region(c: ref c, d: 1) + c.set(d: 0)); }
K
WHY='writes a value in two steps'
if "$KAMA" build "$TMP/out.kama" -o "$TMP/out" >"$TMP/err" 2>&1; then
    BIN="$TMP/out"; [ -f "$BIN" ] || BIN="$TMP/out.exe"
    "$BIN" >/dev/null 2>"$TMP/said" && say "a fault in a two-step body outside a region did not end the process"
    grep -q 'division by zero' "$TMP/said" || say "the fault outside a region was not reported"
    grep -q 'not recovered' "$TMP/said" && say "a panic outside a region says it was not recovered, where nothing would have recovered it"
    grep -aq "$WHY" "$BIN" || say "a host build does not carry the text (so the embedded check below proves nothing)"
else
    say "the two-step program does not build"; cat "$TMP/err" >&2
fi
if "$KAMA" build "$TMP/out.kama" --target embedded -o "$TMP/out.o" >"$TMP/err" 2>&1; then
    grep -aq "$WHY" "$TMP/out.o" && say "an embedded build carries the text of a line it never prints"
else
    say "the two-step program does not build for --target embedded"; cat "$TMP/err" >&2
fi

[ "$fail" = 0 ] && echo "check-onpanic-disarm: OK"
exit "$fail"
