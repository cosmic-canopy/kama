#!/bin/sh
# check-query.sh — LSP query-index guard (M0 T4/T5). Drives the `kama query` debug harness over a stable
# fixture and asserts the semantic query surface the LSP server (M1) is built on:
#   1. documentSymbols — the outline lists every USER decl with its accurate name position + kind, and
#      NOTHING from the prelude/std (namespace-ownership filtering).
#   2. definitionAt — go-to-definition on a signature type reference replays name resolution at the cursor
#      and lands on the type's declaration.
#   3. typeAtPosition — hover returns "<kind> <name>" for a decl name and a resolved type reference.
#   4. referencesAt (M3) — find-references lists every use of a symbol INCLUDING body use-sites, and a
#      cursor on a use returns the same set as a cursor on the declaration.
# Positions are tied to tests/query/shapes.kama; edit both together. Fails (exit 1) with a diagnostic.
# Run standalone or from run_tests.sh.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
FIXTURE="$ROOT/tests/query/shapes.kama"

if [ ! -x "$KAMA" ]; then echo "check-query: $KAMA not built" >&2; exit 1; fi
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

fail=0
tmp=$(mktemp -d); trap 'kama_rm_tree "$tmp"' EXIT

# runq <flags>: `kama query $FIXTURE <flags>`, ONCE per distinct (fixture, flags) pair.
#
# This guard is the most expensive one in the tree by a wide margin, and after the guards were
# parallelized it IS the guard block — everything else finishes inside its runtime. The reason is that
# every assertion below used to be its own process, and every process re-parses the fixture's entire
# transitive `std` import closure before it can answer anything: ~210ms for the import-heavy fixtures,
# against ~1ms to actually answer the question off the built index.
#
# The assertions ask far fewer questions than they make claims — 233 assertions, 131 distinct queries,
# because several `expect`s (and the `reject`s paired with them) interrogate one output. So memoize it.
# Keyed on fixture + flags; the cksum keeps the filename short and the sanitized prefix keeps it legible.
# Failures are cached too, deliberately: the output IS the result, exit status was already discarded.
qcache=$(mktemp -d); trap 'kama_rm_tree "$tmp" "$qcache"' EXIT
# ⚠️ Sets `_qk` instead of echoing, and that is about cost, not style: both callers wrapped this in `$(…)`,
# so naming a cache file cost a subshell + `cksum` + `tr` — three processes — on each of 236 assertions
# and ~131 preload writes, INCLUDING every cache hit. Setting a variable removes the subshell; `set --`
# removes the `tr`. `cksum` prints "<checksum> <bytes>", and the old `tr -cd '0-9'` concatenated both
# numbers, so "$1$2" is byte-for-byte the same key. `set --` inside a function rebinds only that
# function's positionals, so the caller's "$1" is untouched. (docs/platforms/windows.md § The suite's wall clock.)
qkey_into() {
    set -- $(printf '%s|%s' "$1" "$2" | cksum)
    _qk="$1$2"
}

