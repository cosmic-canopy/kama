#!/bin/sh
# check-gdk-windows.sh — the real `@kama/gdk_windows` builds, packs and runs against the Microsoft GDK (KR-463 E4).
#
# check-win32-games proves a console port's seams (adoption, the run hook, the packager) with a stub package of its own.
# This guard proves them on the real one, cosmic-canopy/kama-gdk-windows. On the package's `examples/hello`:
#   1. `kama check` passes for its GDK_WINDOWS target.
#   2. `kama build` compiles against Microsoft's headers and import library, and the package's packager runs the GDK's
#      makepkg: the `.msixvc`, its symbols' `.zip` and a validator log that reports Success with no failures.
#   3. `kama run` starts the title through the package, exit 0 with its line, where Gaming Services is installed. The
#      runtime services are Store packages, which Windows Server (a hosted runner) lacks; there the guard says so.
# A kama change that breaks the target, the hook or the packager contract for the real package fails here.
#
# What it needs, each found or the guard says why it skips:
#   - Windows, with the Visual Studio kama finds (the package's triple is x86_64-windows-msvc);
#   - the GDK, through `GameDK` and `GameDKCoreLatest`, which the GDK's installer sets. CI's windows-x64 leg sets them
#     over the GDK it extracts from Microsoft's GitHub release without installing it, as SDL's CI does;
#   - the package: a checkout named by KAMA_GDK_WINDOWS, else ../kama-gdk-windows beside kama.
# A GDK or a package that is named but unusable fails: a leg that supplies one must prove it.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-gdk-windows: $KAMA not built" >&2; exit 1; fi
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) echo "check-gdk-windows: skipped (the GDK is Windows')"; exit 0 ;; esac

if [ -n "${KAMA_GDK_WINDOWS:-}" ]; then
    pkg=$(cygpath -u "$KAMA_GDK_WINDOWS")
    [ -f "$pkg/kama.json" ] || { echo "check-gdk-windows: FAIL — KAMA_GDK_WINDOWS names $KAMA_GDK_WINDOWS, which holds no kama.json" >&2; exit 1; }
elif [ -f "$ROOT/../kama-gdk-windows/kama.json" ]; then
    pkg=$ROOT/../kama-gdk-windows
else
    echo "check-gdk-windows: skipped (no package checkout: set KAMA_GDK_WINDOWS, or clone kama-gdk-windows beside kama)"; exit 0
fi
if [ -z "${GameDK:-}" ] || [ -z "${GameDKCoreLatest:-}" ]; then
    echo "check-gdk-windows: skipped (no Microsoft GDK: GameDK and GameDKCoreLatest are unset)"; exit 0
fi
core=$(cygpath -u "$GameDKCoreLatest")
[ -f "$core/windows/include/XGameRuntime.h" ] && [ -f "$core/windows/lib/x64/xgameruntime.lib" ] \
    || { echo "check-gdk-windows: FAIL — GameDKCoreLatest ($GameDKCoreLatest) has no windows/include/XGameRuntime.h and windows/lib/x64/xgameruntime.lib" >&2; exit 1; }
[ -f "$(cygpath -u "$GameDK")/bin/makepkg.exe" ] \
    || { echo "check-gdk-windows: FAIL — GameDK ($GameDK) has no bin/makepkg.exe" >&2; exit 1; }

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

# The package's working tree, without what a build left in it or a machine's own override, so nothing here writes there.
mkdir -p "$tmp/pkg"
tar -C "$pkg" --exclude=./.git --exclude=out --exclude=.kama --exclude=kama.local.json -cf - . | tar -C "$tmp/pkg" -xf -
h=$tmp/pkg/examples/hello

if ! "$KAMA" pkg install "$h/kama.json" > "$tmp/install.log" 2>&1; then
    echo "check-gdk-windows: FAIL — the package's example did not install its path dependency on the package:" >&2
    sed 's/^/    /' "$tmp/install.log" >&2; exit 1
fi
if ! "$KAMA" check "$h/kama.json" --target GDK_WINDOWS > "$tmp/check.log" 2>&1; then
    echo "check-gdk-windows: FAIL — kama check refused the package's example for GDK_WINDOWS:" >&2
    sed -n '1,12p' "$tmp/check.log" | sed 's/^/    /' >&2; exit 1
fi
if ! "$KAMA" build "$h/kama.json" --target GDK_WINDOWS -o "$tmp/out/hello.exe" > "$tmp/build.log" 2>&1; then
    if grep -q "no Visual Studio" "$tmp/build.log"; then echo "check-gdk-windows: skipped (kama found no Visual Studio)"; exit 0; fi
    echo "check-gdk-windows: FAIL — the package's example did not build and package for GDK_WINDOWS:" >&2
    sed -n '1,20p' "$tmp/build.log" | sed 's/^/    /' >&2; exit 1
fi
p=$tmp/out/hello.package
for want in '*.msixvc' '*.zip' 'Validator_*.xml'; do
    # shellcheck disable=SC2086
    set -- $p/$want
    [ -f "$1" ] || { echo "check-gdk-windows: FAIL — the packager left no $want in hello.package:" >&2; sed -n '1,20p' "$tmp/build.log" | sed 's/^/    /' >&2; exit 1; }
done
v=$(ls "$p"/Validator_*.xml | head -1)
grep -q '<Result>Success</Result>' "$v" && grep -q '<TotalFailures>0</TotalFailures>' "$v" \
    || { echo "check-gdk-windows: FAIL — makepkg's validator did not pass the package:" >&2; grep -E '<(Result|TotalFailures|TotalWarnings)>' "$v" | sed 's/^/    /' >&2; exit 1; }

if [ -z "$(powershell.exe -NoProfile -Command 'if (Get-AppxPackage Microsoft.GamingServices) { "yes" }' 2>/dev/null | tr -d '\r')" ]; then
    echo "check-gdk-windows: OK (the real package's example built against the GDK and makepkg packed it, its validator passing; not run: this machine has no Gaming Services)"
    exit 0
fi
rc=0; "$KAMA" run "$h/kama.json" --target GDK_WINDOWS > "$tmp/run.log" 2>&1 || rc=$?
if [ "$rc" -ne 0 ] || ! grep -q 'hello from a PC GDK title' "$tmp/run.log"; then
    echo "check-gdk-windows: FAIL — kama run exited $rc, where the title prints its line and exits 0:" >&2
    sed -n '1,12p' "$tmp/run.log" | sed 's/^/    /' >&2; exit 1
fi
echo "check-gdk-windows: OK (the real package's example built against the GDK, makepkg packed it with its validator passing, and kama run ran it inside the game runtime)"
