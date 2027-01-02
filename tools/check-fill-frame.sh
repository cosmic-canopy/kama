#!/bin/sh
# check-fill-frame.sh — `[v; N]` costs the array's own storage on the stack, and a store from one place to another costs none.
#
# A fill literal was the VALUE `T__fill(v)`: built in a temporary, then copied into its destination. So the
# local `InlineArray<int64>#(1024) a = [s; (1024)];` held two copies of an 8 KB array in its frame — 16,464 bytes
# at -O0 and 16,432 at -O2 — and `this.slots = [v; (1024)];` an 8 KB temporary for storage that already lived in
# the object. Since 0.9.534 a fill whose destination is a place (a local being declared, a field or element being
# assigned) is written there through `T__fillInto`. This reads the frames back from the C compiler itself
# (`-fstack-usage`), at -O0 and -O2, because a fixture's `-Wframe-larger-than` would be judged on every leg, and
# ASan's redzones and wasm's shadow stack price a frame differently.
#
# ⚠️ The field fill is measured in a METHOD, where `this` arrives as a pointer, and never in a constructor. A
# constructor BUILDS its object in its own frame and returns it, so its frame holds the whole object whatever the
# fill does — unless the C compiler constructs the return value in the caller's storage, which clang does at -O0
# and GCC does not. This guard's first version measured `this.slots = …` in a ctor and passed on macOS (clang,
# 48 bytes) and failed on Linux and Windows (GCC, 8,256 — the object, not a temporary).
#
# The stores: `a[k].before = a[k].now` runs its value before it reaches its place, and from 0.9.1286 to 0.10.37 held that value in a
# temporary, 4 KB a store, each in a slot of its own at -O0: a function that generated code filled with them took 185 KB. The value
# is read where it lies, so what is held is its address.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-fill-frame: $KAMA not built" >&2; exit 1; fi
CC_=${CC:-cc}

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-fill-frame: FAIL — $1" >&2; exit 1; }

cat > "$tmp/fill.kama" <<'KAMA'
fn int64 local(int64 s, isize i) {
    InlineArray<int64>#(1024) a = [s; (1024)];
    a[i] = 0;
    return a[1023];
}
type resource Holder {
    InlineArray<int64>#(1024) slots;
    public ctor make(int64 blank) { this.slots = [blank; (1024)]; }
    public fn void reset(int64 v) { this.slots = [v; (1024)]; }
    public const fn int64 last() { return this.slots[1023]; }
}
fn uint8 main() {
    Holder h = Holder.make(blank: 2i64);
    h.reset(v: 3i64);
    return cast<uint8>(local(s: 7i64, i: 3) + h.last());
}
KAMA
cat > "$tmp/store.kama" <<'KAMA'
import { std::collections::DynamicArray };
type value Big {
    public InlineArray<float32>#(1024) now = [0.0; 1024];
    public InlineArray<float32>#(1024) before = [0.0; 1024];
    public ctor make() { }
}
type value Row { public InlineArray<Big>#(2) cells = [Big.make(); 2]; public ctor make() { } }
fn void fields(ref DynamicArray<Big> a, isize i, isize j) { a[i].before = a[j].now; a[j].now = a[i].before; }
fn void elements(ref DynamicArray<Big> a, isize i, isize j) { a[i] = a[j]; a[j + 1] = a[i]; }
fn void nested(ref DynamicArray<Row> g, isize i, isize k) { g[i].cells[k].before = g[i].cells[1 - k].now; g[i].cells[k] = g[i].cells[1 - k]; }
fn void held(ref Owned<Big> o, ref DynamicArray<Big> a) { o.before = a[0].now; a[1].now = o.before; }
fn uint8 main() {
    Owned<Big> o = new Big.make();
    DynamicArray<Big> a = DynamicArray.empty();
    DynamicArray<Row> g = DynamicArray.empty();
    a.add(item: Big.make()); a.add(item: Big.make()); g.add(item: Row.make());
    fields(a: ref a, i: 0, j: 1); elements(a: ref a, i: 1, j: 0); nested(g: ref g, i: 0, k: 0); held(o: ref o, a: ref a);
    return 0;
}
KAMA
"$KAMA" transpile "$tmp/store.kama" -o "$tmp/store.c" --no-line >/dev/null 2>"$tmp/t.err" || { cat "$tmp/t.err" >&2; fail "transpile failed"; }
"$KAMA" transpile "$tmp/fill.kama" -o "$tmp/fill.c" --no-line >/dev/null 2>"$tmp/t.err" || { cat "$tmp/t.err" >&2; fail "transpile failed"; }

for opt in -O0 -O2; do
    rm -f "$tmp"/*.su
    if ! (cd "$tmp" && "$CC_" -std=c11 $opt -fwrapv -I"$ROOT/include" -fstack-usage -c fill.c -o fill.o) >/dev/null 2>"$tmp/cc.err"; then
        echo "check-fill-frame: SKIP — $CC_ does not take -fstack-usage"; exit 0
    fi
    su=$(ls "$tmp"/*.su 2>/dev/null | head -1)
    [ -n "$su" ] || { echo "check-fill-frame: SKIP — $CC_ wrote no .su file"; exit 0; }
    # A frame line is `file:line:col:NAME<TAB>BYTES<TAB>KIND`; the names are kama's mangled ones.
    loc=$(awk -F'\t' '$1 ~ /:kF_fill__local$/ {print $2}' "$su")
    mk=$(awk -F'\t' '$1 ~ /:kF_fill__Holder__reset$/ {print $2}' "$su")
    [ -n "$loc" ] && [ -n "$mk" ] || fail "$opt: did not find both functions in $su"
    # The array is 8,192 bytes. One copy plus spill room passes; two copies (≥ 16,384) does not.
    [ "$loc" -lt 12288 ] || fail "$opt: a local filled by \`[s; (1024)]\` has a $loc-byte frame — the array is 8,192, so it holds a second copy"
    (cd "$tmp" && "$CC_" -std=c11 $opt -fwrapv -I"$ROOT/include" -fstack-usage -c store.c -o store.o) >/dev/null 2>"$tmp/cc.err" || { cat "$tmp/cc.err" >&2; fail "$opt: store.c did not compile"; }
    for f in fields elements nested held; do
        n=$(awk -F'\t' -v f=":kF_store__$f\$" '$1 ~ f {print $2}' "$tmp/store.su")
        [ -n "$n" ] || fail "$opt: did not find $f in store.su"
        [ "$n" -lt 1024 ] || fail "$opt: two stores of 4 KB or more from one place to another (\`$f\`) cost a $n-byte frame — the values went through the stack"
    done
    [ "$mk" -lt 1024 ] || fail "$opt: a field filled by \`this.slots = [v; (1024)]\` in a method costs a $mk-byte frame — the fill went through a temporary"
done
echo "check-fill-frame: PASS (an 8 KB fill costs one copy in a local's frame and none for a field, and a store between two places none, at -O0 and -O2)"
