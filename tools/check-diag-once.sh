#!/bin/sh
# check-diag-once.sh — one mistake is one error.
#
# An xfail fixture cannot hold this down: its `.msg` is a substring of what is printed, and its DIAGNOSTIC_LINES row
# names each position once, so a second message at the same position passes. Through 0.9.1361 an `int64` constant too wide
# for its `int32` was refused as out of range and again as no conversion, a `static` of it four times, and a wrong
# `match` arm once as an arm and once as the value of the `match` (KR-757). Through 0.9.1365 a constant `cast` that does
# not fit was refused where it stood and again at the declaration, the argument or the `return` holding it.
#
# One line is one program over the declarations below: a name, `|`, and the code. Each holds ONE mistake and must report
# exactly one error; a name that starts `ok_` holds none and must pass.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
WORK=$(mktemp -d)
trap 'kama_rm_tree "$WORK"' EXIT

cat > "$WORK/pre" <<'KAMA'
comptime int64 K = 5000000298i64;
comptime int32 N = 3;
type enum E { A, B }
type enum F { C, D }
fnptr int32 Fn(int32 x);
fn int32 one(int32 x) { return x; }
fn int32 two(int32 x) { return x * 2; }
type value P { public int32 a; public ctor make() { this.a = 0; } public ctor of(int32 a) { this.a = a; } }
type value Q { public int32 a; public ctor make() { this.a = 0; } }
fn void take(int32 x) { }
fn void takeFn(Fn f) { }
fn void takeChar(char c) { }
fn bool yes() { return true; }
type contract Src for resource { const fn int32 get(); }
type resource Leaf implements Src { public ctor make() { } public const fn int32 get() { return 1; } }
KAMA

