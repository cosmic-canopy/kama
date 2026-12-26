#!/bin/sh
# check-onpanic-disarm.sh — guard for KR-494 O1: which bodies turn `@onPanic` recovery off, read off the emitted C.
#
# A recovered panic is a longjmp to the region's prologue, sound only across frames the region's gate proved. A destructor
# in progress and a body C can enter are not such frames, so in a program that declares a region each one turns recovery
# off for its extent (`kama__dg_<body>`, defined 1 at its unit's end once the call graph says so). An interrupt handler is
# the case no fixture can run: it is entered from no kama frame at all, and on `--target embedded` the recovery slot is
# one plain global it shares with the code it interrupts, so a fault in it would longjmp out of handler mode. The C a
# transpile writes is the C a bare-metal build compiles (the target is a C macro there), so it is asserted here.
#
# Differential, so neither half can pass by emitting nothing: the handler and a destructor the region reaches are SET;
# a helper nothing crosses into and a destructor no region reaches are NOT.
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
printf '%s\n' "$HANDLER" | grep -q 'if (kama__dg_SysTick_Handler) { kama__held = kama_recover_top; kama_recover_top = KAMA_RECOVER_DISARMED; }' \
    || say "the interrupt handler does not turn recovery off on entry"
printf '%s\n' "$HANDLER" | grep -q 'if (kama__dg_SysTick_Handler) kama_recover_top = kama__held;' \
    || say "the interrupt handler does not turn recovery back on at its exit"
printf '%s\n' "$C" | grep -q '^static KAMA_UNUSED unsigned char kama__dg_SysTick_Handler = 1;' \
    || say "the interrupt handler's guard is not set — a fault in it would longjmp out of handler mode"
printf '%s\n' "$C" | grep -Eq '^static KAMA_UNUSED unsigned char kama__dg_[A-Za-z0-9_]*Reached__kama_dtor = 1;' \
    || say "the destructor the region reaches (Reached) does not turn recovery off"
printf '%s\n' "$C" | grep -Eq '^static KAMA_UNUSED unsigned char kama__dg_[A-Za-z0-9_]*Unreached__kama_dtor = 1;' \
    && say "a destructor no region reaches (Unreached) turns recovery off — it should cost nothing"
printf '%s\n' "$C" | grep -Eq '^static KAMA_UNUSED unsigned char kama__dg_[A-Za-z0-9_]*helper = 1;' \
    && say "a helper no C can enter turns recovery off — a fault in it must still be recovered"
printf '%s\n' "$C" | grep -Eq 'kama__dg_[A-Za-z0-9_]*__tick\b' \
    && say "the region root carries a guard — it arms recovery, it does not turn it off"
[ "$fail" = 0 ] && echo "check-onpanic-disarm: OK"
exit "$fail"