# The SCOPE operand for a fixture, replacing the deleted `--project` flag. `kama query` is
# target-addressed: a manifest operand says which scope to search and the .kama file stays the thing
# being asked about, so the two compose (§2g.35). This walks up for the scope the flag used to infer —
# a workspace file if one is above (which is what lets the mono assertions reach a SIBLING member, a
# scope `--project` could never express) else the nearest project manifest.
#
# `--project` survives below only as this guard's own shorthand for "ask at project scope"; it is
# translated here and never reaches the compiler.
# ⚠️ `dirname` is pure string manipulation, and this walks to the root, so `$(dirname)` INSIDE THE LOOP
# cost ~10 forks per call across 49 `--project` assertions. msys2 emulates `fork`: measured idle on this
# box a `$(dirname …)` is ~49.6 ms against ~0.5 ms for `${p%/*}`. (docs/platforms/windows.md § The suite's wall clock.)
#
# ⚠️ `${_d%/*}` is NOT dirname, and substituting it naively hangs this loop: on a path with no slash it
# returns the input UNCHANGED, so the `!= "."` condition never trips and it spins forever; on "/a" it
# returns "" rather than "/". Both cases are handled here, which is the whole reason this is a function
# rather than an inline expansion.
_dirname_into_d() {
    case $1 in
        */*) _d=${1%/*}; [ -n "$_d" ] || _d=/ ;;
        *)   _d=. ;;
    esac
}
scope_for() {
    _dirname_into_d "$1"; _s=""
    while [ "$_d" != "/" ] && [ "$_d" != "." ]; do
        if [ -f "$_d/kama_workspace.json" ]; then echo "$_d/kama_workspace.json"; return; fi
        if [ -z "$_s" ] && [ -f "$_d/kama.json" ]; then _s="$_d/kama.json"; fi
        _dirname_into_d "$_d"
    done
    echo "$_s"
}

runq() {
    qkey_into "$FIXTURE" "$1"; _f="$qcache/$_qk"
    _a="$1"; _scope=""
    # Position-independent: `expect` accumulates args with a leading space, so a prefix match misses.
    case " $_a " in
        *" --project "*) _a=$(printf '%s' "$_a" | sed 's/ *--project//'); _scope=$(scope_for "$FIXTURE") ;;
    esac
    # shellcheck disable=SC2086
    [ -f "$_f" ] || "$KAMA" query $_scope "$FIXTURE" $_a >"$_f" 2>&1 || true
    cat "$_f"
}

# ---- batch preload -------------------------------------------------------------------------------
# Memoizing collapsed 233 assertions to 131 distinct queries, but 131 queries were still 131 PROCESSES,
# each re-parsing its fixture's whole `std` import closure to answer one question. `kama query` now takes
# many questions per invocation and answers them from ONE analysis, in argv order. Asked per FIXTURE
# instead of per assertion, those 131 analyses become ~15.
#
# The question list is DERIVED FROM THIS FILE rather than written out beside it. A hand-maintained list
# would drift the moment someone added an assertion, and drift here is invisible — the guard would still
# pass, just slowly. The scan is deliberately conservative: anything it cannot read literally (a shell
# variable, a quoted argument, an indented line inside a subshell) is simply left out, and `runq` answers
# it the old way. A miss therefore costs time and never correctness, which is the property that makes
# deriving-by-parsing acceptable at all.
#
# CHECK_QUERY_NO_PRELOAD=1 turns it off, which is how the reconstruction is verified — with it set every
# assertion goes through runq one process at a time, and the guard's output must be byte-identical to a
# preloaded run. That is the only proof that a batched answer is the same answer. Run it after touching
# either side of this:
#
#     sh tools/check-query.sh                     2>&1 | grep -v '^check-query: preloaded' >/tmp/a
#     CHECK_QUERY_NO_PRELOAD=1 sh tools/check-query.sh 2>&1 | grep -v '^check-query: preloaded' >/tmp/b
#     diff /tmp/a /tmp/b        # must be empty (the preloaded-count line is the one expected difference)
preload() {
    [ -z "${CHECK_QUERY_NO_PRELOAD:-}" ] || return 0
    plan="$tmp/preload.plan"
    # fixture \t --project? \t the args string runq would key on \t the args to actually pass
    awk -v root="$ROOT" '
        function emit(  i, toks, n, proj, key, qa) {
            n = split(argsrc, toks, " ")
            if (n == 0 || fixture == "") return
            proj = (toks[1] == "--project") ? 1 : 0
            key = ""; qa = ""
            for (i = 1; i <= n; i++) {
                key = key " " toks[i]
                if (!(i == 1 && proj)) qa = qa (qa == "" ? "" : " ") toks[i]
            }
            if (qa == "") return                       # --project alone is not a question
            printf "%s\t%d\t%s\t%s\n", fixture, proj, key, qa
        }
        # Only column-1 assignments: an indented one is inside a subshell whose value we cannot resolve.
        /^FIXTURE=/ {
            f = $0; sub(/^FIXTURE=/, "", f); gsub(/"/, "", f)
            if (f ~ /\$ROOT/) { sub(/\$ROOT/, root, f); fixture = f }
            else              { fixture = "" }         # e.g. "$dep/..." — unresolvable here
            next
        }
        # Only column-1 assertions, for the same reason.
        /^(expect|reject) / {
            line = $0
            sub(/^(expect|reject)[ \t]+/, "", line)
            i = index(line, " -- ")
            if (i == 0) next
            argsrc = substr(line, 1, i - 1)
            if (argsrc ~ /[$"'"'"'`]/) next            # a substitution or a quoted arg: leave it to runq
            emit()
        }
    ' "$0" | sort -u >"$plan"
    [ -s "$plan" ] || return 0

    # One group per (fixture, --project): --project widens the unit set, so it is a different analysis.
    awk -F'\t' -v d="$tmp/plg_" '
        { g = $1 SUBSEP $2
          if (!(g in n)) { n[g] = ++c; printf "%s\t%s\n", $1, $2 >(d n[g]) }
          printf "%s\t%s\n", $3, $4 >>(d n[g]) }
    ' "$plan"

    for g in "$tmp"/plg_*; do
        [ -f "$g" ] || continue
        pf=$(head -1 "$g" | cut -f1)
        pp=$(head -1 "$g" | cut -f2)
        nq=$(( $(wc -l <"$g") - 1 ))
        [ "$nq" -ge 2 ] || continue                    # one question gains nothing from a batch
        [ -f "$pf" ] || continue
        qargs=$(tail -n +2 "$g" | cut -f2 | tr '\n' ' ')
        pscope=""
        [ "$pp" = 1 ] && pscope=$(scope_for "$pf")
        # shellcheck disable=SC2086
        "$KAMA" query $pscope "$pf" $qargs >"$tmp/plout" 2>&1 || true

        # Split on the `## <question>` delimiter lines. Anything BEFORE the first one is stderr the
        # analysis wrote once (a warning); a solo run would have shown it with every answer, so it is
        # prepended to each chunk — the reconstruction has to match what runq would have cached, not
        # merely resemble it.
        rm -f "$tmp"/plc_* "$tmp/plpre"
        awk -v d="$tmp/plc_" -v pre="$tmp/plpre" '
            /^## / { k++; next }
            { if (k == 0) print >pre; else print >(d k) }
            END { print k >"/dev/stderr" }
        ' "$tmp/plout" 2>"$tmp/plcount"
        [ "$(cat "$tmp/plcount")" = "$nq" ] || continue   # not the shape we expect: leave it to runq

        i=0
        tail -n +2 "$g" | cut -f1 | while IFS= read -r ka; do
            i=$((i + 1)); qkey_into "$pf" "$ka"
            { [ -f "$tmp/plpre" ] && cat "$tmp/plpre"; [ -f "$tmp/plc_$i" ] && cat "$tmp/plc_$i"; } \
                >"$qcache/$_qk" 2>/dev/null || true
        done
    done
}
preload
# Say how much was preloaded. A silent fallback — a changed assertion shape the scan stops recognizing,
# an unreadable "$0" under some runner — would otherwise look exactly like everything working, just slow.
echo "check-query: preloaded $(find "$qcache" -type f | wc -l | tr -d ' ') answers in $(find "$tmp" -name 'plg_*' | wc -l | tr -d ' ') batched analyses"

# expect <flags...> -- <substring>: run `kama query $FIXTURE <flags>` and assert the output contains
# <substring>. $FIXTURE is reassigned partway down for the M3.4 block — the helpers read it at call time.
expect() {
    want=""
    args=""
    seen_sep=0
    for a in "$@"; do
        if [ "$a" = "--" ]; then seen_sep=1; continue; fi
        if [ "$seen_sep" = 1 ]; then want="$a"; else args="$args $a"; fi
    done
    out=$(runq "$args")
    # ⚠️ `case`, not `printf | grep -qF`: two processes per assertion across 236 assertions, for a literal
    # substring test the shell does itself. QUOTING "$want" INSIDE THE PATTERN is what keeps `[`, `*` and
    # `?` literal — unquoted it becomes a glob and the guard starts asserting something else. Equivalent
    # to the grep it replaces because `$want` never contains a newline: a match spanning a line boundary
    # would have to contain one. The failure arm keeps its pipeline — it runs only when already failing.
    # (docs/platforms/windows.md § The suite's wall clock.)
    case $out in
        *"$want"*)
            echo "  ok: query$args ~ '$want'" ;;
        *)
            echo "  FAIL: query$args expected '$want', got:" >&2
            printf '%s\n' "$out" | sed 's/^/      /' >&2
            fail=1 ;;
    esac
}

# reject <flags...> -- <substring>: assert the output does NOT contain <substring> (prelude leakage guard).
reject() {
    want=""; args=""; seen_sep=0
    for a in "$@"; do
        if [ "$a" = "--" ]; then seen_sep=1; continue; fi
        if [ "$seen_sep" = 1 ]; then want="$a"; else args="$args $a"; fi
    done
    out=$(runq "$args")
    # The quoted-pattern rule from `expect` above applies here too — and it matters more on this side:
    # an unquoted glob that failed to match would report a LEAK as clean.
    case $out in
        *"$want"*)
            echo "  FAIL: query$args must NOT contain '$want', got:" >&2
            printf '%s\n' "$out" | sed 's/^/      /' >&2
            fail=1 ;;
        *)
            echo "  ok: query$args !~ '$want'" ;;
    esac
}

echo "check-query: documentSymbols (outline + kinds + accurate name positions)"
expect --symbols -- "6:11 value Point"
expect --symbols -- "11:14 resource Widget"
expect --symbols -- "13:16 ctor Widget.make"
expect --symbols -- "14:20 method Widget.originX"
expect --symbols -- "17:9 function midpoint"
expect --symbols -- "24:9 function main"
# Namespace-ownership filter: Optional/Result/Owned/Shared (prelude + std::memory) never leak into a
# user file's outline.
reject --symbols -- "Optional"
reject --symbols -- "Owned"

echo "check-query: definitionAt (go-to-definition, resolution replay)"
expect --def 17:3  -- "shapes.kama:6:11"    # 'Point' return type of midpoint -> Point decl
expect --def 17:22 -- "shapes.kama:6:11"    # 'Point' param type of midpoint  -> Point decl
expect --def 6:11  -- "shapes.kama:6:11"    # cursor ON the Point decl name    -> itself
expect --def 13:26 -- "shapes.kama:6:11"    # 'Point' ctor param type          -> Point decl

echo "check-query: typeAtPosition (hover)"
expect --type 17:22 -- "value Point"        # a Point type reference
expect --type 11:14 -- "resource Widget"    # the Widget decl name
expect --type 17:9  -- "function midpoint"  # a function decl name
# M3: hover/def now reach BODY use-sites too (they are indexed positions like any other).
expect --type 18:5  -- "value Point"        # 'Point m' inside midpoint's body
expect --def  25:5  -- "shapes.kama:6:11"   # 'Point p' inside main's body -> Point decl

echo "check-query: referencesAt (find-references, incl. body use-sites)"
# Every Point spelling: the decl, the Widget field + ctor param, midpoint's return + 2 params, and the
# two BODY declarations (18:5, 25:5) that only the M3 reference index can see.
expect --refs 6:11 -- "shapes.kama:6:11"    # includeDecl -> the declaration itself
expect --refs 6:11 -- "shapes.kama:12:4"    # 'Point origin' field type
expect --refs 6:11 -- "shapes.kama:13:21"   # 'Point at' ctor param
expect --refs 6:11 -- "shapes.kama:17:3"    # midpoint's return type
expect --refs 6:11 -- "shapes.kama:18:4"    # BODY: 'Point m;' in midpoint
expect --refs 6:11 -- "shapes.kama:25:4"    # BODY: 'Point p;' in main
# A cursor on a USE resolves to the same key, so it returns the same set as a cursor on the decl.
expect --refs 18:5 -- "shapes.kama:6:11"
expect --refs 18:5 -- "shapes.kama:25:4"
# Prelude/std symbols are never renameable targets and have no user references to report.
reject --refs 7:12 -- "shapes.kama"         # 'int32' (a builtin) -> "no references"

# ---- M3.4: locals, params, fields, enum members -----------------------------------------------------
# Second fixture. Positions are tied to tests/query/scopes.kama — edit both together, and APPEND to that
# file rather than inserting, so these line numbers stay valid.
FIXTURE="$ROOT/tests/query/scopes.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: M3.4 outline (fields + enum members in; locals + params OUT)"
expect --symbols -- "14:4 enum-member Ok"
expect --symbols -- "15:4 enum-member Bad"
expect --symbols -- "19:17 field limit"
expect --symbols -- "20:17 field scale"
# An outline listing every local/param would be noise — documentSymbols filters those two kinds.
reject --symbols -- "local"
reject --symbols -- "param"

echo "check-query: M3.4 hover + go-to-definition on bindings"
expect --type 30:12 -- "local seeded"       # a local USE
expect --type 22:33 -- "param bias"         # a parameter declaration
expect --type 19:17 -- "field limit"
expect --type 14:4  -- "enum-member Ok"
expect --def  30:11 -- "scopes.kama:29:10"  # local use -> its declaration
expect --def  23:20 -- "scopes.kama:19:17"  # 'this.limit' -> the field declaration
expect --def  53:22 -- "scopes.kama:14:4"   # 'Code::Ok'  -> the enum member declaration
expect --def  55:13 -- "scopes.kama:14:4"   # 'case Ok:'  -> the same enum member

echo "check-query: M3.4 find-references"
expect --refs 29:10 -- "scopes.kama:30:11"  # local 'seeded' decl -> its one use
expect --refs 22:33 -- "scopes.kama:23:41"  # param 'bias' -> its use in the body
expect --refs 19:17 -- "scopes.kama:23:20"  # field 'limit' -> 'this.limit'
expect --refs 14:4  -- "scopes.kama:53:22"  # enum member 'Ok' -> the 'Code::Ok' read
expect --refs 14:4  -- "scopes.kama:55:13"  # ... and the 'case Ok:' match arm
expect --refs 64:19 -- "scopes.kama:65:20"  # a foreach loop variable is a local too
# SHADOWING: two `shadow` locals in sibling scopes are DISTINCT symbols, keyed by declaration site.
expect --refs 39:14 -- "scopes.kama:40:20"
reject --refs 39:14 -- "scopes.kama:44:20"  # ... and must NOT return the sibling's use
expect --refs 43:14 -- "scopes.kama:44:20"
reject --refs 43:14 -- "scopes.kama:40:20"

# A `parallel_for` body is emitted as a function of its own, whose scopes are its own: the caller's locals it captures are
# keyed from the caller's (tests/query/captures.kama, a fixture of its own since it needs an import).
FIXTURE="$ROOT/tests/query/captures.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
echo "check-query: a local captured in a parallel_for body"
expect --refs 8:10 -- "captures.kama:9:58"   # local 'step' -> its use inside the body
expect --refs 8:10 -- "captures.kama:10:27"  # ... and its use after the loop
expect --def  9:58 -- "captures.kama:8:10"   # the use in the body -> the declaration
expect --type 9:58 -- "local step"
expect --refs 6:22 -- "captures.kama:9:65"   # a parameter captured the same way

# An operator member is named as the source writes it: the index keyed it by its C name, `P.kama_op_mul__int32`.
FIXTURE="$ROOT/tests/query/operators.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
echo "check-query: an operator member's name"
expect --symbols -- "7:4 method P.operator+"
expect --symbols -- "8:4 method P.operator*"
expect --symbols -- "9:4 method P.operator-"
reject --symbols -- "kama_op_"
expect --search operator -- "operators.kama:7:4 method P.operator+"

# ---------------------------------------------------------------------------------------------------
# M3.5 — WORKSPACE INDEXING (`--project`).
#
# tests/query/ws/ is a three-file package in TWO modules: `src/` holds app.kama and widget.kama, and
# `src/parts/` holds part.kama, which the manifest lists as its own module.
#
# ⚠️ The asymmetry this pins has MOVED TWICE, and pretending otherwise would each time have left a guard
# that passes without testing anything. It began as "app.kama imports widget.kama and widget.kama imports
# nothing, so widget's unit set is JUST ITSELF" — true when a file's module was the `namespace` it
# declared and app.kama declared none. 2d made a module a FOLDER (§2b), so the two became one module and
# a bare query on either saw the other, through the same-directory sibling scan.
#
# §2i.40 has now closed that scan for a loose build, and a bare `kama query <file>` IS one: no manifest
# operand, so no manifest participates — including in deciding what else to load. So the unit set is the
# file again, and this time for the reason the model states rather than for a declaration's sake. The
# scope operand is how you ask the other question, and that is §2g.35's asymmetry exactly: the CLI takes
# its operand at its word, the EDITOR walks (check-lsp measures the editor half over real JSON-RPC).
FIXTURE="$ROOT/tests/query/ws/src/widget.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: M3.5 workspace indexing"
# Without --project: the operand, and nothing the operand did not name.
# (`--refs` prints absolute paths under --project and the given path without it, so match on the
# basename+position, which both forms carry.)
expect --refs 12:11 -- "widget.kama:12:11"          # the declaration itself
expect --refs 12:11 -- "widget.kama:22:3"           # 'fn Widget defaultWidget()' return type
expect --refs 12:11 -- "widget.kama:22:35"          # ... and the 'Widget.of(...)' call in its body
reject --refs 12:11 -- "app.kama"                   # ... but NOT its folder-sibling: nothing sneaks into
                                                    # a loose build that the operand list did not name
reject --refs 12:11 -- "part.kama"                  # ... and still not another module (the M3.3 blind spot)
# With --project: the same query reaches every module in the package.
expect --project --refs 12:11 -- "part.kama:9:18"   # 'fn int32 partSize(Widget w)' in the `parts` module
expect --project --refs 12:11 -- "app.kama:5:3"     # 'fn Widget make(...)' return type
expect --project --refs 12:11 -- "app.kama:6:4"     # 'Widget w = Widget.of(...)'
expect --project --refs 12:11 -- "app.kama:11:4"    # 'Widget w = make(...)' in main
expect --project --refs 12:11 -- "widget.kama:12:11"  # ... without losing the declaring file's own uses
# A free function crosses the boundary the same way.
expect --project --refs 18:9 -- "app.kama:11:23"    # 'defaultSize()' called from app.kama
# The declaration must be reported ONCE. A type that declares a `ctor` used to be listed twice: the
# ctor's implicit result type resolves through the class's own decl identifier, so the decl name was
# recorded as a reference to itself. Rename replaces every range it is handed, so a duplicate meant two
# identical TextEdits over one range — which the LSP spec forbids within a file.
count=$("$KAMA" query "$(scope_for "$FIXTURE")" "$FIXTURE" --refs 12:11 2>&1 | grep -c "widget.kama:12:11" || true)
if [ "$count" = 1 ]; then
    echo "  ok: the declaration is reported exactly once (no self-reference duplicate)"
else
    echo "  FAIL: expected the decl at widget.kama:12:11 once, got $count" >&2
    fail=1
fi

# ---------------------------------------------------------------------------------------------------
# --search NAME — the BY-NAME entry point.
#
# Every other mode takes an L:C, which suits a caller holding a caret and nobody else. A script or an
# agent knows what a thing is CALLED, so without this it has to run --symbols, parse it, and come back —
# and across files it cannot get there at all. Scope is the files asked about, exactly as --refs: the one
# named file, or the whole package under --project.
FIXTURE="$ROOT/tests/query/ws/src/app.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: --search (by name, no cursor)"
# app.kama USES Widget but does not declare it, so the unscoped search must not reach the declaring file.
reject --search Widget -- "widget.kama"
# ... and with --project it does — the capability that has no L:C equivalent, since you cannot point a
# cursor at a file you have not opened.
expect --project --search Widget -- "widget.kama:12:11 value Widget"
expect --project --search Widget -- "widget.kama:15:16 ctor Widget.of"
# Matching is case-insensitive and on a SUBSTRING, so a half-remembered name still lands.
expect --project --search widget -- "widget.kama:12:11 value Widget"
expect --project --search Widg   -- "widget.kama:12:11 value Widget"
# It reaches every kind, not just types.
expect --project --search defaultSize -- "function defaultSize"
# A miss says so rather than printing nothing, so a caller can tell "no match" from "command broke".
expect --project --search Zzzz -- "no symbols"
# The package boundary holds: std is loaded in the index and must never be offered as the user's own.
reject --project --search string -- "lib/std"
# An EMPTY needle lists everything in scope — the whole-package outline that --symbols cannot give.
# (Tested directly: the expect helper word-splits its args, so an empty one cannot survive it.)
if "$KAMA" query "$(scope_for "$FIXTURE")" "$FIXTURE" --search "" 2>&1 | grep -qF "widget.kama:12:11 value Widget" &&
   "$KAMA" query "$(scope_for "$FIXTURE")" "$FIXTURE" --search "" 2>&1 | grep -qF "app.kama"; then
    echo "  ok: --search '' lists every symbol in the package"
else
    echo "  FAIL: --search '' should list the whole package" >&2
    fail=1
fi

# --modules NAMES (KR-365): the analysis is rooted at those modules and the answers are theirs alone, so a generator
# asking about `parts` neither pays for nor sees the root module — and the types it names keep the package's path,
# which a bare file's query loses (`Widget`, where the package says `wsproj::Widget`).
PART="$ROOT/tests/query/ws/src/parts/part.kama"
WSM=$(scope_for "$PART")
mout=$("$KAMA" query "$WSM" "$PART" --modules parts --search "" --json 2>&1 || true)
if printf '%s\n' "$mout" | grep -qF '"name":"partSize"' && printf '%s\n' "$mout" | grep -qF '"path":"wsproj::Widget"' &&
   ! printf '%s\n' "$mout" | grep -qF "widget.kama" && ! printf '%s\n' "$mout" | grep -qF "app.kama"; then
    echo "  ok: --modules parts answers for parts alone, with the package's paths"
else
    echo "  FAIL: --modules parts should list partSize alone, its parameter typed wsproj::Widget: $mout" >&2
    fail=1
fi
# A name that is no module of the package is refused, naming it; so is a file outside the named modules.
if "$KAMA" query "$WSM" "$PART" --modules nosuch --search "" >"$tmp/mod1.out" 2>&1; then
    echo "  FAIL: --modules nosuch should be refused" >&2; fail=1
elif ! grep -qF '`nosuch`, which is no module' "$tmp/mod1.out"; then
    echo "  FAIL: --modules nosuch should name it: $(cat "$tmp/mod1.out")" >&2; fail=1
else
    echo "  ok: --modules refuses a name that is no module"
fi
if "$KAMA" query "$WSM" "$FIXTURE" --modules parts --search "" >"$tmp/mod2.out" 2>&1; then
    echo "  FAIL: a file outside --modules should be refused" >&2; fail=1
else
    echo "  ok: --modules refuses a file outside the modules it names"
fi
# --deps (KR-361) widens --search to what the package imports, never to the package's own modules --modules left out:
# `parts` imports the root module's Widget, which stays out.
"$KAMA" query "$WSM" "$PART" --modules parts --search "" --deps >"$tmp/mod3.out" 2>&1 || true
if grep -qF "partSize" "$tmp/mod3.out" && ! grep -qF "widget.kama" "$tmp/mod3.out" && ! grep -qF "app.kama" "$tmp/mod3.out"; then
    echo "  ok: --deps under --modules leaves the package's other modules out"
else
    echo "  FAIL: --modules parts --deps should list parts alone: $(cat "$tmp/mod3.out")" >&2; fail=1
fi
if "$KAMA" query "$WSM" "$PART" --symbols --deps >"$tmp/mod4.out" 2>&1 || ! grep -qF -- '--deps widens --search' "$tmp/mod4.out"; then
    echo "  FAIL: --deps without --search should be refused, saying why: $(cat "$tmp/mod4.out")" >&2; fail=1
else
    echo "  ok: --deps without --search is refused"
fi

echo "check-query: --diagnostics"
# Same list `kama check` prints, on stdout, without a pass/fail exit.
expect --project --diagnostics -- "no diagnostics"
dbad="$tmp/diagbad.kama"
printf 'fn uint8 main() {\n    nope(a: 1);\n    return 0;\n}\n' > "$dbad"
if "$KAMA" query "$dbad" --diagnostics 2>/dev/null | grep -q "error: call to unknown function"; then
    echo "  ok: --diagnostics reports an analysis error on stdout"
else
    echo "  FAIL: --diagnostics missed the unknown-function error" >&2
    fail=1
fi
# `query` reports, `check` judges: an error must NOT turn into a non-zero exit here.
if "$KAMA" query "$dbad" --diagnostics >/dev/null 2>&1; then
    echo "  ok: --diagnostics exits 0 even with errors (query reports, check judges)"
else
    echo "  FAIL: --diagnostics must not fail the process on a diagnostic" >&2
    fail=1
fi
# THE BOUNDARY GUARD. `kama check` type-checks by KIND — a `string` cannot initialize an `int32` — and
# by WIDTH: kama has no implicit numeric conversion, so `int8 a = big` is an error wanting
# `cast<int8>(big)`. A LITERAL is typed by its destination and is therefore NOT a conversion, which is
# the other end of the width boundary and the one a blunt fix would break. All three are documented in
# usage(), in docs/agents.md and in AGENTS.md, and all three are pinned here so none can quietly become
# a lie. (check-agents.sh asserts the same set; docs/agents.md names both guards.)
tbad="$tmp/typebad.kama"
printf 'fn uint8 main() {\n    int32 x = "oops";\n    return 0;\n}\n' > "$tbad"
if "$KAMA" check "$tbad" >/dev/null 2>&1; then
    echo "  FAIL: \`check\` no longer catches a kind mismatch — the docs promise it does" >&2
    fail=1
else
    echo "  ok: \`check\` catches a kind mismatch (\`int32 x = \"oops\"\`)"
fi
twide="$tmp/typewidth.kama"
printf 'fn uint8 main() {\n    int32 big = 300;\n    int8 a = big;\n    return 0;\n}\n' > "$twide"
if "$KAMA" check "$twide" >/dev/null 2>&1; then
    echo "  FAIL: \`check\` no longer catches a width mismatch — the docs promise no implicit conversion" >&2
    fail=1
else
    echo "  ok: \`check\` catches a width mismatch (\`int8 a = big\`)"
fi
tlit="$tmp/typelit.kama"
printf 'fn uint8 main() {\n    int8 a = 100;\n    float32 f = 3;\n    int8 b = 2 + 3;\n    return 0;\n}\n' > "$tlit"
if "$KAMA" check "$tlit" >/dev/null 2>&1; then
    echo "  ok: \`check\` still accepts a literal typed by its destination (\`int8 a = 100\`)"
else
    echo "  FAIL: \`check\` now rejects a literal at its destination's type — the width rule must" >&2
    echo "        exempt contextually-typed literals (docs/agents.md: what is NOT a conversion)." >&2
    fail=1
fi

# ---------------------------------------------------------------------------------------------------
# --json — ONE envelope for every mode.
#
# The text forms above are four different shapes (`L:C kind name`, `path:L:C`, `key=value`, tab-separated
# rows) plus six magic empties. That is fine for a human with grep and hostile to a parser, so --json is
# the machine format: same envelope every time, `results` always an array, `[]` where the text says "no
# definition". Everything above this line is the regression proof that adding it changed no text output.
echo "check-query: --json envelope"
JQ_FIXTURE="$ROOT/tests/query/shapes.kama"
# mode name : flags. Every mode must be here — a new one without a --json arm would emit no `results`.
for spec in \
    "symbols:--symbols" \
    "search:--search Point" \
    "def:--def 17:20" \
    "type:--type 6:11" \
    "refs:--refs 6:11" \
    "complete:--complete 24:5" \
    "sighelp:--sighelp 17:20" \
    "coverage:--coverage" \
    "diagnostics:--diagnostics" \
; do
    mode=${spec%%:*}
    flags=${spec#*:}
    # shellcheck disable=SC2086
    out=$("$KAMA" query "$JQ_FIXTURE" $flags --json 2>/dev/null || true)
    ok=1
    printf '%s' "$out" | grep -qF '"schema":3'        || ok=0   # 3 since KR-486's parameter qualifiers (docs/agents.md)
    printf '%s' "$out" | grep -qF "\"mode\":\"$mode\"" || ok=0
    printf '%s' "$out" | grep -qF '"results":'        || ok=0
    # Exactly one line: the envelope is a record, so a pipeline can read it line by line.
    [ "$(printf '%s\n' "$out" | wc -l | tr -d ' ')" = 1 ] || ok=0
    if [ "$ok" = 1 ]; then
        echo "  ok: --json $mode carries schema+mode+results on one line"
    else
        echo "  FAIL: --json $mode envelope wrong, got: $out" >&2
        fail=1
    fi
done

# A miss is an EMPTY ARRAY, never one of the text form's magic strings. This is the whole reason a caller
# can skip a per-mode parser, so it is asserted rather than assumed.
for spec in "def:--def 1:0" "type:--type 1:0" "sighelp:--sighelp 1:0" "search:--search Zzzz"; do
    mode=${spec%%:*}; flags=${spec#*:}
    # shellcheck disable=SC2086
    out=$("$KAMA" query "$JQ_FIXTURE" $flags --json 2>/dev/null || true)
    if printf '%s' "$out" | grep -qF '"results":[]' &&
       ! printf '%s' "$out" | grep -qE 'no (definition|type|signature|symbols)'; then
        echo "  ok: --json $mode reports a miss as [] (not a magic string)"
    else
        echo "  FAIL: --json $mode should report a miss as [], got: $out" >&2
        fail=1
    fi
done

# `check --json` puts the verdict in the document AND keeps the exit code, so neither a script reading
# stdout nor one testing `$?` has to change when --json is added.
cjbad="$tmp/checkjson.kama"
printf 'fn uint8 main() {\n    nope(a: 1);\n    return 0;\n}\n' > "$cjbad"
out=$("$KAMA" check "$cjbad" --json 2>/dev/null || true)
rc=0; "$KAMA" check "$cjbad" --json >/dev/null 2>&1 || rc=$?
if printf '%s' "$out" | grep -qF '"ok":false' && [ "$rc" != 0 ]; then
    echo "  ok: check --json reports ok:false AND still exits non-zero"
else
    echo "  FAIL: check --json verdict/exit wrong (rc=$rc): $out" >&2
    fail=1
fi
out=$("$KAMA" check "$JQ_FIXTURE" --json 2>/dev/null || true)
if printf '%s' "$out" | grep -qF '"ok":true'; then
    echo "  ok: check --json reports ok:true on a clean file"
else
    echo "  FAIL: check --json should report ok:true, got: $out" >&2
    fail=1
fi

# `subject` — the NAME a diagnostic is about, carried as data rather than left in the prose. The LSP's
# auto-import quick fix acts on this field, and the reason it is a field is the house rule: `message` is
# written for a human and gets reworded, so a tool recovering the name by parsing it would turn any
# wording edit into a silent tooling regression.
#
# BOTH directions, and the second is the one that gives the first its meaning: it must be OMITTED where
# there is no name, or "has a subject" stops distinguishing anything and every diagnostic looks
# actionable to an editor.
sjbad="$tmp/subject.kama"
printf 'fn uint8 main() {\n    Nonexistent thing;\n    return 0;\n}\n' > "$sjbad"
out=$("$KAMA" check "$sjbad" --json 2>/dev/null || true)
if printf '%s' "$out" | grep -qF '"subject":"Nonexistent"'; then
    echo "  ok: --json carries a diagnostic's \`subject\` (the name a quick fix acts on)"
else
    echo "  FAIL: --json dropped the diagnostic subject, got: $out" >&2
    fail=1
fi
# `local … has no initializer` is about a local, not about an importable name — no subject.
if printf '%s' "$out" | grep -qF '"subject":"thing"'; then
    echo "  FAIL: a diagnostic with no actionable name carried a subject anyway: $out" >&2
    fail=1
else
    echo "  ok: ...and omits it where there is no name to act on"
fi

# Real parseability, not just the shape. Skipped rather than failed where python3 is absent, so the guard
# stays runnable on a bare box — the grep assertions above still hold the line there.
if command -v python3 >/dev/null 2>&1; then
    pfail=0
    for spec in "--symbols" "--search Point" "--complete 24:5" "--coverage" "--diagnostics"; do
        # shellcheck disable=SC2086
        if ! "$KAMA" query "$JQ_FIXTURE" $spec --json 2>/dev/null | python3 -c 'import json,sys; json.load(sys.stdin)' 2>/dev/null; then
            echo "  FAIL: --json $spec is not valid JSON" >&2
            pfail=1; fail=1
        fi
    done
    [ "$pfail" = 0 ] && echo "  ok: every --json mode parses as valid JSON"
else
    echo "  skip: python3 absent — JSON parsed only by shape"
fi

# ---------------------------------------------------------------------------------------------------
# M3.5 — DECLARED project scope (`kama_workspace.json` + each member's `source`).
#
# tests/query/mono/ is a workspace whose members sit at two different DEPTHS. The root file lists
# `libs/*` and `group/libs/*`; each member's `source` root is the default `src/`; and
# `outside/stray.kama` declares a same-named `Gear` that nothing ever claims. Because the scope is
# DECLARED rather than inferred, no directory walk of the repo happens, the file cap does not apply, the
# deeper member is still reached, and the stray type cannot collide with the workspace's.
#
#   mono/kama_workspace.json        projects: libs/* and group/libs/*, both mandatory
#     libs/core/kama.json           source: src/ (default)  <- declares Gear
#     libs/app/kama.json            source: src/ (default)  <- uses Gear
#     group/libs/plugin/kama.json   source: src/ (default)  <- uses Gear, TWO levels down
#     outside/stray.kama            claimed by nobody       <- must never appear
#
# There is NO manifest at `group/`, and keeping that member is the point: depth is spelled by a deeper
# GLOB, because a workspace does not nest and neither does a project. This used to be a monorepo inside a
# monorepo, which made "which manifest owns this file" a cycle-broken tree walk over ancestors.
#
# The member directory is `libs/`, NOT `packages/`: kama.lock uses `packages` for resolved dependencies,
# so a folder of that name beside a workspace file would teach exactly the confusion the naming avoids.
FIXTURE="$ROOT/tests/query/mono/libs/core/src/gearcore.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: M3.5 declared project scope (kama_workspace.json + source)"
# The consuming member is reached even though the declaring one never imports it — and reached WITHOUT
# an editor workspace root, because the workspace file explicitly lists both.
expect --project --refs 9:11 -- "gearcore.kama:9:11"        # the declaration
expect --project --refs 9:11 -- "gearapp.kama:7:4"          # a SIBLING member's use
expect --project --refs 9:11 -- "gearplugin.kama:6:4"       # a member TWO levels down (the deeper glob)
reject --project --refs 9:11 -- "stray.kama"                # ... and never the undeclared decoy
# Without --project the sibling member is invisible again (the closure is one file).
reject --refs 9:11 -- "gearapp.kama"

# ---------------------------------------------------------------------------------------------------
# M3.5 — an installed DEPENDENCY (not just first-party sub-projects).
#
# A dependency is materialized under `<project>/.kama/deps`, which the project walk PRUNES (dot-directory)
# yet analysis still loads, because the import pulls it in. So a dependency's symbols are queryable —
# go-to-definition jumps into the dep's source — while the dep's files are NOT part of the project's own
# file set, and rename must refuse to rewrite them (asserted in check-lsp.sh, which has the rename verb).
# Built here rather than committed: `.kama/deps` is install output, and a path dep needs no network.
dep="$tmp/depproj"
mkdir -p "$dep/geo/src" "$dep/app/src"
cat > "$dep/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$dep/geo/src/geo.kama" <<'KAMA'
export { Point, Shape };
type value Point {
    public int32 x;
    public ctor of(int32 x) { this.x = x; }
}
type contract Shape for value { const fn int32 area(); }
type value Ring<T: value> implements Shape {
    T v;
    public ctor of(T v) { this.v = v; }
    public const fn int32 area() { return 3; }
}
KAMA
cat > "$dep/app/kama.json" <<'JSON'
{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "dependencies": { "geo": { "path": "../geo" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$dep/app/src/app.kama" <<'KAMA'
import { geo::Point, geo::Shape, std::time::Duration };
fn uint8 main() {
    Point p = Point.of(x: 7);
    return cast<uint8>(p.x);
}
type value Square implements Shape {
    public int32 side;
    public ctor of(int32 side) { this.side = side; }
    public const fn int32 area() { return this.side * this.side; }
}
type value Tile<T: value> implements Shape {
    T v;
    public ctor of(T v) { this.v = v; }
    public const fn int32 area() { return 4; }
}
KAMA
if (cd "$dep/app" && "$KAMA" pkg install kama.json >/dev/null 2>&1); then
    FIXTURE="$dep/app/src/app.kama"
    echo "check-query: M3.5 installed dependency"
    # The dep's own source is where its declaration lives — go-to-def crosses the package boundary.
    expect --project --def  3:4 -- "/.kama/deps/geo/src/geo.kama:2:11"
    expect --project --type 3:4 -- "value Point"
    expect --project --refs 3:4 -- "app.kama:3:4"                  # our use
    expect --project --refs 3:4 -- "/.kama/deps/geo/src/geo.kama:2:11"  # ... and the dep's declaration
    # The project's own file set stops at the package boundary: `.kama/` is pruned, so the outline is ours.
    expect --project --symbols -- "2:9 function main"
    reject --project --symbols -- "Point"
    # `--search` answers for the package alone; `--deps` takes in what it imports, every file of each module, a
    # dependency's and std's, each result naming its package and module (KR-361).
    reject --project --search Point -- "/.kama/deps/geo"
    expect --project --search Point --deps -- "/.kama/deps/geo/src/geo.kama:2:11 value Point"
    expect --project --search Point --deps --json -- '"package":"geo","module":"geo"'
    expect --project --search Duration --deps -- "/lib/std/time/time.kama"
    expect --project --search Duration --deps --json -- '"package":"std","module":"std::time"'
    # KR-491: the name each package imports each package by, for the queried package and every package a result names.
    expect --project --search Point --deps --json -- '"app":{"app":"app","geo":"geo","std":"std"},"geo":{"geo":"geo","std":"std"}'
    # Asked AT the dependency's file, in the consumer's scope (KR-481). Its unit is named through the deps view, which
    # the query's realpath of the asked file resolved away, so every question there answered nothing: the contract's
    # declaration had "no implementations" while the consumer's `Square` implements it. Asked from `app`'s manifest
    # (runq's scope would be the nearest one, geo's own), by the deps view's spelling and by the real folder's, and
    # with the manifest relative, so the answers' paths are checked absolute as the docs promise.
    for depq in "$dep/app/.kama/deps/geo/src/geo.kama" "$dep/geo/src/geo.kama"; do
        out=$("$KAMA" query "$dep/app/kama.json" "$depq" --impl 6:16 --impl 6:48 --refs 2:11 --def 2:11 2>&1)
        case $out in *"app.kama:6:11"*) ;; *) echo "  FAIL: --impl at the dependency's contract ($depq) misses the consumer's Square:" >&2; printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1 ;; esac
        # A GENERIC implementer, the library's and the consumer's: a template's `implements` list held the names as
        # written, and the table matched only resolved keys, so neither was found while the bound check took both.
        case $out in *"geo.kama:7:11"*) ;; *) echo "  FAIL: --impl at the dependency's contract ($depq) misses the library's generic Ring:" >&2; printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1 ;; esac
        case $out in *"app.kama:11:11"*) ;; *) echo "  FAIL: --impl at the dependency's contract ($depq) misses the consumer's generic Tile:" >&2; printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1 ;; esac
        case $out in *"geo.kama:10:26"*) ;; *) echo "  FAIL: --impl at the dependency's Shape.area ($depq) misses Ring.area:" >&2; printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1 ;; esac
        case $out in *"app.kama:14:26"*) ;; *) echo "  FAIL: --impl at the dependency's Shape.area ($depq) misses Tile.area:" >&2; printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1 ;; esac
        case $out in *"app.kama:3:4"*) ;; *) echo "  FAIL: --refs at the dependency's Point ($depq) misses the consumer's use:" >&2; printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1 ;; esac
    done
    # KR-482 — one list read from two ends: the types whose `implements` names `geo::Shape` are exactly what `--impl` at
    # `Shape` lists: the consumer's plain Square, the library's generic Ring and the consumer's generic Tile. Each
    # result's position is the last `line`/`column`/`uri` before its `"path":"geo::Shape"`, since nothing nested in a
    # result carries a `line`.
    impls=$("$KAMA" query "$dep/app/kama.json" "$dep/app/.kama/deps/geo/src/geo.kama" --impl 6:16 2>&1 | sort)
    named=$("$KAMA" query "$dep/app/kama.json" "$dep/app/src/app.kama" --search '' --deps --json 2>&1 \
        | grep -oE '"line":[0-9]+,"column":[0-9]+,"uri":"[^"]*"|"path":"geo::Shape"' \
        | awk -F'"' '$2 == "line" { l = $3; c = $5; gsub(/[^0-9]/, "", l); gsub(/[^0-9]/, "", c); at = $8 ":" l ":" c; next }
                     { print at }' | sort -u)
    if [ "$(printf '%s\n' "$impls" | wc -l | tr -d ' ')" = 3 ] && [ "$impls" = "$named" ]; then
        echo "  ok: --impl at geo::Shape and the types whose implements names it are the same three"
    else
        echo "  FAIL: --impl at geo::Shape and the types whose implements names it differ:" >&2
        printf '%s\n' "--impl:" "$impls" "implements:" "$named" | sed 's/^/      /' >&2; fail=1
    fi
    out=$(cd "$dep/app" && "$KAMA" query kama.json src/app.kama --def 3:4 --refs 3:4 2>&1)
    case $out in *"/.kama/deps/geo/src/geo.kama:2:11"*) ;; *) echo "  FAIL: --def from a relative manifest found no dependency declaration:" >&2; printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1 ;; esac
    if printf '%s\n' "$out" | grep -q '^\.kama/'; then
        echo "  FAIL: a relative manifest answered a dependency's file by a relative path (the docs promise absolute):" >&2
        printf '%s\n' "$out" | sed 's/^/      /' >&2; fail=1
    fi
else
    echo "  FAIL: kama pkg install of a path dependency failed, so the installed-dependency checks cannot run" >&2; fail=1
fi

# KR-491 — a scoped dependency's declarations. A `path` is the identity (`@probe/lib::Thing`), unique across the graph,
# which no `import` spells; `imports` gives the name each package's files import each package by. `app` takes
# `@probe/lib` as `lib`, `app2` keys it `plib`, and `app3` depends on `mid` alone, so `@probe/lib`, which `mid`'s
# `through` names, is missing from `app3`'s entry: a dependency's dependency is not the program's.
sco="$tmp/scoped"
mkdir -p "$sco/lib/src/geo" "$sco/mid/src" "$sco/app/src" "$sco/app2/src" "$sco/app3/src"
cat > "$sco/kama_workspace.json" <<'JSON'
{ "projects": { "lib": { "optional": false }, "mid": { "optional": false }, "app": { "optional": false },
                "app2": { "optional": false }, "app3": { "optional": false } } }
JSON
cat > "$sco/lib/kama.json" <<'JSON'
{ "name": "@probe/lib", "version": "0.1.0", "kind": "library",
  "modules": { ".": { "visibility": "public" }, "geo": { "visibility": "public" } } }
JSON
cat > "$sco/lib/src/lib.kama" <<'KAMA'
export { Thing, Shape };
type value Thing { public int32 n = 1; public ctor make() { } }
type contract Shape for value { fn int32 area(); }
KAMA
cat > "$sco/lib/src/geo/geo.kama" <<'KAMA'
export { Point };
type value Point { public int32 x = 0; public ctor make() { } }
KAMA
cat > "$sco/mid/kama.json" <<'JSON'
{ "name": "mid", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } },
  "dependencies": { "@probe/lib": { "path": "../lib" } } }
JSON
cat > "$sco/mid/src/mid.kama" <<'KAMA'
import { lib::Thing };
export { through };
fn int32 through(const ref Thing t) { return t.n; }
KAMA
cat > "$sco/app/kama.json" <<'JSON'
{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "@probe/lib": { "path": "../lib" }, "mid": { "path": "../mid" } } }
JSON
cat > "$sco/app/src/app.kama" <<'KAMA'
import { lib::Thing, lib::Shape, lib::geo::Point, mid::through };
fn int32 counted(const ref Thing thing) { return thing.n; }
fn Point placed() { return Point.make(); }
fn int32 bounded<T: Shape>(const ref T t) { return t.area(); }
fn uint8 main() { Thing t = Thing.make(); return cast<uint8>(through(t: t) + counted(thing: t)); }
KAMA
cat > "$sco/app2/kama.json" <<'JSON'
{ "name": "app2", "version": "0.1.0", "kind": "executable", "entry": "src/app2.kama", "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "plib": { "package": "@probe/lib", "path": "../lib" } } }
JSON
cat > "$sco/app2/src/app2.kama" <<'KAMA'
import { plib::Thing };
fn int32 counted(const ref Thing thing) { return thing.n; }
fn uint8 main() { return cast<uint8>(counted(thing: Thing.make())); }
KAMA
cat > "$sco/app3/kama.json" <<'JSON'
{ "name": "app3", "version": "0.1.0", "kind": "executable", "entry": "src/app3.kama", "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "mid": { "path": "../mid" } } }
JSON
cat > "$sco/app3/src/app3.kama" <<'KAMA'
import { mid::through };
fn uint8 main() { return 0; }
KAMA
if (cd "$sco/app" && "$KAMA" pkg install kama.json >/dev/null 2>&1) && (cd "$sco/app2" && "$KAMA" pkg install kama.json >/dev/null 2>&1) \
   && (cd "$sco/app3" && "$KAMA" pkg install kama.json >/dev/null 2>&1); then
    echo "check-query: KR-491 a scoped dependency's paths and each package's import names"
    FIXTURE="$sco/app/src/app.kama"
    expect --project --search counted --json -- '"path":"@probe/lib::Thing"'
    expect --project --search placed --json -- '"returnsPath":"@probe/lib::geo::Point"'
    expect --project --search bounded --json -- '"bounds":["@probe/lib::Shape"]'
    # The workspace widens --project, so `app2`'s own `counted` is a result too, and its entry joins the map.
    expect --project --search counted --json -- '"imports":{"@probe/lib":{"@probe/lib":"lib","std":"std"},'
    expect --project --search counted --json -- '"app":{"@probe/lib":"lib","app":"app","mid":"mid","std":"std"}'
    expect --project --search through --deps --json -- '"mid":{"@probe/lib":"lib","mid":"mid","std":"std"}'
    expect --project --search through --deps --json -- '"package":"mid","module":"mid"'
    FIXTURE="$sco/app2/src/app2.kama"
    expect --project --search counted --json -- '"path":"@probe/lib::Thing"'
    expect --project --search counted --json -- '"app2":{"@probe/lib":"plib","app2":"app2","std":"std"}'
    FIXTURE="$sco/app3/src/app3.kama"
    expect --project --search through --deps --json -- '"path":"@probe/lib::Thing"'
    expect --project --search through --deps --json -- '"app3":{"app3":"app3","mid":"mid","std":"std"}'
else
    echo "  FAIL: kama pkg install of the scoped path dependencies failed, so the KR-491 checks cannot run" >&2; fail=1
fi

# ---------------------------------------------------------------------------------------------------
# M4.0 — the completion LEXICAL layer.
#
# `--complete L:C` prints the context recovered from the file's RAW TEXT before any semantics run:
#   trigger=<bare|dot|scope|arg-label|import-path|import-symbol> recv=… callee=… prefix=… active=N filled=…
# Every probe points INSIDE valid source (the column of the character just after a `.`, or just inside a
# `(`), so the fixture parses and analyzes clean while the scanner sees exactly what a half-typed buffer
# would give it. That equivalence is the whole design: at completion time the buffer does NOT parse, so
# this context can never come from the index.
FIXTURE="$ROOT/tests/query/complete.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: M4.0 completion context (lexical scan)"
expect --complete 110:21 -- "trigger=dot recv=c "                    # c.|value
expect --complete 112:27 -- "trigger=dot recv=h.cell "               # h.cell.|value — a chained receiver
expect --complete 113:33 -- "trigger=dot recv=makeHolder() "         # a CALL receiver, canonicalized to `()`
expect --complete 117:30 -- "trigger=dot recv=cells[] "              # an INDEX receiver, canonicalized to `[]`
expect --complete 119:27 -- "trigger=dot recv=owned "                # a smart-pointer receiver
expect --complete 134:24 -- "trigger=scope recv=Level "              # Level::|High
expect --complete 134:24 -- "active=-1"                              # `(a == b)` is a GROUPING paren, not a call
expect --complete 122:27 -- "trigger=arg-label recv= callee=blend prefix= active=0 filled="   # blend(|lo: …)
expect --complete 122:34 -- "trigger=arg-label recv= callee=blend prefix= active=1 filled=lo" # …, |hi: 4)
# ⚠️ BOTH POSITIONS ARE `import-symbol` NOW, and that is the syntax change rather than a weakening. With
# the scope inside the braces every position in the block is inside them, so the trigger no longer
# distinguishes "naming a module" from "naming a symbol" — the RECEIVER does, and it is what the completer
# keys on (it offers sub-modules and symbols of `recv` together, since `std::|` could want either).
expect --complete 15:14  -- "trigger=import-symbol recv=std "                # import { std::|collections
expect --complete 15:31  -- "trigger=import-symbol recv=std::collections "   # import { std::collections::|Dyn
# Literals and comments hold no code — and an interpolation HOLE does, so it must still complete.
expect --complete 123:21 -- "trigger=bare recv= callee= prefix= active=-1 filled="   # inside a string body
expect --complete 125:17 -- "trigger=bare recv= callee= prefix= active=-1 filled="   # inside a // comment
expect --complete 126:15 -- "trigger=bare recv= callee= prefix= active=-1 filled="   # inside a /* block */
expect --complete 124:30 -- "trigger=dot recv=c "                    # inside "interp ${c.|value} hole"

# ---------------------------------------------------------------------------------------------------
# M4.1 — member completion after `.`. Output is one `kind<TAB>label<TAB>detail` line per candidate.
echo "check-query: M4.1 member completion (receivers)"
expect --complete 110:21 -- "field	value	int32"                     # c.| — a public field, with its type
expect --complete 110:21 -- "method	doubled	fn int32 doubled()"       # ... and its methods
reject --complete 110:21 -- "secret"                                  # ... but NEVER a private one from outside
expect --complete 112:27 -- "field	value	int32"                     # h.cell.| — chained through a field's type
expect --complete 113:33 -- "field	cell	Cell"                       # makeHolder().| — a call's return type
expect --complete 114:40 -- "field	value	int32"                     # makeHolder().get().| — a CALLED tail segment
expect --complete 117:30 -- "method	doubled	fn int32 doubled()"       # cells[0].| — a generic instance's ELEMENT
expect --complete 119:27 -- "method	read	fn int32 read()"            # owned.| — through Owned<Node>'s Deref
expect --complete 118:33 -- "ctor	make	fn Node make(tag: int32)"     # Node.| — a TYPE receiver offers ctors
reject --complete 119:27 -- "ctor"                                    # ... and an INSTANCE receiver never does
expect --complete 53:16  -- "method	size	fn int32 size()"            # item.| where `T: Sized` — via the BOUND

echo "check-query: M4.1 generic-instance substitution + visibility"
# A generic instance's members are stored with the TEMPLATE's spellings; they must read as the INSTANCE's.
expect --complete 116:10 -- "method	add	fn void add(item: Cell)"      # DynamicArray<Cell>.add takes a Cell, not a T
expect --complete 116:10 -- "method	pop	fn Optional<Cell> pop()"      # ... including a nested generic return
# Inside a method, `this.` sees what THAT type may see — private included, inherited protected included,
# a base class's privates never.
expect --complete 23:44  -- "field	secret	int32"                     # own private field, from inside
expect --complete 36:59  -- "method	baseOnly	fn int32 baseOnly()"   # inherited PROTECTED method, from a subclass
reject --complete 36:59  -- "hidden"                                  # ... but not the base's privates
reject --complete 36:59  -- "shared"

echo "check-query: M4.1 collectBindings covers every block-bearing statement"
# Each probe reads a local declared inside one statement kind. A miss is silent everywhere else — it just
# means fewer suggestions — which is exactly why it needs a test per kind.
expect --complete 69:33  -- "field	value	int32"    # a bare nested block
expect --complete 73:31  -- "field	value	int32"    # if
expect --complete 76:31  -- "field	value	int32"    # else
expect --complete 80:32  -- "field	value	int32"    # while
expect --complete 84:29  -- "field	value	int32"    # do/while
expect --complete 88:30  -- "field	value	int32"    # for
expect --complete 94:29  -- "field	value	int32"    # the foreach BINDING
expect --complete 94:47  -- "field	value	int32"    # a local inside the foreach body
expect --complete 100:32 -- "field	value	int32"    # scope
expect --complete 103:70 -- "field	value	int32"    # a match arm's payload binding (type from the variant case)

# Member completion on a real stdlib type. (This section used to prove field-vs-method precedence on
# `Command.args`, which had both; a field may not share a name with its type's method since KR-87, so
# there is no precedence left to test.)
echo "check-query: M4.1 member completion on a real stdlib type"
FIXTURE="$ROOT/lib/std/process/process.kama"
# The two probe positions are DERIVED from the source text, not hardcoded. Pinning a line number into a
# live stdlib file makes every edit to that file — even adding a comment — fail this guard for a reason
# that has nothing to do with what it tests. The columns are still literal: they point INSIDE the line
# (just past `this.`), which is the thing under test.
qline() { grep -n -m1 -F "$1" "$FIXTURE" | cut -d: -f1; }
expect --complete "$(qline 'return this.st; }'):54"           -- "field	st	ExitStatus"                     # a plain `this.` (Output)

# ---------------------------------------------------------------------------------------------------
# M4.2 — after `::`. A `::` head is always a TYPE or a NAMESPACE (SPEC forbids `::` on a value, and the
# emitter rejects it), so there are exactly two answers.
FIXTURE="$ROOT/tests/query/complete.kama"

# ---------------------------------------------------------------------------------------------------
# Go-to-definition on the PRELUDE. `Optional`, `Result`, `Ordering`, the language contracts and the
# smart-pointer triad are ordinary kama declarations in real files; they are EMBEDDED into the binary,
# which is how they lost their path, and the answer used to be `no definition` for the most-navigated
# names in the language.
#
# ⚠️ THE LINE NUMBERS ARE THE ASSERTION, not decoration. tools/embed_prelude.sh wrapped each source as
# `R"KAMASRC(\n<file>` — that newline was line 1 of the embedded copy, so every declaration sat one line
# below where it does on disk. Nothing could see it while nothing pointed at the file; the moment
# go-to-definition did, `Optional` opened the blank line under itself. Pinning the exact line/column here
# is what stops that returning — and any real edit to global.kama's head fails this and should. It has
# done its job once already: `Optional` moved from line 8 to line 15 when it gained `@generate`, and this
# is the assertion that said so. Update the number WITH the edit; never relax it to a line range.
echo "check-query: go-to-definition reaches the prelude"
expect --def 102:4  -- "prelude/global.kama:15:10"    # `Optional` -> its declaration, not `no definition`
expect --def 102:27 -- "prelude/global.kama:15:10"    # ...and from the `Optional::` qualifier too
expect --def 118:4  -- "std/memory/owned.kama:22:28" # `Owned` -> the embedded built-in MODULE's own file
# The prelude stays READ-ONLY, and that is the point of `DefSite::file` being a second field rather than
# a `unit`. Not owning a declaration is a reason to refuse to REWRITE it; it was never a reason to refuse
# to OPEN it, and conflating the two is what sent this navigation nowhere.
reject --refs 102:4 -- "prelude/global.kama"

# `const X` is one argument, carried as the node `const<X>`: a label spells what the declaration does (KR-532).
expect --complete 178:4 -- "function	firstOf	fn int32 firstOf(at: UnsafePtr<const int32>)"

echo "check-query: M4.2 completion after \`::\`"
expect --complete 134:24 -- "enum-member	High"          # Level::| — a plain enum's members
expect --complete 134:24 -- "enum-member	Low"
expect --complete 102:37 -- "variant	Some	(value: T)"   # Optional::| — a generic variant's cases + payload
expect --complete 102:37 -- "variant	None"
expect --complete 149:28 -- "method	zero	fn int32 zero()"   # Stat::| — a static method
expect --complete 149:28 -- "ctor	of	fn Stat of(n: int32)" # ... a named ctor (the `::` bridge reaches them)
expect --complete 149:28 -- "constant	LIMIT	int32"          # ... and a type-associated `comptime` constant

# ---------------------------------------------------------------------------------------------------
# M4.3 — bare names. The flooding guard is the whole milestone: `_classes` and `_funcs` span the entire
# import closure, so `bareNameOf` is the exact INVERSE of resolveUserNameImpl's lookup order and anything
# it cannot spell must not appear.
echo "check-query: M4.3 names in scope"
expect --complete 162:4 -- "local	near	Cell"                 # locals, with their declared types
expect --complete 162:4 -- "param	seed	int32"                # ... and parameters
expect --complete 162:4 -- "type	Cell"                       # a type declared in this file
expect --complete 162:4 -- "type	DynamicArray"               # ... one reached through an import
expect --complete 162:4 -- "function	print	"                         # a capability this file IMPORTS from `core`
reject --complete 162:4 -- "	args	"                            # ... and not one it does not (KR-87)
expect --complete 162:4 -- "function	main	fn uint8 main()"    # `main` is the one name the resolver rewrites
expect --complete 162:4 -- "keyword	foreach"                  # the lexer's own keyword table
# The C-ABI plumbing behind the floor is spellable but is NOT language surface. A user's own extern is.
expect --complete 162:4 -- "function	myOwnFfi"
reject --complete 162:4 -- "	free	"
reject --complete 162:4 -- "kama_args_at"
reject --complete 162:4 -- "kama_ctrl_release_strong"
reject --complete 162:4 -- "kama_main"                        # ... and never a mangled spelling
# A deeper namespace than any `using` reaches is unspellable here, mangled instances doubly so.
reject --complete 162:4 -- "DynamicArray_"
reject --complete 162:4 -- "collections__"
# Inside a method a field is spellable bare — which is exactly why a local may not shadow one.
expect --complete 23:38 -- "field	secret	int32"               # own private field
expect --complete 23:38 -- "method	size	fn int32 size()"

# ---------------------------------------------------------------------------------------------------
# M4.7 — import paths. These answer from the module RESOLVER, not the index: a module the file does not
# import yet is by definition absent from the index. Root order mirrors loadProgramUnits exactly, so what
# completes is what would actually resolve.
#
# ⚠️ Which is why the second line below is a REJECT now and used to be an expect. `shapes.kama` sits
# beside this file and was offered as a module, because a file WAS one (§2b.9). 2d deleted the
# file-module and the directory search with it, so offering `shapes` would offer a name that no longer
# resolves — the worst kind of completion, and the reason this list is now read off manifests.
echo "check-query: M4.7 import paths"
expect --complete 15:7  -- "module	std"           # `import |` -> the stdlib, always resolvable
reject --complete 15:7  -- "module	shapes"        # ... but NOT a sibling file: a file is not a module
reject --complete 15:7  -- "module	complete"      # ... and never the file itself
expect --complete 15:14 -- "module	collections"   # `import { std::|` -> the stdlib's modules
expect --complete 15:14 -- "module	process"
expect --complete 15:31 -- "type	DynamicArray	std::collections"   # `…::collections::|` -> its export manifest
expect --complete 15:31 -- "type	Deque	std::collections"
expect --complete 15:7  -- "module	core"          # `import |` -> `core`, the runtime capabilities (KR-87)
expect --complete 15:47 -- "type	println	core"      # `import { …, core::|` -> its export manifest
expect --complete 15:47 -- "module	env"         # ...and `core::env`, the command line and environment (KR-344)
reject --complete 15:47 -- "type	Args	core"     # ...which left `core` for it

# ---------------------------------------------------------------------------------------------------
# ---------------------------------------------------------------------------------------------------
# M4.4 — signature help + argument labels. kama has NO positional arguments (kama.y's `argument`
# productions are all `IDENTIFIER COLON …`), so "which parameter am I on" and "what labels may I type"
# are one question with one answer.
echo "check-query: M4.4 signature help"
expect --sighelp 122:27 -- "sig=blend(lo: int32, hi: int32) -> int32 active=0"
expect --sighelp 122:34 -- "active=1"                                  # ... the next slot
expect --sighelp 116:14 -- "sig=cells.add(item: Cell)"                 # a generic INSTANCE's method: T -> Cell
expect --sighelp 102:42 -- "sig=Optional::Some(value: T)"              # a variant case, payload as labels
expect --sighelp 149:33 -- "sig=Stat::zero() -> int32 active=-1"       # a static with no parameters
expect --sighelp 152:24 -- "sig=Stat.of(n: int32) -> Stat"             # a named ctor, dot-on-type
expect --sighelp 135:64 -- "sig=measure(item: T) -> int32"             # a generic free fn
expect --sighelp 121:36 -- "sig=derived.total() -> int32"              # reached THROUGH Owned<Derived>'s Deref
expect --sighelp 162:4  -- "no signature"                              # not inside a call at all

echo "check-query: M4.4 argument-label completion"
expect --complete 122:27 -- "label	lo:	int32"                        # an empty slot admits every label
expect --complete 122:27 -- "label	hi:	int32"
expect --complete 122:34 -- "label	hi:	int32"
reject --complete 122:34 -- "label	lo:"                              # ... but never one already supplied

# ---------------------------------------------------------------------------------------------------
# M6 A2 — NAMED-ARGUMENT LABELS are references to the callee's parameter.
#
# Every kama argument is named, so labels are most of the call syntax, not a niche gesture. Before A2 they
# were absent from the reference index: renaming a parameter rewrote its declaration and body uses and
# silently left every call site spelling the old label.
#
# The cross-unit direction is the one that matters. A label's key must come from the parameter's DECLARING
# unit; building it at the call site would embed the CALLER's unit instead — and same-file labels would
# still appear to work, which is the failure mode a test suite is least able to see.
FIXTURE="$ROOT/tests/query/labels/src/lib.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: M6 A2 argument labels"
# A free function's parameter: declaration, its body use, and the label in the OTHER unit.
expect --project --refs 14:23 -- "lib.kama:14:23"       # the declaration
expect --project --refs 14:23 -- "lib.kama:14:40"       # its body use (M3.1)
expect --project --refs 14:23 -- "use.kama:10:22"       # the call-site LABEL, across units (M6 A2)
# A METHOD's parameter reaches its label too — a different ParamSig path through emitReorderedCall.
expect --project --refs 19:31 -- "lib.kama:19:31"
expect --project --refs 19:31 -- "use.kama:14:12"

FIXTURE="$ROOT/tests/query/labels/src/use.kama"
# From the label's side: go-to-definition lands on the parameter, and hover names it as a param rather
# than echoing the bare spelling.
expect --project --def 10:22  -- "lib.kama:14:23"
expect --project --type 10:22 -- "param factor"
expect --project --def 14:12  -- "lib.kama:19:31"
expect --project --type 14:12 -- "param amount"
# A label is NOT the argument expression: the value after the colon keeps answering as itself, so the
# label's span cannot have swallowed it.
reject --project --type 10:22 -- "param 3"

# ---------------------------------------------------------------------------------------------------
# M6 B3a/B3b — METHOD CALL SITES, and the inside of a GENERIC body.
#
# Before B3 a method's uses were in the index for no type at all, generic or not, while its DECLARATION was
# — so rename offered itself and then rewrote the declaration alone, leaving a buffer that no longer
# compiled. And nothing inside a generic body was indexed, because instances are emitted from
# emitHeaderContent, before the loop that sets `_refUnit`.
#
# TWO instantiations, in a unit that is not the declaring one. That combination is the whole test: a
# one-file, one-instantiation fixture passes under designs that canonicalize the instance key onto the
# template, and those break the moment a second key shape exists.
FIXTURE="$ROOT/tests/query/generics/src/lib.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: M6 B3 generic members + method calls"
# A generic type's FIELD is ONE symbol: its declaration, both uses inside the template body, and the use
# through EACH instantiation. `Box<int32>` and `Box<bool>` resolve through different instances
# (`Box_int32__v`, `Box_bool__v`); only the template's own declaration node is common to both.
expect --project --refs 15:13 -- "lib.kama:15:13"        # the declaration
expect --project --refs 15:13 -- "lib.kama:17:36"        # `this.v` inside the generic BODY (B3b)
expect --project --refs 15:13 -- "lib.kama:19:42"        # and in a second method of the same template
expect --project --refs 15:13 -- "use.kama:12:7"         # through Box<int32>
expect --project --refs 15:13 -- "use.kama:17:7"         # through Box<bool> — the SAME symbol
# KR-134: the template's `T` is one declaration however many instances another unit makes, and every spelling of it
# in the template — a field's type, a parameter's, a return — refers to it.
expect --project --type 13:15 -- "type-param T"
expect --project --refs 13:15 -- "lib.kama:15:11"          # `public T v`
expect --project --refs 13:15 -- "lib.kama:19:27"          # `replace(T next)`
expect --project --def 24:3   -- "lib.kama:24:13"          # `fn T firstOr<T>` — the return type is the param
# ONE def-site however many instantiations exist: exactly one line names the declaration itself.
n=$("$KAMA" query "$(scope_for "$FIXTURE")" "$FIXTURE" --refs 15:13 2>&1 | grep -c "lib.kama:15:13")
if [ "$n" = 1 ]; then echo "  ok: two instantiations yield ONE def-site for the field"
else echo "  FAIL: expected 1 def-site line for the field, got $n" >&2; fail=1; fi
# A generic type's METHOD, likewise — and these are CALL sites, which is B3a.
expect --project --refs 17:16 -- "lib.kama:17:16"
expect --project --refs 17:16 -- "use.kama:13:17"
expect --project --refs 17:16 -- "use.kama:18:16"

FIXTURE="$ROOT/tests/query/generics/src/use.kama"
# From the call site: go-to-definition lands on the template's declaration, not on any instance, and hover
# names the member through the TEMPLATE (`Box.get`, never the instance's `Box__kama_of__int32__kama_end.get`).
expect --project --def 13:17  -- "lib.kama:17:16"
expect --project --type 13:17 -- "method Box.get"
expect --project --def 12:7   -- "lib.kama:15:13"
expect --project --type 12:7  -- "field v"
# A generic method's PARAMETER reaches its call-site label too (the A2 path, through a template body).
expect --project --def 19:15  -- "lib.kama:19:29"

FIXTURE="$ROOT/tests/query/generics/src/lib.kama"
# M6 B3g: an `import`'s symbol list is a REFERENCE. Renaming `Box` used to rewrite its declaration and its
# uses and leave `import genericprobe::{Box, …}` spelling the old name — the module then imports a symbol that no
# longer exists, so the rename breaks a file it did edit. Same class as B3a, across units.
expect --project --refs 13:11 -- "use.kama:7:23"
# M6 B3f: and the matching `export { Box, … };`, which was the other half of that same rename. This line
# was a `reject` from B3g until the grammar carried per-segment positions for the `::`-separated name
# lists — it was pinned as a FACT precisely so that closing the gap could not be silent.
expect --project --refs 13:11 -- "lib.kama:11:9"

# ---------------------------------------------------------------------------------------------------
# M6 B3f — the QUALIFIER of a `::`-separated name.
#
# `Color` in `Color::Green` had no position at all: a qualifier is a list of plain STRINGS, so there was
# no node to anchor an index entry to. Renaming the enum rewrote its declaration and every `case` arm and
# left every `Color::` spelling behind — the same silent under-apply as B3a, one level up. The grammar
# now carries a span per segment (CodeGenContext::listSegPos).
FIXTURE="$ROOT/tests/query/coverage/spellings.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo 'check-query: M6 B3f :: qualifier positions'
expect --def 59:14 -- "spellings.kama:14:10"     # `Color` in `Color::Green` -> the enum declaration
expect --def 62:15 -- "spellings.kama:16:10"     # `Shape` in `Shape::Circle(r: 7)`
expect --def 56:14 -- "spellings.kama:34:11"    # `Point` in `Point::origin()` — a static call's TYPE
expect --type 59:14 -- "enum Color"
# The qualifier is a USE of the type, so it must be in the type's reference set — that is what makes
# renaming the enum rewrite it. The member `Green` keeps its own separate symbol.
expect --refs 14:10 -- "spellings.kama:59:14"
expect --refs 14:10 -- "spellings.kama:59:4"     # the type ANNOTATION, indexed since M0
reject --refs 14:10 -- "spellings.kama:59:21"    # `Green` belongs to the enum MEMBER, not the enum

# ---------------------------------------------------------------------------------------------------
# M6 B3f — a MODULE path is a navigation target, never a rename target.
#
# In kama a module IS a folder (SPEC.md §Modules), so renaming one is a directory move rather
# than a symbol rename. `module:` keys therefore name NO def-site — which is what makes rename and
# find-references skip them with no extra flag — while go-to-definition opens the module, the same
# gesture clangd gives `#include` and gopls gives an import path.
FIXTURE="$ROOT/tests/query/imports.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

# ⚠️ The COLUMNS moved with the syntax, though the lines did not: `import { ` is nine characters where
# `import ` was seven, so every position inside an import shifted right by two.
echo 'check-query: M6 B3f module paths'
expect --def 6:14 -- "/lib/std/collections/"     # `collections` opens the module it names
expect --type 6:14 -- "module std::collections"
expect --type 6:9  -- "module std"               # a path PREFIX no file declares...
expect --def 6:9   -- "no definition"            # ...has nothing to open, as clangd answers a partial include
# There used to be two assertions here for the file naming its OWN module — `--type`/`--def` on its
# `namespace importsprobe;` declaration. Phase 2e deleted the keyword: a file's module is its folder, so
# there is no token in the source to hover or jump from, and the feature is gone rather than moved. What
# survives is above — a module path in an `import`, which is a real token and still navigates.
# The imported SYMBOL is a real symbol and keeps its own def-site (B3g) — the module key must not
# swallow it.
expect --type 6:32 -- "resource DynamicArray"

# ---------------------------------------------------------------------------------------------------
# M6 B3c — a contract method and its implementations are ONE renameable name.
#
# `fn int32 speak();` inside a `type contract` was indexed nowhere, and neither was any call dispatched
# through the contract's fat pointer, so renaming an implementation rewrote that one method and left the
# contract and every sibling implementation saying the old name.
#
# The fixture dispatches BOTH ways on purpose — `c.speak()` on the concrete type and `s.speak()` through
# `Owned<Speaker>` — because a fixture with only one of them passes under a design that gets the other
# wrong. The members keep SEPARATE def-sites (go-to-definition stays precise); only references and rename
# consult the group.
FIXTURE="$ROOT/tests/query/coverage/dispatch.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo 'check-query: M6 B3c contract methods'
# Renaming any of the contract method, both implementations, both direct calls and the fat-pointer call has to move
# all six — that is the GROUP, and rename asks for it (tools/check-lsp.sh pins the edits). Find-references does not
# (KR-134): it lists a symbol's own USES, and what implements a contract member is go-to-implementation's answer.
expect --refs 10:43 -- "dispatch.kama:10:43"    # the contract declaration
expect --refs 10:43 -- "dispatch.kama:38:26"    # s.speak() — through the fat pointer: a use of the contract member
reject --refs 10:43 -- "dispatch.kama:15:20"    # Cat's implementation is not a use of it…
expect --impl 10:43 -- "dispatch.kama:15:20"    # …it is what implements it
expect --impl 10:43 -- "dispatch.kama:20:20"    # Dog's
expect --impl 38:26 -- "dispatch.kama:20:20"    # and from the call through the contract
# From ONE implementation: its own uses — the concrete call that reaches it — not its siblings.
expect --refs 15:20 -- "dispatch.kama:34:21"    # c.speak()
reject --refs 15:20 -- "dispatch.kama:20:20"    # Dog's implementation
reject --impl 15:20 -- "dispatch.kama"          # a concrete method implements nothing below it
# Go-to-definition does NOT collapse onto the contract: a concrete-typed call lands on THAT type's
# implementation, and only a fat-pointer call — whose static type IS the contract — lands on the contract.
# This is the whole reason the group is a separate relation rather than a shared def-site.
expect --def 34:21 -- "dispatch.kama:15:20"
expect --def 34:33 -- "dispatch.kama:20:20"
expect --def 38:26 -- "dispatch.kama:10:43"
expect --type 10:43 -- "method speak"

# M6 B3h — a generic ARGUMENT is a reference to the type it names. `Speaker` inside `Owned<Speaker>`
# resolves in mangleElem and nowhere else, and mangleElem passed no `site`, so renaming the contract
# rewrote its declaration and its `implements` clauses and left every `Owned<Speaker>` spelling behind.
# Found by pulling on a `-` line the coverage oracle left over after B3c, not by anyone remembering it.
expect --refs 10:14 -- "dispatch.kama:37:10"    # `Owned<Speaker>` is a use of Speaker
expect --def 37:10  -- "dispatch.kama:10:14"    # ...and go-to-definition from it reaches the contract

# ---------------------------------------------------------------------------------------------------
# M6 B3 — the reference index's COVERAGE ORACLE.
#
# Every assertion above tests a spelling somebody thought of. That is exactly how a method's call sites
# stayed unindexed for the whole campaign: nobody thought of them, so nothing failed. `--coverage` asks the
# other question — for EVERY identifier the source spells, what does the index know? — and the answer is
# frozen in a checked-in table, so a gap is a diff rather than a discovery.
#
# The table is compared WHOLE, not by substring: a line silently disappearing is as much a regression as a
# line changing. Regenerate deliberately (never to "make the test pass") with:
#     ./kama query tests/query/coverage/<name>.kama --coverage > tests/query/coverage/<name>.coverage
# and justify every changed line in the commit message.
echo "check-query: M6 B3 index coverage"
for cov in "$ROOT"/tests/query/coverage/*.kama; do
    want="${cov%.kama}.coverage"
    name=$(basename "$cov")
    if [ ! -f "$want" ]; then
        echo "  FAIL: $name has no checked-in coverage table ($want)" >&2
        fail=1
        continue
    fi
    got="$tmp/$(basename "$want")"
    "$KAMA" query "$cov" --coverage > "$got" 2>/dev/null || true
    if diff -u "$want" "$got" > "$tmp/cov.diff" 2>&1; then
        echo "  ok: $name coverage table unchanged ($(wc -l < "$want" | tr -d ' ') identifiers)"
    else
        echo "  FAIL: $name coverage table changed — read the diff, then regenerate it ON PURPOSE:" >&2
        sed 's/^/      /' "$tmp/cov.diff" >&2
        fail=1
    fi
done

# KR-134 — a generic's parameters, its bounds, and calls through them. Each `T`/`N` is a declaration and every
# later spelling refers to it, scoped to its generic; a bound refers to its contract; a call through a bound lands on
# the contract's member, with an instance (`f`) or with none (`Bag`).
echo "check-query: generics — type and comptime parameters, bounds, calls through a bound"
FIXTURE="$ROOT/tests/query/coverage/generics.kama"
expect --def 8:31  -- "generics.kama:8:11"     # `T` in the signature
expect --def 8:42  -- "generics.kama:8:11"     # `T` declaring a local in the body
expect --def 9:63  -- "generics.kama:9:11"     # `foreach (T x in …)`
expect --def 12:40 -- "generics.kama:10:40"    # a comptime parameter read as a value
expect --def 8:86  -- "generics.kama:5:47"     # through the bound — though `f<Sq>` reaches `Sq.area`
expect --def 12:57 -- "generics.kama:5:47"     # through the bound, in a generic nothing instantiates
expect --def 23:48 -- "generics.kama:5:47"     # …and on an element of its comptime-sized `InlineArray` (KR-137)
expect --type 8:11 -- "type-param T: Shape + Copyable<T>"
expect --type 10:40 -- "comptime-param int32 N"
expect --refs 5:14 -- "generics.kama:8:14"     # a bound is a reference to its contract
expect --refs 8:11 -- "generics.kama:8:73"     # `sizeof(T)`
reject --refs 8:11 -- "generics.kama:9:31"     # `h`'s `T` is another declaration
expect --impl 5:47 -- "generics.kama:6:99"     # go-to-implementation: `Sq.area` implements `Shape.area`
expect --impl 9:86 -- "generics.kama:6:99"     # …and from a call through the bound

# KR-134 — go-to-implementation reaches every kind that can implement a contract: a value, a view, a payload-less
# enum's method and a `type adapter` block over primitives. Each was indexed nowhere before (the enum's method and the
# adapter's members had no def-site at all).
echo "check-query: go-to-implementation — values, views, enums, adapters"
FIXTURE="$ROOT/tests/contract_for_clause.kama"
expect --impl 7:14 -- "contract_for_clause.kama:14:11"   # Card (a value)
expect --impl 7:14 -- "contract_for_clause.kama:22:10"   # Window (a view)
expect --impl 7:14 -- "contract_for_clause.kama:27:10"   # Shade (an enum)
expect --impl 7:14 -- "contract_for_clause.kama:32:0"    # the adapter block over int8, int16
expect --impl 7:67 -- "contract_for_clause.kama:29:20"   # Shade.size
expect --impl 7:67 -- "contract_for_clause.kama:32:62"   # the adapter's size
expect --impl 35:42 -- "contract_for_clause.kama:25:20"  # through the bound in `sizeOf<T: Sized>`: Window.size
expect --def 29:20 -- "contract_for_clause.kama:29:20"   # the enum's method is a declaration now
FIXTURE="$ROOT/tests/box_iface.kama"
expect --impl 11:32 -- "box_iface.kama:11:14"             # a generic template implementing a generic contract (Deref<T>)

# KR-482 — a declaration's kind is what it IS, generic or not; a type says what it implements and a generic its
# parameters, each type spelled as `path` is. Measured at 0.9.1084: a view read `value`, an adapter block `class`, a
# generic resource `generic-type` naming neither its parameter nor its contracts, a generic function's signature had
# no `<T: Sized>`, and no entry named a contract at all.
echo "check-query: KR-482 kinds, heads, parameters, conformances"
expect --search Box --json -- '"kind":"resource","name":"Box"'
expect --search Box --json -- '"typeParams":[{"name":"T","bounds":[]}],"implements":[{"path":"Deref<T>"},{"path":"DerefMut<T>"},{"path":"HeapOwner<T>"}]'
expect --type 11:14 -- "resource Box: type resource Box<T> implements Deref<T>, DerefMut<T>, HeapOwner<T>"
FIXTURE="$ROOT/tests/contract_for_clause.kama"
expect --symbols --json -- '"kind":"view","name":"Window","exported":false,"signature":"type view Window implements Sized","implements":[{"path":"Sized"}]'
expect --symbols --json -- '"kind":"adapter","name":"adapter <int8, int16>","exported":false,"signature":"type adapter <int8, int16> implements Sized","implements":[{"path":"Sized"}]'
expect --symbols --json -- '"kind":"function","name":"sizeOf","exported":false,"signature":"fn int32 sizeOf<T: Sized>(T x)","typeParams":[{"name":"T","bounds":["Sized"]}]'
expect --symbols --json -- '"signature":"type contract Sized for value, view, enum, intrinsic"'
expect --type 35:9 -- "function sizeOf: fn int32 sizeOf<T: Sized>(T x)"
FIXTURE="$ROOT/tests/conditional_copyable.kama"   # a conditional conformance carries its condition
expect --search Cell --json -- '"signature":"type resource Cell<T> implements Copyable<This>(bare: give) when [T: Copyable<T>]"'
expect --search Cell --json -- '"implements":[{"path":"Copyable<Cell<T>>","when":[{"type":"T","bounds":["Copyable<T>"]}]}]'
FIXTURE="$ROOT/tests/generate_generic.kama"   # a `@generate` on a generic holds when the fields naming `T` do
expect --search Box --json -- '{"path":"Equatable<Box<T>>","when":[{"type":"T","bounds":["Equatable<T>"]}]}'
expect --search Box --json -- '{"path":"Hashable","when":[{"type":"T","bounds":["Hashable"]}]}'
FIXTURE="$ROOT/tests/cond_ctor_loop.kama"   # a concrete type's pinned contract names the type
expect --search V --json -- '"implements":[{"path":"Comparable<V>"}]'
FIXTURE="$ROOT/tests/constgen_value_type.kama"   # a generic enum, with a comptime parameter, implementing nothing
expect --search Cap --json -- '"kind":"enum","name":"Cap","exported":false,"signature":"type enum Cap<T> comptime(int32 N)","typeParams":[{"name":"T","bounds":[]}],"comptimeParams":[{"name":"N","type":"int32"}],"implements":[]'
FIXTURE="$ROOT/tests/adapter_contract_first.kama"   # a contract's `T is This`
expect --search Codec --json -- '"signature":"type contract Codec<T is This> for intrinsic","typeParams":[{"name":"T","bounds":[],"pinned":true}]'
# An adapter block over std's template is a conformance of each instance it admits; the one over a single instance
# (`<DynamicArray<uint8>>`) is not the template's, and stays on its own block's entry.
FIXTURE="$ROOT/tests/adapter_std_target_own_types.kama"
expect --search DynamicArray --deps --json -- '{"path":"Arg","when":[{"type":"T","bounds":["Arg"]}]}'
expect --symbols --json -- '"signature":"type adapter <DynamicArray<uint8>> implements Arg","implements":[{"path":"Arg"}]'

# ---------------------------------------------------------------------------------------------------
# MANY QUESTIONS, ONE ANALYSIS.
#
# `kama query` takes any number of modes per invocation and answers them from a single analysis. That is
# what the preload at the top of this file rides on, and it is a capability an agent uses directly, so it
# is pinned here rather than only implied by the guard getting faster.
#
# These run their own processes on purpose: each asserts something about the SHAPE of a whole invocation
# (delimiters, ordering, exit codes), which is not a thing runq's per-question cache can hold.
echo "check-query: multi-query (N questions, one analysis)"
MQ="$ROOT/tests/query/shapes.kama"

# Argv order IS answer order, and each answer is delimited by the question that produced it. Without the
# delimiter the six magic empties ("no definition", "no type", …) would be unattributable.
mq=$("$KAMA" query "$MQ" --def 6:11 --type 6:11 --refs 7:17 2>&1)
mq_order=$(printf '%s\n' "$mq" | grep '^## ' | tr '\n' '|')
if [ "$mq_order" = "## --def 6:11|## --type 6:11|## --refs 7:17|" ]; then
    echo "  ok: three questions answered in argv order, each delimited"
else
    echo "  FAIL: expected three '## ' delimiters in argv order, got: $mq_order" >&2; fail=1
fi
printf '%s\n' "$mq" | grep -qF "value Point" \
    && echo "  ok: the --type answer rides along in the batch" \
    || { echo "  FAIL: --type answer missing from the batch" >&2; fail=1; }

# A repeated flag is TWO questions, not last-wins. Before the question list existed, the second silently
# vanished — the bug this whole change is downstream of.
mq2=$("$KAMA" query "$MQ" --type 6:11 --type 7:17 2>&1)
if [ "$(printf '%s\n' "$mq2" | grep -c '^## ')" = 2 ] \
   && printf '%s\n' "$mq2" | grep -qF "value Point" \
   && printf '%s\n' "$mq2" | grep -qF "field x"; then
    echo "  ok: a repeated flag asks twice (not last-wins)"
else
    echo "  FAIL: --type 6:11 --type 7:17 did not answer both:" >&2
    printf '%s\n' "$mq2" | sed 's/^/      /' >&2; fail=1
fi

# ONE question prints exactly what it always did — no delimiter. Every assertion above, and any script a
# user already wrote, depends on this.
if "$KAMA" query "$MQ" --symbols 2>&1 | grep -q '^## '; then
    echo "  FAIL: a single question must not print a '## ' delimiter" >&2; fail=1
else
    echo "  ok: a single question is undelimited (output unchanged)"
fi

# Every coordinate is validated BEFORE any answer is printed: a partial batch that exits nonzero is worse
# than no batch, because a caller who checks the exit code has already consumed output that looks whole.
# `x=$(cmd)` carries cmd's status, so under `set -e` a deliberately-failing query would kill the guard
# outright. `|| mqrc=$?` is what keeps the nonzero exit observable instead of fatal.
mqrc=0
mqbad=$("$KAMA" query "$MQ" --def 6:11 --type bogus 2>/dev/null) || mqrc=$?
if [ "$mqrc" = 2 ] && [ -z "$mqbad" ]; then
    echo "  ok: a malformed L:C anywhere exits 2 with NO partial output"
else
    echo "  FAIL: --def 6:11 --type bogus gave rc=$mqrc and stdout '$mqbad' (want rc=2, empty)" >&2; fail=1
fi

# --json: a batch is the same envelope one level up, and each record carries the question it answers.
mqj=$("$KAMA" query "$MQ" --def 6:11 --symbols --json 2>/dev/null)
if printf '%s' "$mqj" | grep -qF '"mode":"batch"' \
   && printf '%s' "$mqj" | grep -qF '"ask":"--def 6:11"' \
   && printf '%s' "$mqj" | grep -qF '"ask":"--symbols"'; then
    echo "  ok: --json batch envelope carries an 'ask' echo per record"
else
    echo "  FAIL: --json batch envelope wrong: $mqj" >&2; fail=1
fi
if command -v python3 >/dev/null 2>&1; then
    if printf '%s' "$mqj" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["mode"]=="batch"; assert len(d["results"])==2; assert d["results"][0]["mode"]=="def"; assert d["results"][1]["mode"]=="symbols"' 2>/dev/null; then
        echo "  ok: --json batch parses, two records, in argv order"
    else
        echo "  FAIL: --json batch did not parse into two ordered records: $mqj" >&2; fail=1
    fi
fi
# A single question keeps the flat per-mode envelope — no "batch", no "ask".
mqj1=$("$KAMA" query "$MQ" --def 6:11 --json 2>/dev/null)
if printf '%s' "$mqj1" | grep -qF '"mode":"def"' && ! printf '%s' "$mqj1" | grep -qF '"ask"'; then
    echo "  ok: a single --json question keeps the flat envelope"
else
    echo "  FAIL: single --json question envelope changed: $mqj1" >&2; fail=1
fi

# ---------------------------------------------------------------------------------------------------
# KR-97 — a module `static`, a `comptime` constant and a `comptime fn`, at module, type and enum scope.
#
# None of them had a definition site until 0.9.462, so every question about one answered nothing — and the
# cost was not the silence. A TYPE's references missed every `Palette::K` and `Palette::scaled(…)`, so a
# rename of `Palette` rewrote its declaration, export and import and left each `Palette::` naming a type
# that no longer existed: a rename that breaks the build. tests/query/comptime/ is a two-module package —
# m/defs.kama declares every kind, main.kama uses each one across the import. Always asked at project
# scope: a bare query of either file is a loose build, which loads no import.
FIXTURE="$ROOT/tests/query/comptime/src/m/defs.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi

echo "check-query: KR-97 module statics, comptime constants and comptime fns"
# The outline lists each kind, spelled the way a use spells it. A `static` is not a `constant`: it is
# mutable. A `comptime fn` is not a `function`: calling one at run time is refused.
expect --project --symbols -- "5:13 static counter"
expect --project --symbols -- "6:15 constant LIMIT"
expect --project --symbols -- "7:18 comptime-fn twice"
expect --project --symbols -- "12:26 constant Palette::K"
expect --project --symbols -- "13:29 comptime-fn Palette::scaled"
expect --project --symbols -- "22:26 constant Suit::COUNT"
expect --project --symbols -- "23:29 comptime-fn Suit::squared"
expect --project --symbols -- "44:10 static g_op"
expect --project --type 5:13  -- "static counter"
expect --project --type 12:26 -- "constant Palette::K"
expect --project --type 13:29 -- "comptime-fn Palette::scaled"
# A module `static`: a write and a read in one statement, `+=`, and a CALL through one of `fnptr` type.
expect --project --def 47:4   -- "defs.kama:5:13"
expect --project --def 47:14  -- "defs.kama:5:13"
expect --project --refs 5:13  -- "defs.kama:48:4"
expect --project --refs 44:10 -- "defs.kama:50:21"
# A function bound BY NAME (`g_op = dbl;`) is a reference to it: renaming `dbl` used to leave this behind.
expect --project --refs 43:9  -- "defs.kama:49:11"
# A module `comptime`, wherever a constant can stand. The field's size is REPLACED by its value at
# collection, and a parameter type's size is a signature position, which is indexed as a type — so both
# needed their own path to the constant.
expect --project --refs 6:15  -- "defs.kama:11:31"      # a field's size
expect --project --refs 6:15  -- "defs.kama:53:35"      # a parameter type's size
expect --project --refs 6:15  -- "main.kama:2:17"       # the import list
expect --project --refs 6:15  -- "main.kama:12:24"      # a local's size
expect --project --refs 6:15  -- "main.kama:12:40"      # a fill count
expect --project --refs 6:15  -- "main.kama:17:50"      # a run-time read in another module
expect --project --refs 7:18  -- "defs.kama:3:16"       # a `comptime fn` in the export list...
expect --project --refs 7:18  -- "main.kama:2:32"       # ...and the import list
# A type's constant, and the TYPE through every `Palette::` qualifier — the half-applied rename.
expect --project --refs 12:26 -- "main.kama:17:32"
expect --project --refs 12:26 -- "main.kama:19:32"      # a return type's size
expect --project --refs 22:26 -- "main.kama:17:42"      # an enum's constant
expect --project --refs 9:11  -- "main.kama:17:23"
expect --project --refs 9:11  -- "main.kama:19:23"
expect --project --search counter -- "defs.kama:5:13 static counter"
expect --project --search scaled  -- "defs.kama:13:29 comptime-fn Palette::scaled"
expect --project --complete 50:4  -- "static	counter	int32"

FIXTURE="$ROOT/tests/query/comptime/src/main.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --project --def 2:17  -- "defs.kama:6:15"        # an import-list name
expect --project --def 17:23 -- "defs.kama:9:11"        # the qualifier in `Palette::K`
expect --project --def 17:32 -- "defs.kama:12:26"
expect --project --def 17:42 -- "defs.kama:22:26"
expect --project --search LIMIT -- "defs.kama:6:15 constant LIMIT"
expect --project --complete 17:50 -- "constant	LIMIT	int32"
expect --project --complete 17:50 -- "comptime-fn	twice	comptime fn int32 twice(n: int32)"
reject --project --complete 17:50 -- "counter"          # a `static` is file-private: never offered elsewhere
expect --project --complete 17:32 -- "comptime-fn	scaled	comptime fn int32 scaled(n: int32)"

# ...and every name INSIDE compile-time code, which is the half that needed a walk of its own. A `comptime fn`
# body is never emitted as C and a compile-time initializer is folded rather than emitted, and the interpreter
# that folds it reads only the branches it TAKES and never a `comptime fn` nobody calls — so recording from it
# would still have left a rename half-applied. The emitter walks this code for the index instead, the way it
# walks run-time code, with every diagnostic silenced (the interpreter reports compile-time errors).
FIXTURE="$ROOT/tests/query/comptime/src/m/defs.kama"
echo "check-query: KR-97 names inside compile-time code"
expect --project --refs 9:11  -- "defs.kama:13:58"      # `Palette::K` in the type's own `comptime fn`
expect --project --refs 9:11  -- "defs.kama:26:46"      # an enum member's value
expect --project --refs 9:11  -- "defs.kama:34:29"      # the branch the interpreter never takes
expect --project --refs 9:11  -- "defs.kama:38:44"      # a `comptime fn` nobody calls
expect --project --refs 9:11  -- "main.kama:5:22"       # a module constant's initializer, across the import
expect --project --refs 9:11  -- "main.kama:5:41"       # ...and the qualifier of its argument
expect --project --refs 6:15  -- "defs.kama:26:32"      # `Low = LIMIT`
expect --project --refs 6:15  -- "defs.kama:33:26"      # a loop bound in a comptime body
expect --project --refs 6:15  -- "defs.kama:34:21"
expect --project --refs 6:15  -- "defs.kama:38:36"
expect --project --refs 6:15  -- "defs.kama:40:22"      # a module `comptime assert`
expect --project --refs 6:15  -- "main.kama:4:32"       # a comptime call's argument
expect --project --refs 6:15  -- "main.kama:10:27"      # a local `comptime`
expect --project --refs 7:18  -- "defs.kama:33:58"      # a `comptime fn` called from another
expect --project --refs 7:18  -- "main.kama:4:23"       # ...and from a constant, across the import
expect --project --refs 13:29 -- "defs.kama:38:53"
expect --project --refs 13:29 -- "main.kama:5:31"
expect --project --refs 23:29 -- "defs.kama:34:54"      # `Suit::squared` on the untaken side
expect --project --refs 16:11 -- "defs.kama:31:4"       # a local's TYPE inside a comptime body...
expect --project --refs 18:16 -- "defs.kama:31:14"      # ...the ctor it calls...
expect --project --refs 17:17 -- "defs.kama:32:18"      # ...and a FIELD it reads: a run-time name, in compile-time code
expect --project --refs 30:29 -- "defs.kama:34:11"      # a comptime fn's parameter, read in its body
expect --project --refs 30:29 -- "main.kama:7:29"       # ...and named by a call's label, across the import
expect --project --def 33:64  -- "defs.kama:7:30"       # the label in `twice(n: i)` is `twice`'s `n`, not `walk`'s
FIXTURE="$ROOT/tests/query/comptime/src/main.kama"
expect --project --def 4:32  -- "defs.kama:6:15"
expect --project --def 5:50  -- "defs.kama:12:26"
expect --project --def 6:45  -- "defs.kama:22:26"
expect --project --def 7:24  -- "defs.kama:30:18"
expect --project --def 10:35 -- "main.kama:4:15"        # a module constant, read by a local `comptime`
expect --project --def 11:26 -- "main.kama:10:19"       # a local `comptime`, read by a `comptime assert`

# ---------------------------------------------------------------------------------------------------
# KR-103 — ONE mistake, ONE diagnostic, for a call's labels. Counted here because a `.msg` can only say a line
# is present, never that its twin is gone: a mistyped label used to answer "unknown argument name 'c' in call"
# AND "missing argument in call", naming neither the function nor the parameter — and two such calls on one
# line collapsed into one message, since the two read alike. Each now names the callee and the fix.
echo "check-query: KR-103 a mistyped label is one diagnostic"
lb=$("$KAMA" query "$ROOT/tests/xfail/arg_label_one_diagnostic.kama" --diagnostics 2>&1 || true)
if [ "$(printf '%s\n' "$lb" | grep -c ': error: ')" = 2 ] \
   && printf '%s\n' "$lb" | grep -qF '`add` has no parameter `c` — did you mean `b:`?' \
   && printf '%s\n' "$lb" | grep -qF '`add` has no parameter `d` — did you mean `b:`?'; then
    echo "  ok: two mistyped labels on one line are two diagnostics, each naming the callee and the fix"
else
    echo "  FAIL: expected exactly the two label diagnostics, got:" >&2
    printf '%s\n' "$lb" | sed 's/^/      /' >&2; fail=1
fi

# ---------------------------------------------------------------------------------------------------
# A call THROUGH a `fnptr` value reads that value. A call through a local, a parameter, a field or a bindable
# was indexed as nothing (a module `static` alone was), so a rename of the local left every call site behind — and
# the parameter `decode` below was typed as `std::encoding::hex::decode` wherever that module was compiled. And
# `F h = r.handler;` was refused, so the field read on line 10 was never emitted and never indexed either.
echo "check-query: calls through a fnptr value"
FIXTURE="$ROOT/tests/query/fnptr_calls.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --def 5:46  -- "fnptr_calls.kama:5:20"    # a parameter, called
expect --def 11:14 -- "fnptr_calls.kama:7:6"     # a local, called
expect --def 12:14 -- "fnptr_calls.kama:3:9"     # a module `static`, called
expect --def 13:16 -- "fnptr_calls.kama:4:26"    # a field, called
expect --def 10:12 -- "fnptr_calls.kama:4:26"    # a field, bound to a local
expect --def 15:14 -- "fnptr_calls.kama:14:27"   # a `BindableFunctionPtr` local, called
expect --refs 7:6  -- "fnptr_calls.kama:11:14"
expect --refs 4:26 -- "fnptr_calls.kama:13:16"
expect --refs 14:27 -- "fnptr_calls.kama:15:14"

# A parameter's passing mode is part of every signature a query gives. Up to 0.9.860 `--sighelp` and `--complete` showed
# `hit(written: Shot, read: Shot, copied: Shot)`, three parameters alike though one is written through, one read in
# place and one a copy, and the declaration gave no signature at all — so a tool reading a function's access off its
# signature had to parse kama itself.
echo "check-query: passing modes, and a declaration's signature"
FIXTURE="$ROOT/tests/query/modes.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --sighelp 10:8 -- "sig=hit(written: ref Shot, read: const ref Shot, copied: Shot) -> void"
expect --sighelp 12:9 -- "sig=fill(into: out int32) -> void"
expect --sighelp 13:43 -- "sig=a.doubled(other: const ref Shot) -> int32"
expect --complete 10:5 -- "fn void hit(written: ref Shot, read: const ref Shot, copied: Shot)"
expect --type 4:8 -- "function hit: fn void hit(ref Shot written, const ref Shot read, Shot copied)"   # the declaration
expect --type 10:4 -- "function hit: fn void hit(ref Shot written"                                     # ...and a call
expect --type 2:56 -- "method Shot.doubled: const fn int32 doubled(const ref Shot other)"
expect --symbols --json -- '"signature":"fn void fill(out int32 into)"'
expect --symbols --json -- '{"name":"read","mode":"ref","const":true,"hardware":false,"type":"Shot","path":"Shot"}'
expect --symbols --json -- '{"name":"copied","mode":"value","const":false,"hardware":false,"type":"Shot","path":"Shot"}'
expect --symbols -- "4:8 function hit"   # the text outline is unchanged

# KR-486 — `mode` is how the argument passes (`value`, `ref`, `out`), and the qualifiers `const` and `hardware` are
# fields of their own, as the grammar writes them apart (`const hardware ref T x`). Through 0.9.1100 the mode folded
# `const` into `ref` alone: a `const` parameter taken by value read `"mode":"value"` like a plain one, though a
# contract taken by value borrows the caller's object and `const` is what keeps it read-only. `hardware` was in no
# structured answer at all, and the declaration's text put it before `const`, an order the grammar refuses.
expect --symbols --json -- '{"name":"seen","mode":"value","const":true,"hardware":false,"type":"Shot","path":"Shot"}'
expect --symbols --json -- '{"name":"reg","mode":"value","const":true,"hardware":true,"type":"UnsafePtr<uint32>"'
expect --sighelp 16:47 -- "sig=peek(seen: const Shot) -> int32"
expect --sighelp 16:47 --json -- '{"name":"seen","mode":"value","const":true,"hardware":false,"type":"Shot"}'
expect --complete 16:43 -- "fn int32 peek(seen: const Shot)"
expect --type 15:10 -- "function peek: fn int32 peek(const Shot seen)"
expect --type 17:18 -- "function readReg: unsafe fn uint32 readReg(const hardware UnsafePtr<uint32> reg)"

# KR-360 — a query names each type by the declaration it resolved to (`path`, beside the spelling `type`), says
# whether a symbol is exported, and marks a `default ctor`. A tool generating code from query results had to repeat
# module resolution to tell a program's own `Duration` from std's, and learned that a type was unexported, or which
# ctor `T.default()` runs, only from a build that failed in the code it generated. tests/query/paths/ is a package
# whose `geo` module declares a `Duration` of its own beside the std one `app.kama` imports.
echo "check-query: resolved type paths, exported, the default ctor"
FIXTURE="$ROOT/tests/query/paths/src/app.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --project --symbols --json -- '{"name":"s","mode":"ref","const":false,"hardware":false,"type":"Spin","path":"pathsproj::geo::Spin"}'
expect --project --symbols --json -- '{"name":"d","mode":"ref","const":true,"hardware":false,"type":"Duration","path":"std::time::Duration"}'
expect --project --symbols --json -- '"path":"std::collections::DynamicArray<pathsproj::geo::Spin>"'   # a type argument
expect --project --symbols --json -- '"returnsPath":"pathsproj::geo::Spin"'
expect --project --symbols --json -- '"name":"step","exported":false'                                  # no `export` list
FIXTURE="$ROOT/tests/query/paths/src/geo/geo.kama"
expect --project --symbols --json -- '{"name":"d","mode":"ref","const":true,"hardware":false,"type":"Duration","path":"pathsproj::geo::Duration"}'
expect --project --symbols --json -- '"kind":"value","name":"Spin","exported":true'
expect --project --symbols --json -- '"kind":"value","name":"Hidden","exported":false'
expect --project --symbols --json -- '"name":"x","container":"Hidden","exported":false'               # a member of one
expect --project --symbols --json -- '"name":"Spin.make","container":"Spin","exported":true,"signature":"default ctor make()"'
expect --project --symbols --json -- '"signature":"ctor fast()"'
expect --project --type 5:68 -- "ctor Spin.make: default ctor make()"

# KR-520 — a field answers its type as a parameter does (`type`, `path`, and a `signature` the hover reads), and where a
# serialization derive reads it, `wire`: the name and id a backend writes, defaults applied, from the derive's own
# table, or `skip`. Up to 0.9.1135 a field answered its place and name alone, and `--type` read `field head`.
echo "check-query: a field's type and wire addressing"
FIXTURE="$ROOT/tests/query/fields.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --symbols --json -- '"name":"head","container":"Looker","exported":true,"signature":"Ref head","type":"Ref","path":"Ref","wire":{"name":"wire","id":0,"default":false,"deprecated":false}}'
expect --symbols --json -- '"name":"count","container":"Looker","exported":true,"signature":"int32 count","type":"int32","path":"int32","wire":{"skip":true}}'
expect --symbols --json -- '"name":"nine","container":"Looker","exported":true,"signature":"int32 nine","type":"int32","path":"int32","wire":{"name":"nine","id":9,'
expect --symbols --json -- '"name":"later","container":"Looker","exported":true,"signature":"int32 later","type":"int32","path":"int32","wire":{"name":"later","id":3,"default":true,"deprecated":false}}'
expect --symbols --json -- '"wire":{"name":"old","id":4,"default":false,"deprecated":true}}'
expect --symbols --json -- '"name":"refs","container":"Plain","exported":false,"signature":"DynamicArray<Ref> refs","type":"DynamicArray<Ref>","path":"std::collections::DynamicArray<Ref>"}'   # no derive, no wire
expect --symbols --json -- '"name":"held","container":"Box","exported":true,"signature":"T held","type":"T","path":"T","wire":{"name":"held","id":0,'
expect --symbols --json -- '"wire":{"name":"radius","id":1,'                                          # a leaf, along its chain
expect --symbols --json -- '"name":"label","container":"Ring","exported":false,"signature":"string label","type":"string","path":"string","wire":{"name":"label","id":3,'
expect --symbols --json -- '"name":"damage","container":"Shot.Hit","exported":true,"signature":"float32 damage","type":"float32","path":"float32"}'
expect --search label --json -- '"kind":"field","name":"label","container":"Ring","exported":false,"signature":"string label"'
expect --type 15:36 -- "field head: Ref head"
expect --type 51:35 -- "field damage: float32 damage"

# KR-521 — so does every binding, at its declaration and at a use: its type, with the words written before it. A `match`
# binding's is its payload field's, through the subject's instance; in a generic body, the template's spelling, whichever
# instance was walked last. Up to 0.9.1136 `--type` (and so the hover) read `param at` and `local l`.
echo "check-query: a parameter's and a local's type"
expect --type 21:28 -- "param at: Ref at"
expect --type 21:45 -- "param at: Ref at"                                     # a use
expect --type 54:11 -- "local l: Looker l"
expect --type 70:26 -- "param into: ref Looker into"
expect --type 79:4  -- "param into: ref Looker into"
expect --type 70:60 -- "param refs: const ref DynamicArray<Ref> refs"
expect --type 71:16 -- "local seed: const int32 seed"
expect --type 80:11 -- "local sum: int32 sum"
expect --type 73:15 -- "local i: int32 i"                                     # a `for` counter
expect --type 74:27 -- "local r: const ref Ref r"                             # a `foreach` binding
expect --type 76:45 -- "local d: float32 d"                                   # a `match` binding
expect --type 78:46 -- "local got: Ref got"                                   # ...of a generic union's instance
expect --type 82:15 -- "param x: T x"
expect --type 82:22 -- "local y: T y"
reject --type 82:15 -- "int32"
reject --type 82:15 -- "bool"
expect --type 83:70 -- "local v: U v"                                         # a `match` binding in a generic body
expect --type 85:30 -- "local part: View<int32> part"                         # a `parallel_for` chunk
expect --type 85:74 -- "local e: ref int32 e"

# KR-598 — a constant answers its type as a field does, and its value as the build bakes it: an integer past ±2^53 as a
# string, a float by its shortest exact spelling (a float32's as a float32), NaN and the infinities as strings, a case by
# its name, a table, a value type and a case with a payload whole, a null pointer as null, a function by its name. A
# `static` answers its type and no value. Up to 0.9.1229 a constant answered its place and name alone.
echo "check-query: a constant's type and value"
FIXTURE="$ROOT/tests/query/constants.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --symbols --json -- '"name":"COUNT","exported":true,"signature":"comptime int32 COUNT = 2","type":"int32","path":"int32","value":2}'
expect --symbols --json -- '"name":"BIG","exported":true,"signature":"comptime int64 BIG = 9007199254740993","type":"int64","path":"int64","value":"9007199254740993"}'
expect --symbols --json -- '"signature":"comptime uint64 HUGE = 18446744073709551615","type":"uint64","path":"uint64","value":"18446744073709551615"}'
expect --symbols --json -- '"signature":"comptime int8 SMALL = -3","type":"int8","path":"int8","value":-3}'
expect --symbols --json -- '"signature":"comptime float64 RATIO = 0.1234567","type":"float64","path":"float64","value":0.1234567}'
expect --symbols --json -- '"signature":"comptime float32 THIRD = 0.1","type":"float32","path":"float32","value":0.1}'
expect --symbols --json -- '"signature":"comptime float64 NOPE = nan","type":"float64","path":"float64","value":"nan"}'
expect --symbols --json -- '"signature":"comptime float64 FAR = inf","type":"float64","path":"float64","value":"inf"}'
expect --symbols --json -- '"signature":"comptime bool ON = true","type":"bool","path":"bool","value":true}'
expect --symbols --json -- '"signature":"comptime Color TINT = Color::Green","type":"Color","path":"Color","value":"Green"}'
expect --symbols --json -- '"signature":"comptime InlineArray<int32>#(3) TABLE","type":"InlineArray<int32>#(3)","path":"InlineArray<int32>#(3)","value":[1,2,3]}'
expect --symbols --json -- '"signature":"comptime Perm ORIGIN","type":"Perm","path":"Perm","value":{"bits":4}}'
expect --symbols --json -- '"signature":"comptime Pick TWO","type":"Pick","path":"Pick","value":{"case":"Two","a":3,"b":4}}'
expect --symbols --json -- '"signature":"comptime UnsafePtr<uint8> NIL = null","type":"UnsafePtr<uint8>","path":"UnsafePtr<uint8>","value":null}'
expect --symbols --json -- '"signature":"comptime Op DOUBLE = twice","type":"Op","path":"Op","value":"twice"}'
expect --symbols --json -- '"kind":"static","name":"counter","exported":false,"signature":"static int32 counter","type":"int32","path":"int32"}'
expect --symbols --json -- '"name":"Model::next","container":"Model","exported":true,"signature":"comptime int32 next = 5","type":"int32","path":"int32","value":5}'
expect --symbols --json -- '"name":"Box::empty","container":"Box","exported":true,"signature":"comptime uint32 empty = 7","type":"uint32","path":"uint32","value":7}'
expect --search TINT --json -- '"kind":"constant","name":"TINT","exported":true,"signature":"comptime Color TINT = Color::Green"'
expect --type 6:15  -- "constant COUNT: comptime int32 COUNT = 2"
expect --type 52:24 -- "constant COUNT: comptime int32 COUNT = 2"                 # a use
expect --type 53:21 -- "constant Model::next: comptime int32 next = 5"
expect --type 52:4  -- "static counter: static int32 counter"
# KR-599 — a compile-time text is a JSON string in `value`, and its signature spells it as kama reads it back. A contract's
# required constant answers its type and no value; a read through a bound (`T::extension`) goes to it, and each
# implementer's constant implements it.
expect --symbols --json -- '"name":"FORMAT","exported":true,"signature":"comptime string FORMAT = \"glTF\"","type":"string","path":"string","value":"glTF"}'
expect --symbols --json -- '"signature":"comptime string QUOTED = \"say \\\"hi\\\"\\tglTF\\n\"","type":"string","path":"string","value":"say \"hi\"\tglTF\n"}'
expect --symbols --json -- '"name":"Format::extension","container":"Format","exported":true,"signature":"comptime string extension","type":"string","path":"string"}'
expect --type 71:42 -- "constant Format::extension: comptime string extension"
expect --def  71:42 -- "constants.kama:62:49"
expect --refs 62:49 -- "constants.kama:71:42"
expect --impl 62:49 -- "constants.kama:66:27"

# KR-540 — `this` answers for the type around it: hover gives the receiver as the member receives it, go-to-definition the
# type's declaration, find-references the type's references; a rename is refused there (check-lsp.sh). Up to 0.9.1174
# `this` was in the index nowhere, and a `fn void` method's `void` spanned the whole method, so a cursor on `this` (or
# anywhere else in the body) answered `value void`.
echo "check-query: \`this\` and a \`void\` method's body"
FIXTURE="$ROOT/tests/query/receivers.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --type 5:25  -- "this: P"                      # a ctor
expect --type 6:28  -- "this: P"                      # an ordinary method returning `void`
reject --type 6:28  -- "void"
expect --type 7:42  -- "this: const P"                # a `const fn`
expect --type 12:49 -- "this: Shared<N>"              # a `shared fn`: the handle
expect --type 12:62 -- "this: Shared<N>"              # ...in `this.k` too
expect --type 13:50 -- "this: const Shared<N>"        # a `shared const fn`
expect --type 14:41 -- "this: N"                      # a `give fn`
expect --type 15:11 -- "this: N"                      # a destructor
expect --type 19:26 -- "this: Box<T>"                 # a generic type, as written
expect --type 25:70 -- "this: Fx#(F)"                 # an operator, on a type with a comptime parameter
expect --type 28:75 -- "this: const Side"             # an enum's method
expect --type 30:74 -- "this: int32"                  # an adapter with one target
expect --type 31:92 -- "this: This"                   # ...with several
expect --def  6:28  -- "receivers.kama:3:11"          # -> the type's declaration
expect --def  12:49 -- "receivers.kama:9:14"
expect --def  19:26 -- "receivers.kama:17:11"
expect --def  30:74 -- "builtin.kama:"                # a built-in target -> its documentation, as `int32` itself
expect --refs 6:28  -- "receivers.kama:34:4"          # -> the type's references
reject --refs 3:11  -- "receivers.kama:6:28"          # ...and a `this` is not one of them
expect --type 6:14  -- "value void"                   # the `void` itself
reject --type 6:27  -- "void"                         # the body around a `this`
reject --type 6:4   -- "void"                         # `public`

# A `Deref<T>` wrapper's private member named like its object's is passed for the object's where the site may not name
# it, as the compiler passes it (KR-663). Through 0.9.1272 completion after `w.twin(by: 1).` offered the wrapper's
# private `twin()`'s `Other`, and signature help showed its `(a:, b:)`, while the program calls `Counter`'s.
echo "check-query: a wrapper's private member is passed for its object's"
FIXTURE="$ROOT/tests/query/deref_private.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --complete 21:28 -- "field	n	int32"                 # `w.twin(by: 1).|`: `Counter`'s result
reject --complete 21:28 -- "field	z"
expect --complete 21:36 -- "field	y	int32"                 # `w.o.|`: `Counter`'s field `o`, a `Leaf`
reject --complete 21:36 -- "field	z"
expect --sighelp  21:21 -- "sig=w.twin(by: int32) -> Counter"
expect --complete 17:48 -- "field	z	int32"                 # inside `Wrap`: its own `o` and `twin`
expect --sighelp  17:62 -- "sig=this.twin(a: int32, b: int32) -> Other"

# Down a chain of `Deref` handles, the outer handle's private member is passed for one two steps in, as the compiler passes
# it (KR-664). Through 0.9.1274 completion after `w.twin(by: 1).` offered `Wrap`'s private `twin()`'s `Other`, after `w.o.`
# `Other`'s `z`, and signature help `(a:, b:)`, while the program reads `Counter`'s, past `Mid`, which has neither.
echo "check-query: a handle's private member is passed for one further down its chain"
FIXTURE="$ROOT/tests/query/deref_chain.kama"
if [ ! -f "$FIXTURE" ]; then echo "check-query: missing $FIXTURE" >&2; exit 1; fi
expect --complete 26:28 -- "field	n	int32"                 # `w.twin(by: 1).|`: `Counter`'s result
reject --complete 26:28 -- "field	z"
expect --complete 26:36 -- "field	y	int32"                 # `w.o.|`: `Counter`'s field `o`, a `Leaf`
reject --complete 26:36 -- "field	z"
expect --complete 26:16 -- "field	n	int32"                 # `w.|`: `Counter`'s members, two steps in
expect --sighelp  26:21 -- "sig=w.twin(by: int32) -> Counter"
expect --type     26:28 -- "field n: int32 n"
expect --def      26:28 -- "deref_chain.kama:7:17"

# An argument naming nothing is one diagnostic, and an indexed one names the name. Counted for KR-103's reason.
echo "check-query: an unresolved argument is one diagnostic"
ua=$("$KAMA" query "$ROOT/tests/xfail/unresolved_argument_one_diagnostic.kama" --diagnostics 2>&1 || true)
if [ "$(printf '%s\n' "$ua" | grep -c ': error: ')" = 2 ] \
   && printf '%s\n' "$ua" | grep -qF 'cannot resolve `nosuch`' \
   && printf '%s\n' "$ua" | grep -qF 'cannot resolve `missing`'; then
    echo "  ok: two unresolved names are two diagnostics, and neither draws a follow-on"
else
    echo "  FAIL: expected exactly the two cannot-resolve diagnostics, got:" >&2
    printf '%s\n' "$ua" | sed 's/^/      /' >&2; fail=1
fi

if [ "$fail" != 0 ]; then echo "check-query: FAILED" >&2; exit 1; fi
echo "check-query: OK"
