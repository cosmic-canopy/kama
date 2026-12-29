#!/bin/sh
# check-msys2-packages.sh — every msys2 setup installs the tools the guards refuse to start without.
#
# Why this guard exists. tools/run-checks.sh stops before the first guard when one of its tools is missing. msys2's
# `git` stopped bringing perl along on 2026-12-16; ci.yml's lists gained it that day and release.yml's did not. Its
# Windows job may fail without a red mark, so four releases (v0.9.1230 to v0.9.1392) ran no guard on Windows and said so
# nowhere but in a log.
#
# run-checks.sh names the packages in its own message, and that line is what each list is held to.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
need=$(sed -n 's/.*msys2: pacman -S \([a-z0-9 ]*[a-z0-9]\) *|.*/\1/p' "$ROOT/tools/run-checks.sh")
[ -n "$need" ] || { echo "check-msys2-packages: FAIL — run-checks.sh no longer names its msys2 packages" >&2; exit 1; }

fail=0
for f in .github/workflows/ci.yml .github/workflows/release.yml docs/platforms/windows.md; do
    # A list is the line that names `make bison flex`, in a file that sets msys2 up as often as it has one.
    lists=$(grep -nE '^[[:space:]]*(pacman -S .*)?make bison flex ' "$ROOT/$f" || true)
    setups=$(grep -cE 'uses: msys2/setup-msys2|^pacman -S --needed' "$ROOT/$f" || true)
    [ "$setups" -gt 0 ] && [ "$(printf '%s\n' "$lists" | grep -c .)" -eq "$setups" ] || {
        echo "check-msys2-packages: FAIL — $f sets msys2 up $setups time(s), and not every one has a 'make bison flex …' line" >&2; fail=1; }
    for p in $need; do
        lack=$(printf '%s\n' "$lists" | grep -vE "[[:space:]]$p([[:space:]]|\$)" || true)
        [ -z "$lack" ] || { echo "check-msys2-packages: FAIL — $f lacks $p, line $lack" >&2; fail=1; }
    done
done
[ "$fail" -eq 0 ] || exit 1
echo "check-msys2-packages: PASS (every msys2 list has: $need)"
