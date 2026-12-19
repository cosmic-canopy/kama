# ci-term-trap.sh — CI's Windows test step, SOURCED by the step's own shell: `. tools/ci-term-trap.sh <command…>` (KR-485).
# Twice that shell died of a SIGTERM partway through the suite (exit 3840, Cygwin's status for signal 15 as a native
# parent sees it) while run_tests.sh beneath it ran on, and nothing named the sender. Sourced, not run, because the shell
# that dies is the step's: a child script's trap would watch the wrong pid.
#
# The command runs in the background, since bash runs a trap only once a foreground command has ended. On a TERM the trap
# prints the time; every process, msys2's with their Windows pids and the native ones too (`ps -W`, where a native
# process's pid is its Windows pid plus 0x400000), so the fixture binaries running at that second are named; each kill
# run_tests.sh's watchdog aimed at this shell's pid (KAMA_KILL_LOG, the target pid last on each line); and the watchdog's
# last kills at any target. CI #590 caught the first TERM with `ps -e` and the aimed kills alone: none was aimed at the
# shell, and nothing said what was running. The command then runs to its end, so the suite still gives its verdict, and
# the step fails all the same: the defect stays red.
#
# KR-485 closed on 2026-12-19: no TERM on CI #596 to #635, a week of pushes, once run_tests.sh's watchdog left no nap to
# orphan. The sender was never named, so the trap stays: a recurrence names what ran at that second in its first run.
set +e
KAMA_KILL_LOG="$(cygpath -u "${RUNNER_TEMP:-/tmp}")/kills.log"; export KAMA_KILL_LOG
: >"$KAMA_KILL_LOG"
echo "step shell: pid $$, winpid $(cat /proc/$$/winpid)"
ci_termed=0
ci_on_term() {
    ci_termed=$((ci_termed + 1))
    echo "::error::KR-485: SIGTERM reached the step's shell (pid $$) at $(date -u +%T)"
    ps -W
    echo "the watchdog's kills aimed at pid $$:"
    awk -v p="$$" '$NF == p' "$KAMA_KILL_LOG"
    echo "the watchdog's last 30 kills, at any target:"
    tail -n 30 "$KAMA_KILL_LOG"
}
trap ci_on_term TERM
"$@" & ci_cmd=$!
while :; do                                     # a trap returns `wait` early (status 128+15): wait again
    ci_seen=$ci_termed; wait "$ci_cmd"; ci_rc=$?
    [ "$ci_termed" = "$ci_seen" ] && break
done
if [ "$ci_termed" != 0 ]; then
    echo "::error::KR-485: the suite ended with status $ci_rc after $ci_termed SIGTERM(s) to the step's shell"
    exit 1
fi
exit "$ci_rc"
