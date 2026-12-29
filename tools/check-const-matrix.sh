#!/bin/sh
# check-const-matrix.sh — `const` is deep at every position, for every type of value, through every operation.
#
# WHAT THIS GUARDS. SPEC, *Immutability*: "neither the binding nor anything reached through it may be mutated".
# That is one sentence over a product: where the `const` is written (a local, a parameter, a `const fn`'s `this`,
# an element of a `const ref` list, …), what it holds (a value, a list, a `Shared`, a `Weak`, a type that keeps a
# handle behind a getter, …) and what is tried on it (an assignment, a call that is not `const`, a copy into a
# local, an argument or an element, `give`, `derefMut()`, …). A fixture proves one cell of that product. Six defects
# were found by filling in the rest (the 2026-12-15 audit, docs/ROADMAP_DETAIL.md `#s2-const-audit`), and each was a
# cell no fixture had: a whole position (the `const` field), a whole type of value (a `Shared` of an immutable
# type), a whole kind of operation (a std member that copies for its caller).
#
# So the product is written down once, in tests/const_matrix/cells.txt, and every cell is checked on every run.
# It reads the compiler from $KAMA like every guard, so it also answers for another build: the cells a change to the
# `const` rules moves are the lines of expected.txt it then reports.
#
# HOW A CELL IS JUDGED. A cell is one small program, and beside it its CONTROL: the same text with the `const`
# taken out. `kama check` answers both.
#
#     the control is refused                 none       the cell tests nothing (the operation is not legal here at all)
#     a write, and the `const` one refused   refused    right
#     a write, and the `const` one accepted  accepted   a HOLE: something is written through a `const` place
#     a read,  and the `const` one accepted  accepted   right
#     a read,  and the `const` one refused   refused    too strict
#
# The default is "a write is refused, a read is accepted". tests/const_matrix/expected.txt lists every cell that
# answers otherwise, with why: an accepted write or a refused read names the open docs/ROADMAP.md row it is filed
# under (or says `right:` and why it is no defect), and a cell with no control says what refuses the control.
#
# IT FAILS BOTH WAYS, which is the point of the list:
#   * a cell that is not listed and does not give the default: a new hole, or a control that stopped compiling
#     (which would otherwise shrink the matrix in silence);
#   * a cell that is listed and no longer gives the listed answer: a hole that closed. Delete its line, so the
#     list never holds a hole that is not there.
# An accepted write filed under a row that ROADMAP.md no longer has fails as well, so no hole is listed unfiled,
# and so does a control said to be refused by a row that is gone, so no reason outlives its defect.
#
# HOW IT RUNS IN SECONDS. One program per cell is what the audit ran: 1,020 programs, 0.2 s each, because every
# program pays for the analysis of what it imports (an empty program checks in 0.05 s; `kama check --each` shares
# the parse and not that, measured 3 min 7 s against about 4). So the cells of one position that are expected to
# give the SAME answer share a program, one cell to a line with its own names:
#
#     <position>.const.refused   every line must be refused: an error is attributed to its cell by its line
#     <position>.const.clean     must check clean
#     <position>.ctl.clean       must check clean
#     <position>.ctl.fail        every line must be refused
#
# No program mixes the two expectations, so an error can never hide a line that should have had one of its own. A
# cell whose program did not answer as expected is checked again ALONE, and only that answer is reported, so a
# failure here is always one program you can run. Measured on 0.9.1176: 1,161 cells in 78 shared programs take
# 30 s, and the same cells alone take 10 minutes and give the same 1,161 answers.
#
#     KAMA_CONST_MATRIX_SOLO=1 sh tools/check-const-matrix.sh     # every cell alone. The proof of the above: run it
#                                                                 # when cells.txt or the grouping changes.
#
# ADDING TO IT. A new position, type of value or operation is a few lines in cells.txt (its header has the format),
# and it multiplies through the rest. Ask what AXIS is missing before trusting a green run: both of the audit's
# blind spots were an axis, not a cell.
#
#     KAMA_CONST_MATRIX_DUMP=/tmp/answers sh tools/check-const-matrix.sh     # every cell's answer, one to a line:
#                                                                            # what the new cells' lines are written from
#     KAMA_CONST_MATRIX_JOBS=12 …                                          # programs at once (default 4, and 1 in ./dev check)
#     KAMA_CONST_MATRIX_KEEP=/tmp/progs …                                  # the shared programs, kept. This guard only
#                                                                            # CHECKS them: build each `*.clean.kama` (with a
#                                                                            # `main` added) to see that what checks, builds
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-const-matrix: $KAMA not built" >&2; exit 1; fi
case "$KAMA" in /*) ;; *) KAMA=$(CDPATH= cd -- "$(dirname -- "$KAMA")" && pwd)/$(basename "$KAMA") ;; esac

DATA="$ROOT/tests/const_matrix"
SOLO="${KAMA_CONST_MATRIX_SOLO:-0}"
DUMP="${KAMA_CONST_MATRIX_DUMP:-}"
JOBS="${KAMA_CONST_MATRIX_JOBS:-${KAMA_BUILD_JOBS:-4}}"   # tools/run-checks.sh sets KAMA_BUILD_JOBS=1: its pool is already wide
[ -z "$DUMP" ] || : >"$DUMP"
tmp=$(mktemp -d)
trap '[ -z "${KAMA_CONST_MATRIX_KEEP:-}" ] || cp -r "$tmp/grp" "$KAMA_CONST_MATRIX_KEEP"; rm -rf "$tmp"' EXIT
mkdir "$tmp/grp" "$tmp/solo"

# ---- 1. write the programs ------------------------------------------------------------------------------------
cat >"$tmp/gen.awk" <<'AWK'
function die(msg) { printf "check-const-matrix: %s:%d: %s\n", FILENAME, FNR, msg >"/dev/stderr"; failed = 1; exit 2 }
function bad(msg) { printf "check-const-matrix: %s\n", msg >"/dev/stderr"; failed = 1 }

# Every `from` in `s` becomes `to`, as text: kama code is full of what a regex and a `&` would read as their own.
function rep(s, from, to,    o, i, n) {
    o = ""; n = length(from)
    while ((i = index(s, from)) > 0) { o = o substr(s, 1, i - 1) to; s = substr(s, i + n) }
    return o s
}
# `{{A|B}}` is A in the `const` program and B in the control; `{{A}}` is A and nothing.
function alt(s, which,    o, i, j, a, k) {
    o = ""
    while ((i = index(s, "{{")) > 0) {
        j = index(substr(s, i + 2), "}}")
        if (j == 0) { bad("a `{{` with no `}}` in: " s); return o s }
        a = substr(s, i + 2, j - 1); k = index(a, "|")
        if (which == 1) a = (k ? substr(a, 1, k - 1) : a)
        else            a = (k ? substr(a, k + 1) : "")
        o = o substr(s, 1, i - 1) a
        s = substr(s, i + j + 3)
    }
    return o s
}
# $0 without its first n words.
function words(n,    s, i) {
    s = $0
    for (i = 0; i < n; i++) sub(/^[ \t]*[^ \t]+/, "", s)
    sub(/^[ \t]+/, "", s)
    return s
}
# What every program of a group starts with: the ONE `import` a file may have, on one line, then the `head` lines.
function prologue(grp) { return "import { " imports ((grp in more) ? ", " more[grp] : "") " };\n" head }
function put(grp, prog, line) {
    if (!(prog in count)) { progs[++nprog] = prog; progof[prog] = grp }
    body[prog] = body[prog] line "\n"
    return nhead + 1 + (++count[prog])
}
function emit(name, kind, grp, text, grouped,    n, w, dflt, hasctl, c, t, f, cp, cl, tp, tl) {
    if (kind != "write" && kind != "read") { bad("the cell `" name "` is neither a `write` nor a `read`"); return }
    if (name in kindof) { bad("the cell `" name "` is written twice"); return }
    kindof[name] = kind
    n = ++ncell
    text = rep(text, "{N}", n)
    hasctl = (index(text, "{{") > 0)
    ctlof[name] = hasctl
    dflt = (kind == "write" ? "refused" : "accepted")
    w = (name in want) ? want[name] : dflt
    c = alt(text, 1); t = alt(text, 2)
    f = out "/solo/" n ".const.kama"; printf "%s%s\n%s", prologue(grp), c, (grouped ? MAIN : "") >f; close(f)
    if (hasctl) { f = out "/solo/" n ".ctl.kama"; printf "%s%s\n%s", prologue(grp), t, (grouped ? MAIN : "") >f; close(f) }
    cp = "-"; cl = 0; tp = "-"; tl = 0
    if (grouped && w == "none") { tp = grp ".ctl.fail"; tl = put(grp, tp, t) }
    else if (grouped) {
        cp = grp ".const." (w == "refused" ? "refused" : "clean"); cl = put(grp, cp, c)
        if (hasctl) { tp = grp ".ctl.clean"; tl = put(grp, tp, t) }
    }
    used[grp] = 1
    printf "%d %s %s %s %s %d %s %d %s\n", n, name, kind, w, cp, cl, tp, tl, ((name in why) ? why[name] : "-") >(out "/index")
}

BEGIN { MAIN = "fn uint8 main() { return 0; }\n" }

phase == "rows" { if ($1 == "|" && $2 ~ /^KR-[0-9]+$/) row[$2] = 1; next }

phase == "want" {
    if ($0 ~ /^[ \t]*(#|$)/) next
    if ($2 != "refused" && $2 != "accepted" && $2 != "none") die("the answer is `refused`, `accepted` or `none`, not `" $2 "`")
    if ($1 in want) die("`" $1 "` is listed twice")
    want[$1] = $2; why[$1] = words(2); wline[$1] = FNR
    if (why[$1] == "") die("`" $1 "` is listed with no reason")
    next
}

phase == "cells" {
    if ($0 ~ /^[ \t]*(#|$)/) next
    k = $1
    if (k == "head")  { if (ncell) die("a `head` line after the first cell"); head = head words(1) "\n"; nhead++; next }
    if (k == "import") { if (grp in used) die("an `import` after the first cell of its group")
                        for (i = 2; i <= NF; i++) {
                            if (grp == "") imports = imports (imports == "" ? "" : ", ") $i
                            else { m = ((grp in more) ? more[grp] ", " : ""); more[grp] = m $i }   # `m` first: an awk may make `more[grp]` before it reads the right side
                        }
                        next }
    if (k == "leaf")  { if (NF != 4) die("`leaf <name> <type> <initializer>`, none with a space in it")
                        leaf[++nleaf] = $2; ltype[$2] = $3; linit[$2] = $4; next }
    if (k == "op")    { if (!($2 in ltype)) die("no `leaf " $2 "` above this `op`")
                        i = ++nop[$2]; opname[$2, i] = $3; opkind[$2, i] = $4; opcode[$2, i] = words(4); next }
    if (k == "pos")   { cur = $2; pos[++npos] = cur; next }
    if (k == "place" || k == "source" || k == "decl" || k == "drive") {
                        if (cur == "") die("`" k "` outside a `pos`"); part[cur, k] = words(1); next }
    if (k == "only")  { if (cur == "") die("`only` outside a `pos`"); for (i = 2; i <= NF; i++) only[cur, $i] = 1; narrowed[cur] = 1; next }
    if (k == "group") { grp = $2; cur = ""; next }
    if (k == "cell")  { if (grp == "") die("a `cell` before any `group`"); emit($2, $3, grp, words(3), 1); next }
    if (k == "alone") { emit($2, $3, "", words(3), 0); next }
    die("`" k "` starts no line of this file")
}

END {
    if (failed) exit 2
    # The matrix: every position, every type of value it takes, every operation on it. An operation that names
    # `{S}`, a read-only source of `{T}`s, exists only at a position that has one.
    for (p = 1; p <= npos; p++) {
        ps = pos[p]
        if (!((ps, "place") in part) || !((ps, "decl") in part) || !((ps, "drive") in part)) { bad("`pos " ps "` lacks a `place`, a `decl` or a `drive`"); continue }
        for (l = 1; l <= nleaf; l++) {
            lf = leaf[l]
            if ((ps in narrowed) && !((ps, lf) in only)) continue
            for (o = 1; o <= nop[lf]; o++) {
                code = opcode[lf, o]
                if (index(code, "{S}") && !((ps, "source") in part)) continue
                text = part[ps, "decl"] " fn int32 drive{N}() { " part[ps, "drive"] " return 0; }"
                text = rep(text, "{OP}", code)
                text = rep(text, "{R}", part[ps, "place"])
                if ((ps, "source") in part) text = rep(text, "{S}", part[ps, "source"])
                text = rep(text, "{T}", ltype[lf]); text = rep(text, "{I}", linit[lf])
                emit(ps "." lf "." opname[lf, o], opkind[lf, o], ps, text, 1)
            }
        }
    }
    # expected.txt, held to the cells: no line for a cell that is gone, none that restates the default, no control
    # listed as failing where there is none, and no accepted write that is not a row of ROADMAP.md.
    for (name in want) {
        at = "tests/const_matrix/expected.txt:" wline[name] ": `" name "`"
        if (!(name in kindof)) { bad(at " is no cell of cells.txt. Delete the line."); continue }
        dflt = (kindof[name] == "write" ? "refused" : "accepted")
        if (want[name] == dflt) { bad(at " is listed with the answer every " kindof[name] " has. Delete the line."); continue }
        split(why[name], w1, " ")
        if (want[name] == "none") {
            # A control that a filed defect refuses names the row, `KR-<n>:`. When the row ships, either the control
            # compiles (reported below, by its answer) or something else refuses it, and then this reason is stale.
            r = w1[1]; sub(/:$/, "", r)
            if (!ctlof[name]) bad(at " has no control to be refused.")
            else if (r ~ /^KR-[0-9]+$/ && !(r in row)) bad(at " says " r " refuses its control, which is not a row of docs/ROADMAP.md. If the control is still refused, say what refuses it now.")
            continue
        }
        if (w1[1] == "right:") continue
        if (w1[1] !~ /^KR-[0-9]+$/) bad(at " must give the docs/ROADMAP.md row it is filed under (`KR-<n>`), or `right:` and why it is no defect.")
        else if (!(w1[1] in row)) bad(at " is filed under " w1[1] ", which is not a row of docs/ROADMAP.md. A closed row's cells answer the default: delete the line. A hole with no row is filed first.")
    }
    for (i = 1; i <= nprog; i++) { f = out "/grp/" progs[i] ".kama"; printf "%s%s%s", prologue(progof[progs[i]]), body[progs[i]], MAIN >f; close(f) }
    print nhead + 1 >(out "/nhead")
    if (failed) exit 2
}
AWK
awk -v out="$tmp" -f "$tmp/gen.awk" phase=rows "$ROOT/docs/ROADMAP.md" phase=want "$DATA/expected.txt" \
    phase=cells "$DATA/cells.txt" || { echo "check-const-matrix: FAIL — tests/const_matrix/ does not read (above)" >&2; exit 1; }
nhead=$(cat "$tmp/nhead")

# ---- 2. check the shared programs -----------------------------------------------------------------------------
# From inside the directory, by a relative name: a diagnostic then starts with the name this script gave, on every
# host (msys2 rewrites an absolute path on its way to a native program).
cat >"$tmp/check.sh" <<'SH'
rc=0; cd "$1" && { "$KAMA" check "$2.kama" >"$2.log" 2>&1 || rc=$?; echo "$rc" >"$2.rc"; }
SH
export KAMA
checkall() { xargs -n 1 -P "$JOBS" sh "$tmp/check.sh" "$1"; }   # the programs of directory $1 named on stdin, each with its log and status
nprog=0
if [ "$SOLO" != 1 ]; then
    for f in "$tmp"/grp/*.kama; do basename "$f" .kama; done >"$tmp/progs"
    nprog=$(($(wc -l <"$tmp/progs")))
    checkall "$tmp/grp" <"$tmp/progs"
fi

# ---- 3. each cell's answer from its programs, `?` where they did not settle it ---------------------------------
cat >"$tmp/read.awk" <<'AWK'
# A program that checks clean answers for all its lines. One that is refused answers for a line only if every
# error it counted was placed on a line of this program: then a line with an error is refused, and a line
# without one is asked again alone.
function load(prog,    f, l, rc, n, cnt, a, pre) {
    if (prog in seen) return
    seen[prog] = 1; clean[prog] = 0; sure[prog] = 0
    f = dir "/" prog ".rc"; rc = -1
    if ((getline l <f) > 0) rc = l + 0
    close(f)
    if (rc == 0) { clean[prog] = 1; return }
    if (rc != 1) return
    f = dir "/" prog ".log"; n = 0; cnt = -1; pre = prog ".kama:"
    while ((getline l <f) > 0) {
        if (index(l, pre) == 1 && match(l, /^[^:]+:[0-9]+:[0-9]+: (error|Parse error)/)) {
            split(substr(l, length(pre) + 1), a, ":"); err[prog, a[1] + 0] = 1; n++
        } else if (match(l, /FAILED \([0-9]+ error/)) cnt = substr(l, RSTART + 8) + 0
    }
    close(f)
    sure[prog] = (cnt == n)
}
function refusedline(prog, line) { load(prog); return (!clean[prog] && sure[prog] && ((prog, line) in err)) }
function cleanprog(prog) { load(prog); return clean[prog] }
{
    n = $1; name = $2; kind = $3; want = $4; cp = $5; cl = $6; tp = $7; tl = $8
    why = $9; for (i = 10; i <= NF; i++) why = why " " $i
    got = "?"
    if (solo != 1 && want == "none") { if (tp != "-" && refusedline(tp, tl)) got = "none" }
    else if (solo != 1 && cp != "-" && (tp == "-" || cleanprog(tp))) {
        if (want == "refused") { if (refusedline(cp, cl)) got = "refused" }
        else if (cleanprog(cp)) got = "accepted"
    }
    print n, name, kind, want, got, why
}
AWK
awk -v dir="$tmp/grp" -v solo="$SOLO" -f "$tmp/read.awk" "$tmp/index" >"$tmp/table"

# ---- 4. a cell that is not settled, or not as expected, is checked alone; that answer is the one reported -------
while read -r n name kind want got why; do
    [ "$got" != "$want" ] || continue
    echo "$n.const"; [ ! -f "$tmp/solo/$n.ctl.kama" ] || echo "$n.ctl"
done <"$tmp/table" >"$tmp/again"
[ ! -s "$tmp/again" ] || checkall "$tmp/solo" <"$tmp/again"
alone() {
    _c=$(cat "$tmp/solo/$1.const.rc")
    _t=0; [ ! -f "$tmp/solo/$1.ctl.kama" ] || _t=$(cat "$tmp/solo/$1.ctl.rc")
    if [ "$_c" -gt 1 ] || [ "$_t" -gt 1 ]; then echo crashed
    elif [ "$_t" = 1 ]; then echo none
    elif [ "$_c" = 1 ]; then echo refused
    else echo accepted; fi
}
show() {    # the cell's own line of its program, and what the compiler said to it
    echo "        $2: $(sed -n "$((nhead + 1))p" "$tmp/solo/$1.$2.kama")" >&2
    grep -E '(error|FAILED)' "$tmp/solo/$1.$2.log" 2>/dev/null | head -2 | cut -c1-300 | sed 's/^/          /' >&2 || true
}

fail=0; cells=0; nalone=0
w_refused=0; w_accepted=0; r_accepted=0; r_refused=0; nocontrol=0
while read -r n name kind want got why; do
    cells=$((cells + 1))
    if [ "$got" != "$want" ]; then got=$(alone "$n"); nalone=$((nalone + 1)); fi
    [ -z "$DUMP" ] || echo "$name $kind $got" >>"$DUMP"
    if [ "$got" = "$want" ]; then
        case "$kind:$got" in
            write:refused)  w_refused=$((w_refused + 1)) ;;
            write:accepted) w_accepted=$((w_accepted + 1)) ;;
            read:accepted)  r_accepted=$((r_accepted + 1)) ;;
            read:refused)   r_refused=$((r_refused + 1)) ;;
            *)              nocontrol=$((nocontrol + 1)) ;;
        esac
        continue
    fi
    fail=1
    case "$kind:$want:$got" in
        *:crashed)              msg="the compiler did not answer (an exit status above 1)" ;;
        write:refused:accepted) msg="a write through a \`const\` place is ACCEPTED and nothing lists it. A new hole: file it under DEFECTS in docs/ROADMAP.md, then list it in tests/const_matrix/expected.txt under that row" ;;
        read:accepted:refused)  msg="a read through a \`const\` place is REFUSED and nothing lists it. Too strict, or the cell is wrong" ;;
        *:none:*)               msg="listed as having no control ($why), and its control now compiles, so the cell counts: it is $got. Delete its line, or list that answer" ;;
        *:none)                 msg="its control is refused, so the cell tests nothing. Mend the control, or list the cell as \`none\` and say what refuses it" ;;
        write:accepted:refused) msg="listed as accepted ($why) and now REFUSED. Delete its line" ;;
        read:refused:accepted)  msg="listed as refused ($why) and now ACCEPTED. Delete its line" ;;
        *)                      msg="expected $want, got $got" ;;
    esac
    echo "  FAIL: $name ($kind): $msg." >&2
    show "$n" const
    if [ "$got" = none ] || [ "$want" = none ]; then show "$n" ctl; fi
done <"$tmp/table"

if [ "$fail" != 0 ]; then
    echo "check-const-matrix: FAILED — the cells are tests/const_matrix/cells.txt, the listed answers tests/const_matrix/expected.txt" >&2
    exit 1
fi
echo "check-const-matrix: OK ($cells cells: $w_refused writes refused, $r_accepted reads accepted; listed: $w_accepted writes accepted, $r_refused reads refused, $nocontrol with no control; $nprog shared programs, $nalone cells alone)"
