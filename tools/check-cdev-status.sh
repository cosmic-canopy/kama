#!/bin/sh
# check-cdev-status.sh — `tools/cdev` ends with the status its container ended with, and removes the container.
#
# On a Mac podman's client once answered 0 for a sanitizer leg whose container had ended with 1 (podman 6.2.0), and
# `./dev test` and `./dev matrix` go by that status. It was never reproduced, so the engine here is a stand-in that
# answers as told: `run` with CLIENT, `wait` with WAIT. No container is needed.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"          # kama_rm_tree

command -v bash >/dev/null 2>&1 || { echo "SKIP check-cdev-status (tools/cdev needs bash)"; exit 0; }

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
cat > "$tmp/engine" <<'ENGINE'
#!/bin/sh
verb=$1; shift
case $verb in
    run)  if [ "$1" = --cidfile ] && [ "$CLIENT" != 125 ]; then echo box > "$2"; fi
          if [ -n "${HOLD:-}" ]; then : > "$HOLD"; exec sleep 20; fi
          exit "$CLIENT" ;;
    wait) [ "$WAIT" = none ] && exit 1; echo "$WAIT" ;;
    rm)   echo "$*" >> "$LOG" ;;
esac
ENGINE
chmod +x "$tmp/engine"

fail=0
# expect <label> <client's answer> <engine's answer> <status wanted> <removals wanted>
expect() {
    : > "$tmp/log"; rc=0
    CLIENT=$2 WAIT=$3 LOG=$tmp/log KAMA_ENGINE=$tmp/engine "$ROOT/tools/cdev" exec true > "$tmp/out" 2>&1 || rc=$?
    gone=$(grep -c box "$tmp/log" || true)
    if [ "$rc" = "$4" ] && [ "$gone" = "$5" ]; then echo "  ok: $1"
    else echo "  FAIL: $1 — ended with $rc (want $4), $gone container(s) removed (want $5)" >&2; sed 's/^/      /' "$tmp/out" >&2; fail=1; fi
}
echo "check-cdev-status: the container's status, whatever the client answers"
expect "both answer 0"                              0   0    0   1
expect "the client answers 0, the container 1"      0   1    1   1
expect "the client answers 0, the engine nothing"   0   none 1   1
expect "the client answers the container's 3"       3   3    3   1
expect "the container never started"                125 none 125 0

# A run that is stopped leaves no container behind either.
: > "$tmp/log"
CLIENT=0 WAIT=0 LOG=$tmp/log HOLD=$tmp/held KAMA_ENGINE=$tmp/engine "$ROOT/tools/cdev" exec true > "$tmp/out" 2>&1 &
pid=$!
n=0; while [ ! -e "$tmp/held" ] && [ $n -lt 100 ]; do sleep 0.1; n=$((n+1)); done
pkill -TERM -P "$pid" 2>/dev/null || true; kill -TERM "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null && rc=0 || rc=$?
if [ "$rc" != 0 ] && grep -q box "$tmp/log"; then echo "  ok: stopped while it runs"
else echo "  FAIL: stopped while it runs — ended with $rc, log: $(cat "$tmp/log")" >&2; fail=1; fi

[ "$fail" = 0 ] || { echo "check-cdev-status: FAIL" >&2; exit 1; }
echo "check-cdev-status: OK"
