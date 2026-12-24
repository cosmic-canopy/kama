#!/bin/sh
# check-module-emit-parity.sh — the same source emits the same C wherever it is written.
#
# A member's declared type is a fact about its CLASS. When the emitter re-resolved one at a READ site, the
# answer depended on the READER: inside the declaring module the name resolved (and the reader was told to
# import a type it never spells — see check-diag-file.sh and def_assign_sibling_field.d), while one module
# over the same resolution MISSED, the lookup came up empty, and the code path took its silent `continue`.
#
# ⚠️ WHY A GUARD AND NOT A FIXTURE. The divergence has no exit-code observable, so the only oracle is to write
# one program twice — once beside the type, once a module away — and compare what the compiler does with each.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"          # exports $KAMA (absolute; never the ./kama symlink — see AGENTS.md)

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

fail=0
note() { echo "check-module-emit-parity: FAIL — $1" >&2; fail=1; }

# ── Case 1, retired `0.9.1177`: the DECLARATION path (0.9.176) ──────────────────────────────────────────
#
# Measured before 0.9.176: the same `slot Box b;` emitted the field-default fill `b.c = Counter__start();`
# inside `Box`'s module and nothing one module over. The probe went when a `slot` stopped taking the fill
# at all: it holds nothing until its `out` fill. Every fill left runs inside the type's own functions,
# emitted ONCE per type — in the declaring module's C, or in the shared header for a generic instance — so
# no reader emits one to differ by.

# ── Case 2: the same rule at the ARGUMENT path (the import residual, 0.9.189) ──────────────────────────
#
# The declaration path was baked in 0.9.176; PASSING a field along was still resolved at the read site,
# through three more resolvers (lvalueCType / exprClass / receiverScalarCType, all reached from
# typeOfExpr). Same divergence, worse consequence: `takesOther(o: h.k)` — a `Kind` handed to an `Other`
# parameter — was REFUSED inside the declaring module and ACCEPTED one module over. Measured on the
# unfixed compiler, this exact probe: 2 errors inside (one of them the spurious import), 0 outside.
#
# ⚠️ Not a fixture, for a sharper reason than case 1: both enums lower to the same C integer type, so the
# C compiler does not catch it either. The wrong program simply builds and runs, and the only oracle is
# that the two spellings must AGREE.
mkdir -p "$tmp/arg/src/geo"
cat > "$tmp/arg/kama.json" <<'JEOF'
{ "name": "argp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "modules": { ".": { "visibility": "internal" }, "geo": { "visibility": "internal" } } }
JEOF
cat > "$tmp/arg/src/geo/decl.kama" <<'KEOF'
export { Kind, Other, Holder, makeHolder, takesOther };
type enum Kind  { A, B }
type enum Other { X, Y }
type value Holder {
    public int32 n;
    public Kind k;
    public ctor make(int32 n, Kind k) { this.n = n; this.k = k; }
}
fn Holder makeHolder() { return Holder.make(n: 20, k: Kind::A); }
fn int32 takesOther(Other o) { match (o) { case X: { return 1; } case Y: { return 2; } }; }
KEOF
# The violation, written INSIDE the declaring module...
cat > "$tmp/arg/src/geo/inside.kama" <<'KEOF'
import { Holder, makeHolder, takesOther };
export { inside };
fn int32 inside() { Holder h = makeHolder(); return takesOther(o: h.k); }
KEOF
cat > "$tmp/arg/src/main.kama" <<'KEOF'
import { argp::geo::inside };
fn uint8 main() { return cast<uint8>(inside()); }
KEOF
( cd "$tmp/arg" && "$KAMA" check kama.json ) >"$tmp/inside.log" 2>&1 && in_ok=1 || in_ok=0

# ...and one module over, byte-for-byte the same two statements.
cat > "$tmp/arg/src/geo/inside.kama" <<'KEOF'
export { inside };
fn int32 inside() { return 0; }
KEOF
cat > "$tmp/arg/src/main.kama" <<'KEOF'
import { argp::geo::Holder, argp::geo::makeHolder, argp::geo::takesOther };
fn uint8 main() { Holder h = makeHolder(); return cast<uint8>(takesOther(o: h.k)); }
KEOF
( cd "$tmp/arg" && "$KAMA" check kama.json ) >"$tmp/outside.log" 2>&1 && out_ok=1 || out_ok=0

# The probe must BE a violation — if `kama check` ever accepts it from inside the declaring module, the
# enum-identity rule moved and this guard is measuring nothing (case 1's lesson, restated).
[ "$in_ok" = 0 ] || note "\`takesOther(o: h.k)\` is accepted INSIDE the declaring module — the enum-identity \
rule no longer fires here, so this probe cannot see the read-site divergence any more"

[ "$in_ok" = "$out_ok" ] || note "handing a field to a mismatched parameter is refused inside the declaring \
module and ACCEPTED one module over — a member's type is being resolved in the READER's scope (the wrong-file import \
residual). Route the read site through fieldCType(), never cTypeInInstance(owner, f.type)"

exit $fail
