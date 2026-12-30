#!/bin/sh
# check-run-exit.sh — `kama run` forwards the program's exit status, INCLUDING a death by signal.
#
# A trap aborts the process (SIGABRT), which leaves no exit code, and the driver read the wait status with
# WEXITSTATUS alone — 0 for a signal. So `kama run` of a program that trapped printed the trap and reported
# SUCCESS, while the same binary run directly exited 134. Found by a mutation check on tests/net_addr_v6
# (0.9.371). The fixture harness runs built binaries, so no fixture could see it.
#
# The claim checked is "same status as the binary run directly", not a number: 134 on POSIX, and whatever
# abort() exits with on Windows, where system() already returned the code.
#
# On POSIX it also holds what lies between the two: a SIGTERM sent to `kama run`, as a supervisor or `docker stop` sends it,
# reaches the program, whose own end is the run's, and the run's directory goes; and an argument arrives as it was given.
# Through 0.9.1407 kama ended alone there, and a shell read the arguments.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-run-exit: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

cat > "$tmp/trap.kama" <<'KAMA'
fn uint8 main() {
    InlineArray<int32>#(2) a = [0; 2];
    int32 i = 2;
    return cast<uint8>(a[i]);   // out of bounds: traps in a debug build
}
KAMA
cat > "$tmp/seven.kama" <<'KAMA'
fn uint8 main() { return 7; }
KAMA

"$KAMA" build "$tmp/trap.kama" -o "$tmp/trap" >/dev/null 2>&1
# The runs build in a temp directory of their own, which must be empty afterwards: each `kama run` used to leave an
# object cache there, `.kama-cache/kama-run-<pid>/`, named for a process no later build shares.
mkdir "$tmp/runtmp"
TMPDIR=$(kama_native_path "$tmp/runtmp"); export TMPDIR
set +e
# In a braced group with its stderr closed off: the shell reports a child's signal death ("Abort trap: 6")
# on its own stderr, and that line is the expected outcome, not news.
{ "$tmp/trap" >/dev/null 2>&1; } 2>/dev/null; direct=$?
"$KAMA" run "$tmp/trap.kama" >/dev/null 2>&1; viaRun=$?
"$KAMA" run "$tmp/seven.kama" >/dev/null 2>&1; seven=$?
# Four runs at once share the temp directory, and each must still build: a native run's generated files once went
# straight into it, named for their module (`seven.c`, `std__ptr__ptr.c`), so concurrent runs wrote, compiled and
# removed each other's and failed with "no such file" or a failed link (9 runs of 20, four at a time, 0.9.947).
for i in 1 2 3 4; do ( "$KAMA" run "$tmp/seven.kama" >"$tmp/par$i.log" 2>&1; echo $? >"$tmp/par$i.rc" ) & done
wait
set -e
left=$(ls -A "$tmp/runtmp")
for i in 1 2 3 4; do
    if [ "$(cat "$tmp/par$i.rc")" != 7 ]; then
        echo "check-run-exit: FAIL — one of four \`kama run\`s at once exited $(cat "$tmp/par$i.rc"), not 7:" >&2
        sed 's/^/    /' "$tmp/par$i.log" >&2; exit 1
    fi
done
# The race above is likely, not certain, so the cause is checked directly too: a run writes nothing in the temp
# directory but its own `kama-run-<pid>/`. `--keep-c` keeps that directory, so what a run wrote is still there to see.
if [ -z "$left" ]; then
    mkdir "$tmp/keeptmp"
    TMPDIR=$(kama_native_path "$tmp/keeptmp") "$KAMA" run --keep-c "$tmp/seven.kama" >/dev/null 2>&1 || true
    kept=$(ls -A "$tmp/keeptmp")
    if [ "$(ls -A "$tmp/keeptmp" | wc -l)" -ne 1 ] || [ ! -d "$tmp/keeptmp/$kept" ] \
       || [ "${kept#kama-run-}" = "$kept" ]; then
        echo "check-run-exit: FAIL — \`kama run\` wrote outside a directory of its own in the temp directory:" \
             "$(ls -A "$tmp/keeptmp" | tr '\n' ' ')" >&2; exit 1
    fi
    # The build inside it keeps its C in its own directory, `.kama-cache/<binary>/` (KR-586).
    if [ -z "$(find "$tmp/keeptmp/$kept" -path '*/.kama-cache/*' -name seven.c -print 2>/dev/null)" ]; then
        echo "check-run-exit: FAIL — \`kama run --keep-c\` kept no seven.c in $kept: $(find "$tmp/keeptmp/$kept" | tr '\n' ' ')" >&2
        exit 1
    fi
