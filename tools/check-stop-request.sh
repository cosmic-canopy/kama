#!/bin/sh
# check-stop-request.sh — `stopRequest()` at the edges of a process, which tests/proc_stop_request.kama cannot reach:
#
#   1. Ctrl+C (SIGINT) is `Interrupt`, and a second request, whichever of the two it is, ends the program by that signal.
#   2. A signal the program was started with ignored stays ignored (`nohup`, a script's `server &`), and the other is heard.
#   3. In a library, `--shared` or static, it answers `Unsupported` and leaves the host's signals alone.
#   4. A program that listens starts 400 children and stops each at once, hears none of those requests, and each child ends.
#      Until its `exec` a child has the parent's handler and pipe, so kama_proc_spawn holds signals across its fork. Ten such
#      programs run at a time: without the hold 27 of 30 then failed on macOS, and one alone passed two times in three.
#
# POSIX only: the disposition of a signal, and a fork, are.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-stop-request: $KAMA not built" >&2; exit 1; fi
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) echo "SKIP check-stop-request (Windows has no signals)"; exit 0;; esac

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail=0
bad() { echo "  FAIL: $*" >&2; fail=1; }
ok()  { echo "  ok: $*"; }

# `disp dfl|ign PROGRAM ARGS…`: exec PROGRAM with SIGINT at its default, or ignored. A shell ignores it for every `&`.
cat > "$tmp/disp.c" <<'C'
#include <signal.h>
#include <string.h>
#include <unistd.h>
int main(int argc, char** argv) {
    if (argc < 3) return 120;
    (void)signal(SIGINT, strcmp(argv[1], "ign") == 0 ? SIG_IGN : SIG_DFL);
    execv(argv[2], argv + 2);
    return 121;
}
C
cat > "$tmp/hear.kama" <<'KAMA'
import { core::println, std::process::StopRequest, std::process::stopRequest, std::concurrent::Receiver, std::io::IoError,
         std::time::Duration, std::time::sleep };
fn uint8 main() {
    Result<Receiver<StopRequest>, IoError> r = stopRequest();
    Receiver<StopRequest> stop = match (give r) { case Ok(value: v): { := give v; } case Err(error: e): { return 1; } };
    println(s: "up");
    println(s: match (stop.recv()) {
        case Some(value: why): match (why) { case Terminate: "terminate"; case Interrupt: "interrupt"; case _: "other"; };
        case None: "none"; });
    sleep(d: Duration.fromSecs(s: 20));
    return 0;
}
KAMA
cat > "$tmp/many.kama" <<'KAMA'
import { core::println, std::process::Command, std::process::Process, std::process::StopRequest, std::process::stopRequest,
         std::concurrent::Receiver, std::io::IoError };
fn uint8 main() {
    Result<Receiver<StopRequest>, IoError> r = stopRequest();
    Receiver<StopRequest> stop = match (give r) { case Ok(value: v): { := give v; } case Err(error: e): { return 1; } };
    int32 i = 0;
    while (i < 400) {
        Command c = Command.make(program: "sleep"); c.arg(a: "2");
        Result<Process, IoError> sr = c.start();
        Process p = match (give sr) { case Ok(value: v): { := give v; } case Err(error: e): { return 2; } };
        if (!p.terminate().isOk()) { return 3; }
        if (match (p.wait()) { case Ok(value: s): s.success(); case Err(error: e): true; }) { return 4; }
        i = i + 1;
    }
    return stop.tryRecv().isOk() ? 5 : 0;
}
KAMA
cat > "$tmp/lib.kama" <<'KAMA'
import { std::process::StopRequest, std::process::stopRequest, std::concurrent::Receiver, std::io::IoError, std::io::IoErrorKind };
expose fn int32 listens() {
    return match (stopRequest()) {
        case Ok(value: v): 1;
        case Err(error: e): match (e.kind()) { case Unsupported: 0; case _: 2; };
    };
}
KAMA
cat > "$tmp/host.c" <<'C'
#include <signal.h>
#include <stdint.h>
#include <stddef.h>
int32_t lib_listens(void);
int main(void) {
    struct sigaction term, intr;
    const int32_t r = lib_listens();
    if (r != 0) return (int)r;
    if (sigaction(SIGTERM, NULL, &term) != 0 || sigaction(SIGINT, NULL, &intr) != 0) return 4;
    return term.sa_handler == SIG_DFL && intr.sa_handler == SIG_DFL ? 0 : 5;
}
C
case "$(uname -s)" in Darwin) so="$tmp/libstop.dylib";; *) so="$tmp/libstop.so";; esac
cc -o "$tmp/disp" "$tmp/disp.c" >"$tmp/disp.log" 2>&1 & a=$!
"$KAMA" build "$tmp/hear.kama" -o "$tmp/hear" >"$tmp/hear.log" 2>&1 & b=$!
"$KAMA" build "$tmp/many.kama" -o "$tmp/many" >"$tmp/many.log" 2>&1 & c=$!
"$KAMA" build "$tmp/lib.kama" --shared -o "$so" >"$tmp/shared.log" 2>&1 & d=$!
wait $a || { cat "$tmp/disp.log" >&2; exit 1; }
wait $b || { cat "$tmp/hear.log" >&2; exit 1; }
wait $c || { cat "$tmp/many.log" >&2; exit 1; }
wait $d || { cat "$tmp/shared.log" >&2; exit 1; }
"$KAMA" build "$tmp/lib.kama" --select OUTPUT=STATIC -o "$tmp/libstatic.a" >"$tmp/static.log" 2>&1 || { cat "$tmp/static.log" >&2; exit 1; }

