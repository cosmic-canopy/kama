#!/bin/sh
# check-const-chains.sh — no chain of steps lets a function lent only `const` change the object it was lent.
#
# WHAT THIS GUARDS. SPEC, *Immutability*: "neither the binding nor anything reached through it may be mutated".
# tools/check-const-matrix.sh holds that one step deep, cell by cell, each judged against a list of what it should
# answer. Its three misses were each a COMBINATION of known pieces nobody had listed (an immutable type behind a
# `Shared`; a by-value `foreach` through a view; a generic's `const fn` with a second read-only source). This guard
# writes the combinations itself and judges each one by RUNNING it, so it needs no list of right answers and no step
# labelled a read or a write (docs/ROADMAP_DETAIL.md `#s2-const-where-it-stands`, *The generator*).
#
# A CHAIN, from tests/const_chains/steps.txt: `main` makes an object and keeps its own handle to it (the TARGET),
# puts a copy into carriers (WRAPs: a list, an `Optional`, a holder, …), and lends the carrier to a function through
# one BOUND, the only `const` on the way in (a `const ref` parameter, a `const fn`'s `this`, a `const` field, …). The
# function takes it through MOVEs (an index, a getter, a generic call, `foreach`, a copy, `match`, a new list, …) and
# ends in a SINK, anything that may change the target. Every combination is written, up to a bound.
#
# HOW A CHAIN IS JUDGED. What the compiler refuses tests nothing and is dropped. What it accepts is built and run:
# `main` reads the target through its own handle before the call and after it. The function could reach the target
# only through a `const`, so if it changed, `const` was written through: a HOLE. A sink that lands on a copy leaves
# the target as it was, which is why no step needs to be called a write.
#
# WHAT IS REPORTED is the MINIMAL holes: a hole none of whose steps can be left out, i.e. no shorter hole's steps are
# a subsequence of its own. tests/const_chains/holes.txt lists each minimal hole the compiler has today under the
# docs/ROADMAP.md row it is filed in. It fails both ways, as the matrix's expected.txt does:
#   * a minimal hole that is not listed: a new hole. File it, port it to the matrix (the line printed is a cell for
#     tests/const_matrix/cells.txt), and list it here;
#   * a listed hole that no longer is one, or no longer minimal: delete its line;
#   * a listed hole whose row has left docs/ROADMAP.md.
# A chain the compiler accepts and the C compiler refuses (`built-not`), or that crashes the compiler or the program
# (`crashed`), is a defect too, found the same way and listed the same way.
#
# HOW IT RUNS. Chains share programs, one to a line, and every top-level name a step declares carries the chain's
# number, so an error is reported on its chain's line. The lines `kama check` refuses are dropped and the program is
# checked again; a group whose errors cannot be placed is halved. A clean program is built and run once and each chain
# prints `hole` or `same`; a program that does not answer for every chain has its chains run alone. Groups run in
# parallel. KAMA_CONST_CHAINS_SOLO=1 runs every chain alone and must give the same answers, the proof of the grouping
# (as in the matrix): run it when steps.txt or the grouping changes.
#
#     KAMA_CONST_CHAINS_MOVES=3 sh tools/check-const-chains.sh   # deeper (default 2 moves after the bound: 23,711
#                                                                 # chains, which hold each of the matrix's three misses)
#     KAMA_CONST_CHAINS_WRAPS=1 …                                 # shallower carriers (default 2)
#     KAMA_CONST_CHAINS_SOLO=1 …                                  # every chain alone: the proof of the grouping
#     KAMA_CONST_CHAINS_DUMP=/tmp/answers …                       # every chain's answer, refused/same/hole: what
#                                                                 # two compilers are compared with
#     KAMA_CONST_CHAINS_JOBS=16 …                                 # groups at once (default 4, and 1 in ./dev check)
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-const-chains: $KAMA not built" >&2; exit 1; fi
case "$KAMA" in /*) ;; *) KAMA=$(CDPATH= cd -- "$(dirname -- "$KAMA")" && pwd)/$(basename "$KAMA") ;; esac
export KAMA

DATA="$ROOT/tests/const_chains"
MOVES="${KAMA_CONST_CHAINS_MOVES:-2}"
WRAPS="${KAMA_CONST_CHAINS_WRAPS:-2}"
SOLO="${KAMA_CONST_CHAINS_SOLO:-0}"
DUMP="${KAMA_CONST_CHAINS_DUMP:-}"
JOBS="${KAMA_CONST_CHAINS_JOBS:-${KAMA_BUILD_JOBS:-4}}"   # tools/run-checks.sh sets KAMA_BUILD_JOBS=1: its pool is already wide
GROUP=250     # check time grows faster than the program: 500 chains check in 2 s, 2,000 in 15 (measured 2026-12-17)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/g"

# ---- 1. write every chain -------------------------------------------------------------------------------------
# $tmp/prologue: the import and the `head` lines. $tmp/chains: `<n> TAB <name> TAB <line>`, the line a chain is in a
# program. $tmp/cells: `<name> TAB <cell>`, the same chain as a matrix cell (its `const` marked `{{…|…}}`, `{N}` kept).
cat >"$tmp/gen.awk" <<'AWK'
function die(msg) { printf "check-const-chains: %s:%d: %s\n", FILENAME, FNR, msg >"/dev/stderr"; failed = 1; exit 2 }
function rep(s, from, to,    o, i, n) {
    o = ""; n = length(from)
    while ((i = index(s, from)) > 0) { o = o substr(s, 1, i - 1) to; s = substr(s, i + n) }
    return o s
}
function alt(s, which,    o, i, j, a, k) {
    o = ""
    while ((i = index(s, "{{")) > 0) {
        j = index(substr(s, i + 2), "}}")
        if (j == 0) die("a `{{` with no `}}`")
        a = substr(s, i + 2, j - 1); k = index(a, "|")
        if (which == 1) a = (k ? substr(a, 1, k - 1) : a)
        else            a = (k ? substr(a, k + 1) : "")
        o = o substr(s, 1, i - 1) a
        s = substr(s, i + j + 3)
    }
    return o s
}
# What follows the line's first `n` fields. A field runs to a blank outside angle brackets, so a type that holds one
# (`View<const {X}>`) is one field.
function words(n,    s, i, k, d, c) {
    s = $0
    for (k = 0; k < n; k++) {
        sub(/^[ \t]+/, "", s); d = 0
        for (i = 1; i <= length(s); i++) {
            c = substr(s, i, 1)
            if ((c == " " || c == "\t") && d == 0) break
            if (c == "<") d++; else if (c == ">") d--
        }
        s = substr(s, i)
    }
    sub(/^[ \t]+/, "", s)
    return s
}
function field(k,    s, i, d, c) {   # the line's `k`th field, read as words reads one
    s = words(k - 1); d = 0
    for (i = 1; i <= length(s); i++) {
        c = substr(s, i, 1)
        if ((c == " " || c == "\t") && d == 0) break
        if (c == "<") d++; else if (c == ">") d--
    }
    return substr(s, 1, i - 1)
}
# Does type `t` match pattern `p`? A pattern holds at most one `{X}`; what it matched is left in MX.
function match_t(p, t,    i, pre, suf) {
    i = index(p, "{X}")
    if (i == 0) { MX = ""; return p == t }
    pre = substr(p, 1, i - 1); suf = substr(p, i + 3)
    if (length(t) <= length(pre) + length(suf)) return 0
    if (substr(t, 1, length(pre)) != pre || substr(t, length(t) - length(suf) + 1) != suf) return 0
    MX = substr(t, length(pre) + 1, length(t) - length(pre) - length(suf))
    return 1
}
function adddecl(d) { if (d != "" && !((d) in hasdecl)) { hasdecl[d] = 1; decls = decls d " " } }

phase == "rows" { if ($1 == "|" && $2 ~ /^KR-[0-9]+$/) row[$2] = 1; next }

phase == "steps" {
    if ($0 ~ /^[ \t]*(#|$)/) next
    k = $1
    if (k == "import") { for (i = 2; i <= NF; i++) imports = imports (imports == "" ? "" : ", ") $i; next }
    if (k == "head")   { head = head words(1) "\n"; nhead++; next }
    if (k == "target") { cur = "t"; tn = ++nt; tname[tn] = $2; ttype[tn] = field(3); next }
    if (k == "make" || k == "value" || k == "watch") { if (cur != "t") die("`" k "` outside a `target`"); tpart[tn, k] = words(1); next }
    if (k == "unsafe") { if (cur != "t") die("`unsafe` outside a `target`"); tunsafe[tn] = 1; next }
    if (k == "wrap")   { cur = "w"; wn = ++nw; wname[wn] = $2; wtype[wn] = field(3); wexpr[wn] = words(3); next }
    if (k == "bound")  { cur = "b"; bn = ++nb; bname[bn] = $2; next }
    if (k == "when" && cur == "w") { wwhen[wn] = words(1); next }
    if (k == "when" || k == "as" || k == "chain" || k == "call" || k == "entry") {
                         if (cur != "b") die("`" k "` outside a `bound`"); bpart[bn, k] = words(1); next }
    if (k == "move")   { cur = "m"; mn = ++nm; mname[mn] = $2; mfrom[mn] = field(3); mto[mn] = field(4); mtext[mn] = words(4); next }
    if (k == "sink")   { cur = "s"; sn = ++ns; sname[sn] = $2; stype[sn] = field(3); stext[sn] = words(3); next }
    if (k == "decl")   { if (cur == "w") wdecl[wn] = wdecl[wn] words(1) " "
                         else if (cur == "m") mdecl[mn] = mdecl[mn] words(1) " "
                         else if (cur == "s") sdecl[sn] = sdecl[sn] words(1) " "
                         else die("`decl` outside a `wrap`, `move` or `sink`")
                         next }
    die("`" k "` starts no line of this file")
}

# One chain is ready: `body` still holds `{REST}`, `e` has type `ty`. Write it once per sink that takes `ty`.
function finish(e, ty, body, path, cdecl,    s, b, line, name, cell, d) {
    for (s = 1; s <= ns; s++) {
        if (!match_t(stype[s], ty)) continue
        name = path "." sname[s]
        b = rep(body, "{REST}", rep(stext[s], "{E}", e))
        d = cdecl; if (sdecl[s] != "" && !(index(d, sdecl[s]))) d = d sdecl[s]
        cell = d rep(CHAIN, "{BODY}", b)
        n = ++nchains
        line = alt(rep(cell, "{N}", n), 1) " " rep(DRIVER, "{N}", n)
        printf "%d\t%s\t%s\n", n, name, line >(out "/chains")
        printf "%s\t%s\n", name, cell >(out "/cells")
    }
}
# Take `e` (type `ty`) through every move that applies, `left` more at most.
function walk(e, ty, body, path, cdecl, depth, left,    m, to, x, v, t2, b2, e2, d2) {
    finish(e, ty, body, path, cdecl)
    if (left == 0) return
    for (m = 1; m <= nm; m++) {
        if (!match_t(mfrom[m], ty)) continue
        x = MX; if (index(mfrom[m], "{X}") == 0) x = ""
        to = rep(mto[m], "{X}", x)
        v = "v" (depth + 1)
        t2 = rep(rep(rep(rep(mtext[m], "{X}", x), "{T}", ty), "{U}", to), "{V}", v)
        t2 = rep(t2, "{E}", e)
        if (index(t2, "{REST}")) { b2 = rep(body, "{REST}", t2); e2 = v }
        else                     { b2 = body; e2 = t2 }
        d2 = cdecl; if (mdecl[m] != "" && !(index(d2, mdecl[m]))) d2 = d2 mdecl[m]
        walk(e2, to, b2, path "." mname[m], d2, depth + 1, left - 1)
    }
}
# Every carrier of the target's value, `left` wraps deep at most; each is lent through every bound that takes it.
function carry(t, ty, ex, path, cdecl, left,    w, b, c, as, x) {
    for (b = 1; b <= nb; b++) {
        x = ""
        if ((b, "when") in bpart) { if (!match_t(bpart[b, "when"], ty)) continue; x = MX }
        as = ((b, "as") in bpart) ? rep(bpart[b, "as"], "{X}", x) : ty
        c = rep(rep(bpart[b, "chain"], "{C}", ty), "{X}", x)
        CHAIN = rep(c, "{UNSAFE}", (t in tunsafe) ? "unsafe " : "")
        DRIVER = ((t in tunsafe) ? "unsafe " : "") "fn void run{N}() { " tpart[t, "make"] " " ty " w{N} = " ex "; int32 r{N} = " \
                 tpart[t, "watch"] "; " alt(bpart[b, "call"], 1) " say(n: {N}, before: r{N}, after: " tpart[t, "watch"] "); }"
        walk(bpart[b, "entry"], as, "{REST}", path "." bname[b], cdecl, 0, moves)
    }
    if (left == 0) return
    for (w = 1; w <= nw; w++) {
        x = ty
        if (w in wwhen) { if (!match_t(wwhen[w], ty)) continue; x = MX }
        carry(t, rep(wtype[w], "{X}", x), rep(rep(wexpr[w], "{X}", x), "{E}", ex), path "." wname[w],
              (wdecl[w] != "" && !index(cdecl, wdecl[w])) ? cdecl wdecl[w] : cdecl, left - 1)
    }
}

phase == "holes" {
    if ($0 ~ /^[ \t]*(#|$)/) next
    if (($1, $2) in listed) die("`" $1 " " $2 "` is listed twice")
    if ($2 != "hole" && $2 != "built-not" && $2 != "crashed") die("the answer is `hole`, `built-not` or `crashed`, not `" $2 "`")
    if ($3 !~ /^KR-[0-9]+$/) die("`" $1 "` must give the docs/ROADMAP.md row it is filed under (`KR-<n>`)")
    listed[$1, $2] = 1
    if (!($3 in row)) { printf "check-const-chains: tests/const_chains/holes.txt:%d: `%s` is filed under %s, which is not a row of docs/ROADMAP.md. A closed row explains nothing: delete the line.\n", FNR, $1, $3 >"/dev/stderr"; failed = 1 }
    printf "%s\t%s\t%s\t%d\n", $1, $2, $3, FNR >(out "/listed")
    next
}

END {
    if (failed) exit 2
    printf "import { %s };\n%s", imports, head >(out "/prologue")
    print nhead + 1 >(out "/nhead")
    for (t = 1; t <= nt; t++) carry(t, ttype[t], tpart[t, "value"], tname[t], "", wraps)
    for (i = 1; i <= nt; i++) print "target", tname[i] >(out "/steps")
    for (i = 1; i <= nw; i++) print "wrap", wname[i] >(out "/steps")
    for (i = 1; i <= nb; i++) print "bound", bname[i] >(out "/steps")
    for (i = 1; i <= nm; i++) print "move", mname[i] >(out "/steps")
    for (i = 1; i <= ns; i++) print "sink", sname[i] >(out "/steps")
}
AWK
: >"$tmp/listed"
awk -v out="$tmp" -v moves="$MOVES" -v wraps="$WRAPS" -f "$tmp/gen.awk" phase=rows "$ROOT/docs/ROADMAP.md" \
    phase=steps "$DATA/steps.txt" phase=holes "$DATA/holes.txt" \
    || { echo "check-const-chains: FAIL — tests/const_chains/ does not read (above)" >&2; exit 1; }
nhead=$(cat "$tmp/nhead")
nchains=$(wc -l <"$tmp/chains" | tr -d ' ')

# ---- 2. each group: settle what the compiler accepts, build it, run it ------------------------------------------
# One script per group, so the groups can run as separate processes. It leaves in <group>.ans one line per chain:
# `<n> refused|same|hole|built-not|crashed`.
cat >"$tmp/group.sh" <<'SH'
set -u
nhead=$1; solo=$2; pro=$3
# Each group in a directory of its own: `kama build` writes the C of every std module it uses beside its `-o`, so two
# builds in one directory at once write over each other's.
dir="$4.d"; mkdir "$dir"; g="$dir/$(basename "$4")"; cp "$4" "$g"
prog() {    # prog LIST NAME: the program of the chains in LIST, then a `main` that runs them in order
    awk -F '\t' -v pro="$pro" 'BEGIN { while ((getline l <pro) > 0) print l }
        { print $3; id[++n] = $1 }
        END { print "fn uint8 main() {"; for (i = 1; i <= n; i++) print "    run" id[i] "();"; print "    return 0;"; print "}" }' "$1" >"$dir/$2.kama"
}
check() {   # check LIST NAME: 0 clean, 1 refused, 2 the compiler did not answer
    prog "$1" "$2"; _rc=0
    ( cd "$dir" && "$KAMA" check "$2.kama" ) >"$dir/$2.log" 2>&1 || _rc=$?
    [ "$_rc" -le 1 ] && return "$_rc"; return 2
}
# The chains of LIST its program's errors are placed on, if every error is placed on a chain's line; else nothing,
# and status 1.
placed() {
    awk -F '\t' -v logf="$dir/$2.log" -v pre="$2.kama:" -v nhead="$nhead" '
        BEGIN { n = 0; cnt = -1
                while ((getline l <logf) > 0) {
                    if (index(l, pre) == 1 && match(l, /^[^:]+:[0-9]+:[0-9]+: (error|Parse error)/)) {
                        split(substr(l, length(pre) + 1), a, ":"); bad[a[1] - nhead] = (index(l, "Parse error") ? "noparse" : "refused"); n++
                    } else if (match(l, /FAILED \([0-9]+ error/)) cnt = substr(l, RSTART + 8) + 0
                }
                if (cnt != n || n == 0) exit 1 }
        { id[NR] = $1 }
        END { for (i in bad) if (i + 0 < 1 || i + 0 > NR) exit 1
              for (i in bad) print id[i], bad[i] }' "$1"
}
settle() {  # settle LIST: append `<n> refused` for each chain the compiler refuses; leave LIST holding the rest
    _l=$1
    while [ -s "$_l" ]; do
        _rc=0; check "$_l" "$(basename "$_l")" || _rc=$?
        [ "$_rc" = 0 ] && return 0
        if [ "$_rc" = 1 ] && placed "$_l" "$(basename "$_l")" >"$_l.bad"; then
            cat "$_l.bad" >>"$g.ans"
            awk -F '\t' 'NR == FNR { split($0, x, " "); b[x[1]] = 1; next } !($1 in b)' "$_l.bad" "$_l" >"$_l.next"; mv "$_l.next" "$_l"
            continue
        fi
        _n=$(wc -l <"$_l" | tr -d ' ')
        if [ "$_n" = 1 ]; then
            if [ "$_rc" = 2 ]; then echo "$(cut -f1 "$_l") crashed" >>"$g.ans"; else echo "$(cut -f1 "$_l") refused" >>"$g.ans"; fi
            : >"$_l"; return 0
        fi
        _h=$((_n / 2))
        head -n "$_h" "$_l" >"$_l.a"; tail -n "+$((_h + 1))" "$_l" >"$_l.b"
        ( settle "$_l.a" ); ( settle "$_l.b" )     # in subshells: settle's names are global to this script
        cat "$_l.a" "$_l.b" >"$_l"
        return 0
    done
}
cplaced() { # cplaced LIST NAME: as `placed`, for what the C compiler said, which names the kama line too
    awk -F '\t' -v logf="$dir/$2.blog" -v me="$2.kama" -v nhead="$nhead" '
        BEGIN { while ((getline l <logf) > 0) {
                    if (!match(l, /:[0-9]+:[0-9]+: error/)) continue
                    f = substr(l, 1, RSTART - 1); split(substr(l, RSTART + 1), a, ":")
                    # the file as the C compiler names it: bare, or after a `/` or (Windows) a `\`
                    if (f == me || (substr(f, length(f) - length(me) + 1) == me && substr(f, length(f) - length(me), 1) ~ /[\/\\]/))
                        bad[a[1] - nhead] = "built-not"
                    else exit 1 } }
        { id[NR] = $1 }
        END { n = 0; for (i in bad) { if (i + 0 < 1 || i + 0 > NR) exit 1; n++ }
              if (n == 0) exit 1
              for (i in bad) print id[i], bad[i] }' "$1"
}
run() {     # run LIST NAME: build the settled chains and run them; print `<n> same|hole` for each that answered.
            # A chain the C compiler refuses is taken out (`built-not`), the rest built again.
    while [ -s "$1" ]; do
        prog "$1" "$2"
        if ( cd "$dir" && "$KAMA" build "$2.kama" -o "$2.bin" ) >"$dir/$2.blog" 2>&1; then
            _b="$dir/$2.bin"; [ -f "$_b" ] || _b="$_b.exe"     # Windows names what it builds `.exe`
            "$_b" 2>/dev/null | awk '$1 == "hole" || $1 == "same" { print $2, $1 }'
            return 0
        fi
        cplaced "$1" "$2" >"$1.cbad" || return 1
        cat "$1.cbad"
        awk -F '\t' 'NR == FNR { split($0, x, " "); b[x[1]] = 1; next } !($1 in b)' "$1.cbad" "$1" >"$1.next"; mv "$1.next" "$1"
    done
    return 0
}
alone() {   # alone N: chain N in a program of its own, from check to run
    awk -F '\t' -v n="$1" '$1 == n' "$g" >"$g.$1"
    _rc=0; check "$g.$1" "$(basename "$g").$1" || _rc=$?
    if [ "$_rc" = 2 ]; then echo "$1 crashed"; return; fi
    if [ "$_rc" = 1 ]; then placed "$g.$1" "$(basename "$g").$1" || echo "$1 refused"; return; fi
    if ! run "$g.$1" "$(basename "$g").$1.r" >"$g.$1.out"; then echo "$1 built-not"; return; fi
    if [ -s "$g.$1.out" ]; then cat "$g.$1.out"; else echo "$1 crashed"; fi
}
: >"$g.ans"
if [ "$solo" = 1 ]; then
    cut -f1 "$g" | while read -r n; do alone "$n" >>"$g.ans"; done
    exit 0
fi
cp "$g" "$g.ok"
settle "$g.ok"
if [ -s "$g.ok" ]; then
    cp "$g.ok" "$g.run"
    if run "$g.run" "$(basename "$g").run" >"$g.out"; then :; else : >"$g.out"; fi
    # what did not answer is asked again alone
    awk 'FILENAME == ARGV[1] { print; seen[$1] = 1; next }
         { split($0, f, "\t"); if (!(f[1] in seen)) print f[1] >"/dev/stderr" }' \
        "$g.out" "$g.ok" >>"$g.ans" 2>"$g.redo"
    while read -r n; do alone "$n" >>"$g.ans"; done <"$g.redo"
fi
SH

split -l "$GROUP" "$tmp/chains" "$tmp/g/c"
ls "$tmp"/g/c* | xargs -n 1 -P "$JOBS" sh "$tmp/group.sh" "$nhead" "$SOLO" "$tmp/prologue"
cat "$tmp"/g/c*.d/c*.ans >"$tmp/answers"

# ---- 3. what the run says -------------------------------------------------------------------------------------
[ -z "$DUMP" ] || awk -F '\t' 'NR == FNR { a[$1] = $2; next } { split($0, f, " "); print a[f[1]], f[2] }' \
    "$tmp/chains" "$tmp/answers" | sort >"$DUMP"

awk -v listedf="$tmp/listed" -v cellsf="$tmp/cells" -v stepsf="$tmp/steps" -v uncoveredf="$tmp/uncovered" -v total="$nchains" -F '\t' '
    function sub_of(a, b,    pa, pb, na, nb, i, j) {   # are the steps of a a subsequence of the steps of b?
        na = split(a, pa, "."); nb = split(b, pb, "."); j = 1
        for (i = 1; i <= nb && j <= na; i++) if (pa[j] == pb[i]) j++
        return j > na
    }
    function glob(p, i, n, h, j, nh) {               # does pattern step p[i..] match chain step h[j..]? `*`: any run
        if (i > n) return j > nh
        if (p[i] == "*") { for (; j <= nh + 1; j++) if (glob(p, i + 1, n, h, j, nh)) return 1; return 0 }
        return j <= nh && p[i] == h[j] && glob(p, i + 1, n, h, j + 1, nh)
    }
    function explains(pat, chain,    p, h, n, nh) { n = split(pat, p, "."); nh = split(chain, h, "."); return glob(p, 1, n, h, 1, nh) }
    NR == FNR { name[$1] = $2; next }
    { split($0, f, " "); ans[f[1]] = f[2]; cnt[f[2]]++ }
    END {
        while ((getline l <cellsf) > 0) { i = index(l, "\t"); cell[substr(l, 1, i - 1)] = substr(l, i + 1) }
        # The findings, of each kind: shortest first, each kept only if no kept one of its kind is a subsequence of it.
        for (n in ans) if (ans[n] == "hole" || ans[n] == "built-not" || ans[n] == "crashed") { h = name[n]; k = split(h, z, "."); byk[k] = byk[k] h " " ans[n] "\n" }
        for (k = 1; k <= 40; k++) {
            m = split(byk[k], hs, "\n")
            for (i = 1; i <= m; i++) {
                if (hs[i] == "") continue
                split(hs[i], hk, " "); cover = 0
                for (j = 1; j <= nmin; j++) if (kind[j] == hk[2] && sub_of(mins[j], hk[1])) { cover = 1; break }
                if (!cover) { mins[++nmin] = hk[1]; kind[nmin] = hk[2] }
            }
        }
        for (n in ans) if (ans[n] == "noparse") {
            printf "  FAIL: %s: it does not parse: a template in steps.txt is wrong.\n        %s\n", name[n], cell[name[n]]; bad = 1 }
        # A step no accepted chain uses is asked of its controls next: its template may be wrong.
        for (n in ans) if (ans[n] != "refused" && ans[n] != "noparse") { k = split(name[n], z, "."); for (i = 1; i <= k; i++) used[z[i]] = 1 }
        while ((getline l <stepsf) > 0) { split(l, z, " "); if (!(z[2] in used)) print l >uncoveredf }
        # Every minimal finding is explained by a line of holes.txt, and every line explains one.
        np = 0; while ((getline l <listedf) > 0) { np++; split(l, x, "\t"); pat[np] = x[1]; pk[np] = x[2]; prow[np] = x[3]; pline[np] = x[4] }
        for (j = 1; j <= nmin; j++) {
            for (q = 1; q <= np; q++) if (pk[q] == kind[j] && explains(pat[q], mins[j])) { hits[q]++; break }
            if (q <= np) continue
            if (kind[j] == "hole") printf "  FAIL: %s: an object lent only `const` CHANGED, and no line of tests/const_chains/holes.txt explains it. File it under DEFECTS in docs/ROADMAP.md, list it, and port it to the matrix:\n        cell gen.%s write %s\n", mins[j], mins[j], cell[mins[j]]
            else if (kind[j] == "crashed") printf "  FAIL: %s: the compiler or the program crashes, and no line of tests/const_chains/holes.txt explains it:\n        %s\n", mins[j], cell[mins[j]]
            else printf "  FAIL: %s: the compiler accepts it and the C compiler refuses it, and no line of tests/const_chains/holes.txt explains it:\n        %s\n", mins[j], cell[mins[j]]
            bad = 1; unexplained++
        }
        # A line that explains nothing is stale only if chains of its shape were run: a pattern no chain written at
        # this bound matches (one that needs 3 moves, under the default 2) is not reached, and not judged.
        for (q = 1; q <= np; q++) if (!hits[q]) {
            reached = 0; for (n in name) if (explains(pat[q], name[n])) { reached = 1; break }
            if (!reached) { unreached++; continue }
            printf "  FAIL: tests/const_chains/holes.txt:%d: `%s %s` (%s) explains no chain any more. Delete the line.\n", pline[q], pat[q], pk[q], prow[q]; bad = 1 }
        printf "%d %d %d %d %d %d %d %d\n", total, cnt["refused"], cnt["same"], cnt["hole"], cnt["built-not"], cnt["crashed"] + 0, nmin, unreached + 0 >"/dev/stderr"
        exit bad
    }' "$tmp/chains" "$tmp/answers" 2>"$tmp/sum" && ok=1 || ok=0
read -r total refused same holes builtnot crashed minimal unreached <"$tmp/sum"

# A step in no chain the compiler accepts is refused wherever `const` is, which may be right (a call that is not a
# `const fn`). Its CONTROLS settle it: the same chains with the `const` taken out. If one of a few checks clean, the
# template is sound; if none does, the step tests nothing. They are taken one per bound: a bound's control can be
# refused for its own reason (`const ref`'s is a `ref` parameter, which may not name a handle), and the first chains
# of a step all share the first bound, so the first five said "tests nothing" of a step every other bound accepts.
if [ -s "$tmp/uncovered" ]; then
    mkdir "$tmp/ctl"
    bounds=$(awk '$1 == "bound" { printf "%s ", $2 }' "$DATA/steps.txt")
    while read -r kind step; do
        awk -F '\t' -v s="$step" -v pro="$tmp/prologue" -v bounds="$bounds" '
            BEGIN { nb = split(bounds, bl, " "); for (i = 1; i <= nb; i++) isb[bl[i]] = 1 }
            '"$(sed -n '/^function alt(/,/^}/p' "$tmp/gen.awk")"'
            function die(m) { exit 2 }
            function rep(s, from, to,    o, i, n) {
                o = ""; n = length(from)
                while ((i = index(s, from)) > 0) { o = o substr(s, 1, i - 1) to; s = substr(s, i + n) }
                return o s
            }
            { if (!index("." $1 ".", "." s ".")) next
              k = split($1, part, "."); bd = ""   # the first: a move may share the name of a bound (`view`), and follows it
              for (i = 1; i <= k && bd == ""; i++) if (part[i] in isb) bd = part[i]
              if (bd in took) next
              took[bd] = 1
              { f = out "/" (++n) ".kama"
                  while ((getline l <pro) > 0) print l >f; close(pro)
                  print alt(rep($2, "{N}", 1), 2) >f; print "fn uint8 main() { return 0; }" >f; close(f) } }' \
            out="$tmp/ctl" "$tmp/cells"
        sound=0
        for f in "$tmp"/ctl/*.kama; do
            [ -f "$f" ] || continue
            if ( cd "$tmp/ctl" && "$KAMA" check "$(basename "$f")" ) >/dev/null 2>&1; then sound=1; break; fi
        done
        rm -f "$tmp"/ctl/*.kama
        if [ "$sound" = 0 ]; then
            echo "  FAIL: the $kind \`$step\` of tests/const_chains/steps.txt is in no chain the compiler accepts, and the controls tried are refused too: it tests nothing. Mend its template." >&2
            ok=0
        fi
    done <"$tmp/uncovered"
fi
got=$(wc -l <"$tmp/answers" | tr -d ' ')
if [ "$got" != "$total" ]; then echo "check-const-chains: FAIL — $total chains written and $got answered" >&2; ok=0; fi
if [ "$ok" != 1 ]; then
    echo "check-const-chains: FAILED — the steps are tests/const_chains/steps.txt, the known holes tests/const_chains/holes.txt" >&2
    exit 1
fi
echo "check-const-chains: OK ($total chains of up to $WRAPS wraps and $MOVES moves: $refused refused, $same ran and left the object as it was, $holes changed it, $builtnot the C compiler refused, $crashed crashed; $minimal minimal, each explained by tests/const_chains/holes.txt under its row; $unreached of its lines need a deeper run)"
