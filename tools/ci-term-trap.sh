# ci-term-trap.sh — CI's Windows test step, SOURCED by the step's own shell: `. tools/ci-term-trap.sh <command…>` (KR-485).
# Twice that shell died of a SIGTERM partway through the suite (exit 3840, Cygwin's status for signal 15 as a native
# parent sees it) while run_tests.sh beneath it ran on, and nothing named the sender. Sourced, not run, because the shell
# that dies is the step's: a child script's trap would watch the wrong pid.
#
# The command runs in the background, since bash runs a trap only once a foreground command has ended. On a TERM the trap
# prints the time, every msys2 process with its Windows pid (`ps -e`: `ps -ef` prints no WINPID on msys2), and each kill
# run_tests.sh's watchdog aimed at this shell's pid (KAMA_KILL_LOG, the target pid last on each line). The command then
# runs to its end, so the suite still gives its verdict, and the step fails all the same: the defect stays red.
set +e
KAMA_KILL_LOG="$(cygpath -u "${RUNNER_TEMP:-/tmp}")/kills.log"; export KAMA_KILL_LOG
: >"$KAMA_KILL_LOG"
echo "step shell: pid $$, winpid $(cat /proc/$$/winpid)"
ci_termed=0
ci_on_term() {
    ci_termed=$((ci_termed + 1))
    echo "::error::KR-485: SIGTERM reached the step's shell (pid $$) at $(date -u +%T)"
    ps -e
    echo "the watchdog's kills aimed at pid $$:"
    awk -v p="$$" '$NF == p' "$KAMA_KILL_LOG"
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
