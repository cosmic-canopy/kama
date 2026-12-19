#!/bin/sh
# run-checks.sh — run the tools/check-*.sh guards. ONE runner, used by BOTH `./dev check` and
# run_tests.sh.
#
# It used to be two implementations of the same list: a glob in `./dev`, and 22 hand-written
# `if sh tools/check-X.sh; then pass=…` blocks in run_tests.sh. They had already drifted —
# check-agents.sh was in one and not the other, with no comment saying why — which is exactly the
# failure the repo's glob-enrolment rule exists to prevent. Now there is one list, and it is the glob.
#
# It also runs them in PARALLEL. They are independent scripts; run serially they were ~73s of a 187s
# native leg with nine cores idle, and the block sits BEFORE the fixture fan-out, so nothing else was
# using them either.
#
# POSIX sh on purpose. run_tests.sh is bash but must stay bash-3.2-compatible (macOS ships 3.2), and
# that is where the last concurrency bug came from: `wait -n` is bash 4.3+ and `$EPOCHREALTIME` is
# bash 5, so a gate written with them FAILED OPEN on the host and throttled nothing (fixed in
# 69c1123). Writing the pool in sh, with neither, makes that class of bug unrepresentable.
#
# WHICH GUARDS RUN WHERE. Nearly every guard is native-only, because it asserts something
# target-agnostic — the emitted C, a transpile, the grammar, a doc, the packaging surface — and
# re-running it under the SAN and WASM legs would re-prove the same claim about the same host binary.
# So `native` is the DEFAULT, and a guard that needs otherwise says so in its own header:
#
#   # check-legs: native san    which suite legs this guard belongs to. Default: native.
#   # check-heavy: yes          builds a second compiler, or writes to the worktree / $ROOT/.git.
#                               Excluded from run_tests.sh's set; under --all it runs ALONE, after
#                               the pool has drained.
#
# Markers live in the guard, not in a list here, so a new tools/check-*.sh still joins the gate with
# nothing to update: in its header, the comment block above its first line of code, and nowhere below it.
# Two guards are heavy today, check-no-inheritance.sh and check-compiler-asan.sh; CI runs the second in a
# job of its own (.github/workflows/ci.yml), the only place it runs on every push.
#
# THE CONCURRENCY CONTRACT for a guard, since they now share a machine: work in a private
# `mktemp -d`, do not write into the worktree, do not `cd` outside a subshell, and resolve the
# compiler through $KAMA (this runner exports an absolute one) rather than the ./kama symlink —
# which check-no-inheritance.sh repoints while it runs. A guard that cannot honor that needs
# `# check-heavy: yes`.
set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

# Guards `cd` — into their own tmp dir, into tree-sitter-kama/, into an installed test project — so
# the binary they inherit MUST be absolute. run_tests.sh sets ROOT="." and its $KAMA is therefore
# "./out/…"; it does not export it, and it must not start.
case "$KAMA" in
    /*) ;;
    *)  KAMA=$(CDPATH= cd -- "$(dirname -- "$KAMA")" && pwd)/$(basename "$KAMA") ;;
esac
export KAMA

LEG=native; ALL=0; LIST=0; TALLY=; JOBS=
while [ $# -gt 0 ]; do
    case "$1" in
        --leg)   LEG="$2";   shift 2 ;;
        --all)   ALL=1;      shift ;;   # include `# check-heavy:` guards — the pre-commit gate does
        --list)  LIST=1;     shift ;;   # print the enrolled set and exit: makes the leg rules testable
        --tally) TALLY="$2"; shift 2 ;; # write "<pass> <fail>" here, for run_tests.sh's counters
        --jobs)  JOBS="$2";  shift 2 ;;
        *) echo "run-checks.sh: unknown argument: $1" >&2; exit 2 ;;
    esac
done
[ -n "$JOBS" ] || JOBS="${KAMA_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

# --- preflight: the tools the guards compare WITH ---------------------------------------------------
# A guard that cannot find `diff` does not report a missing tool. It reports the COMPARISON as failed.
# That is how a clean tree said "the binary's AGENTS.md differs from agents/AGENTS.md" on the Windows
# leg: msys2's base install carries neither diffutils nor git, CI installed neither, and nine guards
# blamed the repository for it — a confident, specific, wrong diagnosis in place of "diff: not found".
#
# So ask once, here, and name the tool. These are the ones no guard can work around: `diff`/`cmp` are how
# a generated file is checked against its committed copy, `git` is how check-editors.sh resolves the
# commits editor/zed/extension.toml pins and how check-packages.sh serves a `file://` dep, and `perl` is how
# check-analysis-scaling.sh times `kama check` to the millisecond under a cap, which neither POSIX sh nor
# macOS's `date` can. msys2's `git` used to pull perl in; when a newer `git` stopped (CI #622, 2026-12-16),
# that guard said only "FAILED (exit 127)".
missing=
for t in diff cmp git perl; do
    command -v "$t" >/dev/null 2>&1 || missing="$missing $t"
done
if [ -n "$missing" ]; then
    echo "run-checks.sh: missing required tool(s):$missing" >&2
    echo "  the guards compare files and resolve commits with these; without them they report" >&2
    echo "  false content failures instead of saying the tool is absent." >&2
    echo "  msys2: pacman -S diffutils git perl   |   debian: apt-get install diffutils git perl" >&2
    exit 2
fi

# This pool is already $JOBS wide and several guards call `kama build`, so `kama build`'s own `-j` must
# not fan out underneath it — same reasoning as run_tests.sh. Overridable so check-build-jobs.sh (which
# passes -j on the command line, where it wins) still measures what it means to.
export KAMA_BUILD_JOBS="${KAMA_BUILD_JOBS:-1}"

# Read a marker from the guard's OWN header: its leading comment block, every line before its first line of code, so
# a script that writes the markers out (a heredoc, a probe) cannot set one. Until 2026-12-19 this read the first 40
# lines, and check-compiler-asan.sh's `check-heavy` sat on line 41 from the day it landed: the guard meant to run alone
# ran in every pool, and outgrew the Linux leg (KR-574). A marker line below the header is refused at enrolment.
header_end() { awk 'NR > 1 && !/^#/ && !/^[[:space:]]*$/ { print NR - 1; found = 1; exit } END { if (!found) print NR }' "$1"; }
marker() { sed -n "1,$3{s/^# *$2: *//p;}" "$1" | head -1; }