cat > "$WORK/cases" <<'KAMA'
range_local|fn uint8 main() { int32 x = K; return 0; }
range_const|fn uint8 main() { const int32 x = K; return 0; }
range_assign|fn uint8 main() { int32 x = 0; x = K; return 0; }
range_field|fn uint8 main() { P p = P.make(); p.a = K; return 0; }
range_field_init|type value V { public int32 a = K; public ctor make() { } } fn uint8 main() { return 0; }
range_arg|fn uint8 main() { take(x: K); return 0; }
range_ctor_arg|fn uint8 main() { P p = P.of(a: K); return 0; }
range_return|fn int32 wide() { return K; } fn uint8 main() { return 0; }
range_element|fn uint8 main() { InlineArray<int32>#(1) a = [K]; return 0; }
range_store|fn uint8 main() { InlineArray<int32>#(1) a = [0]; a[0] = K; return 0; }
range_payload|fn uint8 main() { Optional<int32> o = Optional::Some(value: K); return 0; }
range_ternary|fn uint8 main() { int32 x = yes() ? K : 0; return 0; }
range_negative|fn uint8 main() { uint8 x = -K; return 0; }
range_static|static int32 g = K; fn uint8 main() { return 0; }
range_comptime|comptime int32 G = K; fn uint8 main() { return 0; }
static_kind|static bool g = N; fn uint8 main() { return 0; }
static_enum|static E g = F::C; fn uint8 main() { return 0; }
static_class|static P g = Q.make(); fn uint8 main() { return 0; }
static_optional|static Optional<int32> g = N; fn uint8 main() { return 0; }
static_fnptr|static Fn g = N; fn uint8 main() { return 0; }
static_array|static InlineArray<int32>#(2) g = N; fn uint8 main() { return 0; }
static_match|static int32 g = match (E::A) { case A: K; case B: 0; }; fn uint8 main() { return 0; }
match_range|fn uint8 main() { E e = E::A; int32 x = match (e) { case A: K; case B: 0; }; return 0; }
match_number|fn uint8 main() { E e = E::A; int64 s = 1i64; int32 x = match (e) { case A: s; case B: 0; }; return 0; }
match_return|fn int32 pick(E e, int64 s) { return match (e) { case A: s; case B: 0; }; } fn uint8 main() { return 0; }
match_arg|fn uint8 main() { E e = E::A; int64 s = 1i64; take(x: match (e) { case A: s; case B: 0; }); return 0; }
match_assign|fn uint8 main() { E e = E::A; bool s = true; int32 x = 0; x = match (e) { case A: s; case B: 0; }; return 0; }
match_enum|fn uint8 main() { E e = E::A; E x = match (e) { case A: F::C; case B: E::B; }; return 0; }
match_class|fn uint8 main() { E e = E::A; Q q = Q.make(); P x = match (e) { case A: q; case B: P.make(); }; return 0; }
match_optional|fn uint8 main() { E e = E::A; int32 s = 1; Optional<int32> x = match (e) { case A: s; case B: Optional::None; }; return 0; }
match_nested|fn uint8 main() { E e = E::A; int64 s = 1i64; int32 x = match (e) { case A: 0; case B: match (e) { case A: s; case B: 0; }; }; return 0; }
match_ternary|fn uint8 main() { E e = E::A; int64 s = 1i64; int32 x = yes() ? match (e) { case A: s; case B: 0; } : 0; return 0; }
match_ternary_other|fn uint8 main() { E e = E::A; int64 s = 1i64; int32 x = yes() ? match (e) { case A: 1; case B: 0; } : s; return 0; }
match_fnptr|fn uint8 main() { E e = E::A; int32 s = 1; Fn f = match (e) { case A: s; case B: one; }; return 0; }
match_fnptr_arg|fn uint8 main() { E e = E::A; int32 s = 1; takeFn(f: match (e) { case A: s; case B: one; }); return 0; }
unrelated_box|fn uint8 main() { Shared<Src> s = new Leaf.make(); int32 x = s.downgrade(); return 0; }
unrelated_box_arg|fn uint8 main() { Shared<Src> s = new Leaf.make(); take(x: copy s); return 0; }
unrelated_box_return|fn P weak(Shared<Src> s) { return s.downgrade(); } fn uint8 main() { return 0; }
unrelated_box_index|fn uint8 main() { Shared<Src> s = new Leaf.make(); int32 x = s[0]; return 0; }
unrelated_array|fn uint8 main() { InlineArray<int32>#(3) a = [1, 2, 3]; InlineArray<int32>#(2) b = copy a; return 0; }
unrelated_fnptr|fn uint8 main() { takeFn(f: yes()); return 0; }
refused_local_copy|fn uint8 main() { Q q = Q.make(); Leaf l = copy q; return 0; }
refused_local_give|fn uint8 main() { Owned<Leaf> o = new Leaf.make(); int32 x = give o; return 0; }
refused_local_plain|fn uint8 main() { bool s = yes(); Owned<Leaf> o = s; return 0; }
refused_store_give|fn uint8 main() { Owned<Leaf> o = new Leaf.make(); int32 x = 0; x = give o; return 0; }
refused_element_give|fn uint8 main() { Owned<Leaf> o = new Leaf.make(); InlineArray<int32>#(1) a = [give o]; return 0; }
refused_return|fn string pick(bool s) { return s; } fn uint8 main() { return 0; }
refused_fnptr|fn uint8 main() { bool s = yes(); Fn f = s; return 0; }
refused_fnptr_none|fn uint8 main() { Fn f; return 0; }
refused_fnptr_null|fn uint8 main() { Fn f = yes() ? null : one; return 0; }
refused_fnptr_null_arm|fn uint8 main() { E e = E::A; Fn f = match (e) { case A: null; case B: one; }; return 0; }
refused_ternary|fn uint8 main() { Fn f = yes() ? one : "x"; return 0; }
refused_ternary_new|fn uint8 main() { Owned<Leaf> o = yes() ? new Leaf.make() : yes(); return 0; }
refused_function|fn void lend(Src s) { } fn uint8 main() { lend(s: one); return 0; }
null_arg|fn uint8 main() { take(x: null); return 0; }
null_return|fn P none() { return null; } fn uint8 main() { return 0; }
null_store|fn uint8 main() { P p = P.make(); p = null; return 0; }
null_ternary|fn uint8 main() { P p = yes() ? P.make() : null; return 0; }
new_string|fn uint8 main() { string s = new Leaf.make(); return 0; }
widen_arg|fn void hold(Shared<Leaf> s) { } fn uint8 main() { Shared<Src> s = new Leaf.make(); hold(s: copy s); return 0; }
widen_local|fn uint8 main() { Shared<Src> s = new Leaf.make(); Shared<Leaf> t = copy s; return 0; }
unrelated_contract|fn uint8 main() { Src s = 5; return 0; }
unrelated_contract_store|fn uint8 main() { Leaf l = Leaf.make(); Src s = l; s = true; return 0; }
unrelated_contract_match|fn uint8 main() { E e = E::A; P p = P.make(); Src s = match (e) { case A: p; case B: p; }; return 0; }
unrelated_contract_arm|fn void lend(Src s) { } fn uint8 main() { E e = E::A; P p = P.make(); lend(s: match (e) { case A: p; case B: p; }); return 0; }
null_fnptr_arg|fn uint8 main() { takeFn(f: null); return 0; }
null_fnptr_return|fn Fn none() { return null; } fn uint8 main() { return 0; }
null_fnptr_local|fn uint8 main() { Fn f = null; return 0; }
null_fnptr_store|fn uint8 main() { Fn f = one; f = null; return 0; }
null_fnptr_static|static Fn g = null; fn uint8 main() { return 0; }
null_fnptr_static_table|static InlineArray<Fn>#(2) g = [one, null]; fn uint8 main() { return 0; }
null_fnptr_field|type value V { public Fn f = null; public ctor make() { } } fn uint8 main() { return 0; }
null_fnptr_two_arms|fn uint8 main() { takeFn(f: yes() ? null : null); return 0; }
cast_local|fn uint8 main() { int8 x = cast<int8>(300); return 0; }
cast_const|fn uint8 main() { const int8 x = cast<int8>(300); return 0; }
cast_assign|fn uint8 main() { int8 x = 0; x = cast<int8>(300); return 0; }
cast_arg|fn uint8 main() { take(x: cast<int32>(5000000000)); return 0; }
cast_return|fn int8 narrow() { return cast<int8>(300); } fn uint8 main() { return 0; }
cast_operand|fn uint8 main() { int8 x = 1i8 + cast<int8>(300); return 0; }
cast_nested|fn uint8 main() { int32 x = cast<int32>(cast<int8>(300)); return 0; }
cast_ternary|fn uint8 main() { int8 x = yes() ? cast<int8>(300) : 1i8; return 0; }
cast_match_arm|fn uint8 main() { E e = E::A; int8 x = match (e) { case A: cast<int8>(300); case B: 0; }; return 0; }
cast_element|fn uint8 main() { InlineArray<int8>#(2) a = [cast<int8>(300), 1]; return 0; }
cast_payload|fn uint8 main() { Optional<int8> o = Optional::Some(value: cast<int8>(300)); return 0; }
cast_field_init|type value V { public int8 a = cast<int8>(300); public ctor make() { } } fn uint8 main() { return 0; }
cast_static|static int8 g = cast<int8>(300); fn uint8 main() { return 0; }
cast_comptime|comptime int8 G = cast<int8>(300); fn uint8 main() { return 0; }
cast_named|fn uint8 main() { int8 x = cast<int8>(K); return 0; }
cast_char|fn uint8 main() { char x = cast<char>(1114112); return 0; }
cast_surrogate|fn uint8 main() { takeChar(c: cast<char>(55296)); return 0; }
operand_compare|fn uint8 main() { E e = E::A; int64 s = 1i64; bool b = match (e) { case A: s; case B: 0; } > N; return 0; }
operand_narrow|fn uint8 main() { E e = E::A; int64 s = 1i64; int32 n = 1 + match (e) { case A: s; case B: 0; }; return 0; }
operand_and|fn uint8 main() { E e = E::A; int64 s = 1i64; bool b = match (e) { case A: s; case B: 0; } && yes(); return 0; }
operand_not|fn uint8 main() { E e = E::A; int64 s = 1i64; bool b = !match (e) { case A: s; case B: 0; }; return 0; }
operand_condition|fn uint8 main() { E e = E::A; int64 s = 1i64; int32 n = match (e) { case A: s; case B: 0; } ? 1 : 2; return 0; }
operand_if|fn uint8 main() { E e = E::A; int64 s = 1i64; if (match (e) { case A: s; case B: 0; }) { return 1; } return 0; }
operand_cast_arm|fn uint8 main() { E e = E::A; int64 s = 1i64; int32 n = cast<int32>(match (e) { case A: s; case B: "b"; }); return 0; }
operand_literal_range|fn uint8 main() { E e = E::A; uint8 u = 1; bool b = u == match (e) { case A: 300; case B: 1; }; return 0; }
literal_arith|fn uint8 main() { int8 x = (yes() ? 300 : 1) - 100; return 0; }
literal_arith_argument|fn void give8(int8 x) { } fn uint8 main() { give8(x: (yes() ? 300 : 1) - 100); return 0; }
literal_arith_operand|fn uint8 main() { int8 n = 1; bool b = n > (yes() ? 300 : 1) - 100; return 0; }
literal_arith_arm|fn uint8 main() { int8 x = yes() ? (yes() ? 300 : 1) - 100 : 1; return 0; }
literal_arith_element|fn uint8 main() { InlineArray<int8>#(2) a = [(yes() ? 300 : 1) - 100, 1]; return 0; }
literal_arith_float|fn uint8 main() { int32 x = (yes() ? 1 : 2) + 2.5; return 0; }
literal_arith_width|fn uint8 main() { int8 x = (yes() ? 100i32 : 1i32) + 100; return 0; }
ok_operand|fn uint8 main() { E e = E::A; int64 s = 1i64; bool b = match (e) { case A: s; case B: 0; } > 3; if (match (e) { case A: 1; case B: 2; } < s) { return 1; } return 0; }
ok_literal_arith|fn uint8 main() { int64 a = 2147483647 + 1; int8 b = (yes() ? 100 : 1) + 20; int8 c = (yes() ? 100i8 : 1i8) + 20; float64 f = (yes() ? 3 : 1) / 2; return 0; }
ok_static|static int32 g = N; static Fn h = one; static InlineArray<int32>#(2) arr = [N, 1]; fn uint8 main() { return 0; }
ok_match|fn uint8 main() { E e = E::A; int32 s = 1; int64 x = match (e) { case A: K; case B: 0; }; int32 y = yes() ? match (e) { case A: s; case B: 0; } : s; return 0; }
ok_match_fnptr|fn uint8 main() { E e = E::A; Fn f = match (e) { case A: one; case B: two; }; return cast<uint8>(f(x: 0)); }
ok_ternary_fnptr|fn uint8 main() { Fn f = yes() ? one : two; return cast<uint8>(f(x: 0)); }
ok_box|fn uint8 main() { Shared<Src> s = new Leaf.make(); Weak<Src> w = s.downgrade(); Shared<Src> t = copy s; Owned<Src> o = new Leaf.make(); return 0; }
KAMA

mkdir "$WORK/p"
while IFS='|' read -r name code; do { cat "$WORK/pre"; printf '%s\n' "$code"; } > "$WORK/p/$name.kama"; done < "$WORK/cases"
# `--each` ends every file with `<exit code> <file>`, its errors above it, one line each.
(cd "$WORK/p" && "$KAMA" check --each ./*.kama) > "$WORK/out" 2>&1 || true
fail=0; n=0
while IFS='|' read -r name code; do
    n=$((n + 1))
    want=1; case "$name" in ok_*) want=0 ;; esac
    grep -q "^$want .*[/\\\\]*$name\.kama" "$WORK/out" || { echo "check-diag-once: FAIL — $name was not checked, or its verdict is not $want" >&2; fail=1; }
    got=$(grep -c "[/\\\\]*$name\.kama:[0-9]*:[0-9]*: error:" "$WORK/out" || true)
    [ "$got" = "$want" ] && continue
    echo "check-diag-once: FAIL — $name reports $got errors, not $want:" >&2
    grep "$name\.kama:[0-9]*:[0-9]*: error:" "$WORK/out" | cut -c1-200 | sed 's/^/    /' >&2
    fail=1
done < "$WORK/cases"
[ "$fail" = 0 ] || exit 1
echo "check-diag-once: PASS ($n programs, one error for one mistake)"