fi

case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) stopped="";; *)
    cat > "$tmp/plain.kama" <<'KAMA'
import { core::println, std::time::Duration, std::time::sleep };
fn uint8 main() { println(s: "up"); sleep(d: Duration.fromSecs(s: 30)); return 0; }
KAMA
    cat > "$tmp/hears.kama" <<'KAMA'
import { core::println, std::process::StopRequest, std::process::stopRequest, std::concurrent::Receiver, std::io::IoError };
fn uint8 main() {
    Result<Receiver<StopRequest>, IoError> r = stopRequest();
    Receiver<StopRequest> stop = match (give r) { case Ok(value: v): { := give v; } case Err(error: e): { return 1; } };
    println(s: "up");
    return match (stop.recv()) { case Some(value: why): 9; case None: 2; };
}
KAMA
    cat > "$tmp/says.kama" <<'KAMA'
import { core::println, core::env::args };
fn uint8 main() { foreach (string a in args()) { println(s: copy a); } return 0; }
KAMA
    for p in plain hears; do
        ( mkdir "$tmp/$p.tmp"
          TMPDIR="$tmp/$p.tmp" "$KAMA" run "$tmp/$p.kama" > "$tmp/$p.out" 2>&1 & run=$!
          n=0; while ! grep -q '^up' "$tmp/$p.out" && [ $n -lt 600 ]; do sleep 0.05; n=$((n + 1)); done
          kill -TERM "$run"
          set +e; { wait "$run"; } 2>/dev/null; rc=$?; set -e
          alive=$(pgrep -f "$tmp/$p.tmp/" || true)
          [ -z "$alive" ] || kill -9 $alive
          echo "$rc, left: $(ls -A "$tmp/$p.tmp"), running: ${alive:+yes}" > "$tmp/$p.end" ) &
    done
    ( "$KAMA" run "$tmp/says.kama" -- '$HOME' 'a"b' '`id`' 'two  words' "it's" '\' '' > "$tmp/says.out" 2>&1 || true ) &
    wait
    printf '%s\n' '$HOME' 'a"b' '`id`' 'two  words' "it's" '\' '' > "$tmp/says.want"
    if ! cmp -s "$tmp/says.want" "$tmp/says.out"; then
        echo "check-run-exit: FAIL — an argument after \`--\` did not arrive as it was given:" >&2; diff "$tmp/says.want" "$tmp/says.out" >&2 || true; exit 1
    fi
    if [ "$(cat "$tmp/plain.end")" != "143, left: , running: " ]; then
        echo "check-run-exit: FAIL — SIGTERM to \`kama run\` of a program that does not listen: $(cat "$tmp/plain.end")" >&2; exit 1
    fi
    if [ "$(cat "$tmp/hears.end")" != "9, left: , running: " ]; then
        echo "check-run-exit: FAIL — SIGTERM to \`kama run\` of a program that hears it and returns 9: $(cat "$tmp/hears.end")" >&2; exit 1
    fi
    stopped="; a SIGTERM reaches the program and leaves nothing behind; arguments arrive as given";;
esac

if [ "$direct" -eq 0 ]; then
    echo "check-run-exit: FAIL — the trapping probe exited 0 when run directly; the probe no longer traps" >&2; exit 1
fi
if [ "$viaRun" -ne "$direct" ]; then
    echo "check-run-exit: FAIL — \`kama run\` of a trapping program exited $viaRun, the binary itself $direct" >&2; exit 1
fi
if [ "$seven" -ne 7 ]; then
    echo "check-run-exit: FAIL — \`kama run\` of \`return 7\` exited $seven" >&2; exit 1
fi
if [ -n "$left" ]; then
    echo "check-run-exit: FAIL — \`kama run\` left this in its temp directory: $left" >&2; exit 1
fi
echo "check-run-exit: OK (a trap exits $direct both ways; a plain exit code is forwarded; four runs at once all build; a run writes only in a directory of its own, and leaves the temp directory empty$stopped)"