# --- enrolment: the glob IS the list ---------------------------------------------------------------
sel=          # every enrolled guard, in glob order — the PRINT order
par=          # runs in the pool
exc=          # runs alone, after the pool
for g in "$ROOT"/tools/check-*.sh; do
    hdr=$(header_end "$g")
    stray=$(awk -v h="$hdr" 'NR > h && /^# *check-(legs|heavy):/ { print NR; exit }' "$g")
    if [ -n "$stray" ]; then
        echo "run-checks.sh: tools/$(basename "$g") declares a marker on line $stray, below its header (lines 1-$hdr)," >&2
        echo "  where it is not read: move it into the comment block above the guard's first line of code." >&2
        exit 2
    fi
    legs=$(marker "$g" check-legs "$hdr"); [ -n "$legs" ] || legs=native
    case " $legs " in *" $LEG "*) ;; *) continue ;; esac
    heavy=$(marker "$g" check-heavy "$hdr")
    if [ -n "$heavy" ] && [ "$heavy" != no ]; then
        [ "$ALL" = 1 ] || continue
        exc="$exc $g"
    else
        par="$par $g"
    fi
    sel="$sel $g"
done

if [ "$LIST" = 1 ]; then
    for g in $sel; do echo "tools/$(basename "$g")"; done
    exit 0
fi

WORK=$(mktemp -d) || exit 2
running=                # live pool PIDs; the interrupt trap needs them, so declare before the trap
trap 'rm -rf "$WORK"' EXIT
# A bare Ctrl-C would otherwise leave the pool running, orphaned and writing into a directory that is
# about to be deleted. Take the whole pool down with us.
trap 'trap - EXIT; for _p in $running; do kill "$_p" 2>/dev/null; done; rm -rf "$WORK"; exit 130' INT TERM

# --- one guard --------------------------------------------------------------------------------------
# Writes <name>.log / .rc / .sec and NOTHING to stdout. Results are printed later, in glob order, so a
# parallel run's output is diffable against a serial one.
HAVE_TIME=0; [ -x /usr/bin/time ] && HAVE_TIME=1
run_one() {
    _g=$1; _n=$(basename "$_g" .sh)
    # A private package store per guard. Nothing in the tree needs the developer's real ~/.kama/store
    # (check-query/check-lsp install only `path` deps, which never reach it), but making it structural
    # means a future git/url dep in any guard cannot race another guard — or the user's own store.
    # HOME is deliberately NOT overridden: npm and the tree-sitter CLI cache under it, and
    # check-toolchain.sh already isolates its own.
    KAMA_STORE="$(kama_native_path "$WORK")/store/$_n"; export KAMA_STORE
    if [ "$HAVE_TIME" = 1 ]; then
        # `-p` prints "real <sec>" on ITS stderr; the inner sh redirects the guard's own stdout+stderr
        # into the log before exec, so the two never mix. Exit status passes through (verified: macOS
        # and GNU coreutils both).
        /usr/bin/time -p sh -c 'exec sh "$0" >"$1" 2>&1' "$_g" "$WORK/$_n.log" 2>"$WORK/$_n.time"
        echo $? >"$WORK/$_n.rc"
        awk '/^real/{print $2; exit}' "$WORK/$_n.time" >"$WORK/$_n.sec"
    else
        _t0=$(date +%s)
        sh "$_g" >"$WORK/$_n.log" 2>&1
        echo $? >"$WORK/$_n.rc"
        echo $(( $(date +%s) - _t0 )) >"$WORK/$_n.sec"
    fi
}