# `lines N FILE`: wait, 20 s at most, until FILE has N lines.
lines() { n=0; while [ "$(wc -l < "$2")" -lt "$1" ] && [ $n -lt 400 ]; do sleep 0.05; n=$((n + 1)); done; }
# `hear DISPOSITION SIGNAL…`: start the program so, send each signal once the one before is answered; what it said and how it ended.
hear() {
    how=$1; shift; : > "$tmp/said"
    "$tmp/disp" "$how" "$tmp/hear" > "$tmp/said" 2>&1 & pid=$!
    k=1; lines 1 "$tmp/said"
    for s in "$@"; do
        kill -s "$s" "$pid" 2>/dev/null || true
        if [ "$how" = ign ] && [ "$s" = INT ]; then sleep 0.3; continue; fi    # nothing to wait for: it must pass unheard
        k=$((k + 1)); [ $k -gt 2 ] || lines 2 "$tmp/said"
    done
    set +e; { wait "$pid"; } 2>/dev/null; st=$?; set -e
    echo "$(tr '\n' ' ' < "$tmp/said")$st"
}
expect() { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: got \`$2\`, not \`$3\`"; fi; }

expect "Ctrl+C is Interrupt, and a SIGTERM after it ends the program by SIGTERM" "$(hear dfl INT TERM)" "up interrupt 143"
expect "SIGTERM is Terminate, and a Ctrl+C after it ends the program by SIGINT" "$(hear dfl TERM INT)" "up terminate 130"
expect "a Ctrl+C ignored at the start stays ignored, and SIGTERM is heard" "$(hear ign INT TERM TERM)" "up terminate 143"

for kind in shared static; do
    if [ $kind = shared ]; then lib=$so; else lib="$tmp/libstatic.a"; fi
    if ! cc -o "$tmp/host-$kind" "$tmp/host.c" "$lib" -lpthread -lm >"$tmp/host.log" 2>&1; then
        bad "the C host did not link against the $kind library"; cat "$tmp/host.log" >&2; continue
    fi
    set +e; ( cd "$tmp" && LD_LIBRARY_PATH="$tmp" DYLD_LIBRARY_PATH="$tmp" "$tmp/disp" dfl "$tmp/host-$kind" ); st=$?; set -e
    if [ "$st" = 0 ]; then ok "a $kind library answers Unsupported, and its host's signals are as they were"
    else bad "a $kind library: exit $st (1: it listened, 2: another error, 5: it changed its host's signals)"; fi
done

for i in 1 2 3 4 5 6 7 8 9 10; do ( set +e; "$tmp/many"; echo $? > "$tmp/many.$i" ) & done
wait
st=$(cat "$tmp"/many.[0-9]* | sort -u | tr '\n' ' ')
if [ "$st" = "0 " ]; then ok "ten programs that listen hear nothing of the 400 children each stops as they start"
else bad "stopping children as they start: exits $st(4: a child did not end, 5: the parent heard its request)"; fi

[ "$fail" = 0 ] && echo "check-stop-request: OK" || { echo "check-stop-request: FAILED" >&2; exit 1; }
