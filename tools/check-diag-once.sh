#!/bin/sh
# check-diag-once.sh — one mistake is one error.
#
# An xfail fixture cannot hold this down: its `.msg` is a substring of what is printed, and its DIAGNOSTIC_LINES row
# names each position once, so a second message at the same position passes. Through 0.9.1361 an `int64` constant too wide
# for its `int32` was refused as out of range and again as no conversion, a `static` of it four times, and a wrong
# `match` arm once as an arm and once as the value of the `match` (KR-757).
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
fn bool yes() { return true; }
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
ok_static|static int32 g = N; static Fn h = one; static InlineArray<int32>#(2) arr = [N, 1]; fn uint8 main() { return 0; }
ok_match|fn uint8 main() { E e = E::A; int32 s = 1; int64 x = match (e) { case A: K; case B: 0; }; int32 y = yes() ? match (e) { case A: s; case B: 0; } : s; return 0; }
ok_match_fnptr|fn uint8 main() { E e = E::A; Fn f = match (e) { case A: one; case B: two; }; return cast<uint8>(f(x: 0)); }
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