# --- the pool -----------------------------------------------------------------------------------------
# No `jobs -rp` (job control is off in a non-interactive sh) and no `wait -n` (bash 4.3+, and it returns
# the finished job's exit status, which is how the old gate punched a hole in its own cap). Keep live PIDs
# in a string and reap them with `kill -0`. ~23 guards, so a 50ms poll costs nothing.
gate() {
    while :; do
        alive=; n=0
        for p in $running; do
            if kill -0 "$p" 2>/dev/null; then alive="$alive $p"; n=$((n+1)); fi
        done
        running=$alive
        [ "$n" -lt "$JOBS" ] && return 0
        sleep 0.05
    done
}

# --- the worktree contract, held down for the whole pool ------------------------------------------------
# Every guard is hermetic by its own account, so a guard that writes into the worktree anyway is invisible
# to all of them — including check-clean-tree.sh, which only looks inside its own mktemp dir. That is how an
# empty `a.o` kept appearing in the repo root after `./dev check` for weeks, was committed once, and was
# blamed on a "parallel interaction" when one guard wrote it every time (KR-86: `zig cc --version`). So the
# runner lists the untracked files before the pool and after it, and a new one fails the run by name.
# Heavy guards run after this check: writing to the worktree is what makes a guard heavy.
untracked() { git -C "$ROOT" ls-files --others --exclude-standard 2>/dev/null | LC_ALL=C sort; }
untracked >"$WORK/untracked.before"

wall0=$(date +%s)
for g in $par; do gate; run_one "$g" & running="$running $!"; done
for p in $running; do wait "$p" 2>/dev/null; done     # explicit PIDs, never a bare `wait`
untracked >"$WORK/untracked.after"
strays=$(LC_ALL=C comm -13 "$WORK/untracked.before" "$WORK/untracked.after")
for g in $exc; do ( run_one "$g" ); done              # alone, last: it repoints ./kama while it builds
                                                      # (subshell: run_one exports KAMA_STORE)
wall=$(( $(date +%s) - wall0 ))

# --- results, in glob order ----------------------------------------------------------------------------
p=0; f=0; rc=0
for g in $sel; do
    n=$(basename "$g" .sh)
    printf '%s: ' "tools/$n.sh"
    grc=$(cat "$WORK/$n.rc" 2>/dev/null || echo 137)   # no .rc == killed (OOM/signal) == a failure
    if [ "$grc" = 0 ]; then
        last=$(tail -1 "$WORK/$n.log" 2>/dev/null); [ -n "$last" ] || last=OK
        echo "$last"; p=$((p+1))
    else
        echo "FAILED (exit $grc)"; cat "$WORK/$n.log" 2>/dev/null
        f=$((f+1)); rc=1
    fi
done
if [ -n "$strays" ]; then
    echo "run-checks.sh: FAILED — the guard pool wrote into the worktree (find the writer; do NOT add a"
    echo "  .gitignore pattern — AGENTS.md). New untracked file(s):"
    printf '%s\n' "$strays" | sed 's/^/    /'
    f=$((f+1)); rc=1
fi

# --- timing: which guards actually cost, so the block stays honest as guards are added --------------
# `cpu` is the summed guard wall-clock, so cpu/wall is the parallel speedup actually achieved. The slowest
# guard is the floor: the pool can never finish sooner than its longest member.
cpu=$(for g in $sel; do n=$(basename "$g" .sh); cat "$WORK/$n.sec" 2>/dev/null; done \
      | awk '{s+=$1} END{printf "%.0f", s}')
echo "----"
printf 'checks: %d passed, %d failed  (%ss wall, %ss summed). slowest:\n' "$p" "$f" "$wall" "$cpu"
for g in $sel; do n=$(basename "$g" .sh); printf '%s %s\n' "$(cat "$WORK/$n.sec" 2>/dev/null || echo 0)" "$n"; done \
  | sort -rn | head -8 | while read -r s nm; do printf '  %7ss  %s\n' "$s" "$nm"; done

[ -n "$TALLY" ] && echo "$p $f" >"$TALLY"
exit $rc
