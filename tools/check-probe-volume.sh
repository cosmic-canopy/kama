#!/bin/sh
# check-probe-volume.sh — the as-written probe's VOLUME stays where KR-451 put it, held by counts, not by time.
#
# `checkTemplatesAsWritten` checks every generic template by registering a probe instance of it, and registration
# closes over everything the instance's members name. For a family of templates that name each other (`SortedMap`'s
# B-tree: nodes, edges, walks, iterators) that volume was most of analyzing a program that imports it, and nothing
# but a profile showed it growing. `--probe-templates` prints the walk's volume as one line:
#
#     probe-total <instances registered> <registrations asked for> <member-body scans>
#
# Three assertions over a program whose only import is `std::collections::SortedMap`:
#   1. member-body scans == the `probe-type` rows: a probe scans only the bodies it checks, the probed template's own
#      instance's (registerGenericTypeInst). EXACT, because it is a rule rather than a measurement. Scanning every
#      instance's bodies again, as before 0.9.1042, makes it fail with over a thousand.
#   2. registrations <= REG_CEILING and 3. requests <= REQ_CEILING. CEILINGS, with headroom over what 0.9.1043 measured
#      (470 and 2,022, after templates with one signature share their opaques; 1,058 and 4,528 before), so a new member
#      of the family passes and a family registered per member again does not. Raised at 0.9.1061, when `ViewHalves<T>`
#      and `ConstViewHalves<T>` joined `std::collections`: 555 and 2,279, and checking this program took 244 ms against
#      245 without them (median of 15, interleaved), so the counts moved and the time did not.
#      The requests raised again at 0.9.1478, 609 and 2,642: a `const fn` that returns a marked by-value iterator hands
#      each caller its own, so its probe registers `ViewIter<T>` beside `ViewIter<const T>`. All 29 new instances are
#      that pair's second half, one per iterator and element, none made twice; 580 and 2,554 before, and checking this
#      program takes 3% more CPU (496 to 511 ms, median of 15, interleaved).
#      A legitimate growth of `std::collections` past them raises the ceiling in the same commit, with the new count
#      in its message.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-probe-volume: $KAMA not built" >&2; exit 1; fi

REG_CEILING=640
REQ_CEILING=2800

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

cat > "$tmp/app.kama" <<'EOF'
import { std::collections::SortedMap };
fn uint8 main() { return 0; }
EOF

if ! "$KAMA" check --probe-templates "$tmp/app.kama" > "$tmp/report" 2> "$tmp/err"; then
    echo "check-probe-volume: FAIL — the probe program does not check:" >&2
    cat "$tmp/err" >&2
    exit 1
fi

total=$(grep '^probe-total' "$tmp/report" || true)
if [ -z "$total" ]; then
    echo "check-probe-volume: FAIL — \`--probe-templates\` printed no probe-total line" >&2
    exit 1
fi
reg=$(printf '%s\n' "$total" | cut -f2)
req=$(printf '%s\n' "$total" | cut -f3)
scans=$(printf '%s\n' "$total" | cut -f4)
types=$(grep -c '^probe-type' "$tmp/report" || true)

fail=0
if [ "$scans" -ne "$types" ]; then
    echo "check-probe-volume: FAIL — the probe scanned $scans member bodies for $types probed types; it scans only" >&2
    echo "  the bodies it checks, the probed template's own instance's (registerGenericTypeInst, probeRoot)." >&2
    fail=1
fi
if [ "$reg" -gt "$REG_CEILING" ]; then
    echo "check-probe-volume: FAIL — the probe registered $reg instances, over the ceiling of $REG_CEILING." >&2
    fail=1
fi
if [ "$req" -gt "$REQ_CEILING" ]; then
    echo "check-probe-volume: FAIL — the probe asked for $req registrations, over the ceiling of $REQ_CEILING." >&2
    fail=1
fi
if [ "$fail" -ne 0 ]; then
    echo "  If std::collections grew, raise the ceiling in this file and say so in the commit; if the probe did," >&2
    echo "  see ROADMAP KR-451's record in the git log for what each count measures." >&2
    exit 1
fi

echo "check-probe-volume: PASS ($reg registered <= $REG_CEILING, $req asked <= $REQ_CEILING, $scans body scans for $types probed types)"
