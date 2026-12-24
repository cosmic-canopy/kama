#!/bin/sh
# check-long-path.sh — std::fs works on a path longer than Windows' MAX_PATH (260).
#
# Portable ON PURPOSE, and that is the whole design of this guard: it runs on Linux and macOS, where
# 359 characters is unremarkable, so it goes green there from the day it is written and the Linux CI
# leg proves it is not vacuous. It fails only where the ceiling is real. A Windows-only guard would
# have no such witness — nobody would know whether it passed because the code was right or because it
# had quietly stopped testing anything.
#
# What it caught when written (msys2 UCRT64, 2026-09-06): exit 2 — `createDirAll` could not build the
# tree at all, because the shipped runtime's Windows branch used the ANSI/narrow-CRT path calls
# (`_mkdir`, `_open`, `_stat64`, `GetFileAttributesA`, `FindFirstFileA`), none of which can exceed
# MAX_PATH by construction.
#
# ⚠️ Length is only half of what that seam got wrong; the other half is encoding, and it has its own
# guard — see tools/check-path-unicode.sh.
#
# check-legs: native
#
# Native only: it runs a native binary against a real filesystem. Not `check-heavy` — it works in a
# private mktemp -d, never writes the worktree, and reaches the compiler through $KAMA.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
FIXTURE="$ROOT/tests/support/longpath_probe.kama"

if [ ! -x "$KAMA" ];   then echo "check-long-path: $KAMA not built" >&2; exit 1; fi
if [ ! -f "$FIXTURE" ]; then echo "check-long-path: missing $FIXTURE" >&2; exit 1; fi

tmp=$(mktemp -d)
# ⚠️ The probe removes its own tree on success, so this only has to clean up after a FAILURE — which is
# exactly the case where a partial >260 tree is left behind. msys2's rm goes through the msys2 runtime's
# NT-path conversion and copes with those; cmd's `rmdir /s /q` was measured to cope too.
trap 'kama_rm_tree "$tmp"' EXIT

bin="$tmp/lp"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) bin="$bin.exe" ;; esac

"$KAMA" build "$FIXTURE" -o "$bin" >"$tmp/build.log" 2>&1 || {
    echo "check-long-path: FAIL — the probe did not build" >&2; sed -n '1,20p' "$tmp/build.log" >&2; exit 1
}

# What a probe's exit code says went wrong (the codes are enumerated in the probe).
explain() {
    case "$1" in
        1)  echo "  no directory argument reached the probe" >&2 ;;
        2)  echo "  createDirAll could not create the tree" >&2 ;;
        3)  echo "  the tree was created but exists() denies it" >&2 ;;
        4|5)   echo "  stat on the deep DIRECTORY failed or misreported isDir" >&2 ;;
        6|7|8) echo "  writeFile/readFile failed at the bottom of the tree" >&2 ;;
        9|10|11) echo "  stat on the deep FILE failed or misreported size/isDir" >&2 ;;
        12|13)   echo "  readDir failed, or did not list the file it should have" >&2 ;;
        14|15|16) echo "  rename inside the deep directory failed" >&2 ;;
        17|18|19) echo "  remove/removeDirAll could not tear the tree down" >&2 ;;
        20|21|22) echo "  File.open in Append mode failed on the deep path" >&2 ;;
        23|24|25|26) echo "  the 64-LEVEL tree (depth, not length) could not be built or removed" >&2 ;;
        40|41|42|43|44|45) echo "  permissions on the deep path could not be set, read or changed" >&2 ;;
        127) echo "  the probe CRASHED (127). On Windows this is the stack: the fs wrappers hold a" >&2
             echo "  ~64 KB kama__wpathbuf each and must stay KAMA_NOINLINE, or recursion through" >&2
             echo "  createDirAll/removeDirAll accumulates them and overruns a 2 MB stack." >&2 ;;
        *)  echo "  unrecognized probe exit code" >&2 ;;
    esac
    echo "  (the codes are enumerated in $FIXTURE)" >&2
}
lenof() { printf '%s\n' "$1" | sed -n 's/^len=\([0-9][0-9]*\)$/\1/p'; }
fail=0

# ---- A: a path long AS WRITTEN ------------------------------------------------------------------
# The probe is handed a SHORT directory and builds the depth itself (see its header for why). Give it
# its own subdirectory so the guard's own scratch files are not in the tree it walks.
work="$tmp/w"
mkdir -p "$work"

out=$("$bin" "$work" 2>&1) && rc=0 || rc=$?
len=$(lenof "$out")

# VACUITY CONTROL. A guard that cannot fail proves nothing (docs/ROADMAP_DETAIL.md, the SIMD probes).
# If the temp root is short enough that the composed path never passes 260, this guard would go green on
# Windows while testing nothing at all — so refuse to report success instead.
if [ -z "$len" ]; then
    echo "check-long-path: FAIL — the probe printed no len= line; got: $out" >&2; exit 1
fi
if [ "$len" -le 260 ]; then
    echo "check-long-path: FAIL — composed path is only $len chars, so this run could not have" >&2
    echo "  tested anything. The temp root ($work) is too short; nothing is proven either way." >&2
    exit 1
fi
if [ "$rc" -ne 0 ]; then
    echo "check-long-path: FAIL — std::fs broke on a $len-character path (probe exit $rc)" >&2
    explain "$rc"; fail=1
else
    echo "  ok: std::fs round-trips a $len-character path (create/stat/write/read/list/rename/remove)"
fi

# ---- B and C: a path SHORT as written whose absolute form passes 260 ----------------------------
# Win32 makes a relative path absolute against the working directory, and MAX_PATH applies to the result. A seam
# that chose the `\\?\` prefix by the written length sent such a path unprefixed, and the call failed: from a
# 195-character directory `writeText` answered NotFound and `kama build` could not open its input. So these
# cases run from a working directory of about 205 characters with relative paths of 60 to 100. That is under
# 248 as written, past 260 absolute, and the directory itself stays under the 258 a process's cwd may have.
#
# The length that counts is the WINDOWS spelling's (`C:/msys64/tmp/...`, which `cygpath -m` gives), not
# msys2's `/tmp/...`. Elsewhere there is no ceiling to cross, and the cases pass as the portable witness.
winlen() { if command -v cygpath >/dev/null 2>&1; then p=$(cygpath -m "$1"); else p=$1; fi; printf '%s' "${#p}"; }
cwd="$tmp/rel"
mkdir -p "$cwd"
n=0
while [ $(( $(winlen "$cwd") + 41 )) -le 205 ]; do
    cwd="$cwd/p${n}_234567890123456789012345678901234567"; n=$((n + 1))
done
pad=$(( 205 - $(winlen "$cwd") - 1 ))
[ "$pad" -gt 0 ] && cwd="$cwd/$(printf 'q%.0s' $(seq "$pad"))"
mkdir -p "$cwd"
clen=$(winlen "$cwd")
if [ "$clen" -lt 180 ] || [ "$clen" -gt 230 ]; then
    echo "check-long-path: FAIL — the deep working directory is $clen characters, outside 180..230, so the" >&2
    echo "  relative cases would test nothing (temp root: $tmp)." >&2
    exit 1
fi

# B: the runtime's seam. The probe built in A, run from the deep directory on a relative tree.
out=$(cd "$cwd" && "$bin" r short 2>&1) && rc=0 || rc=$?
len=$(lenof "$out")
if [ -z "$len" ] || [ "$len" -ge 248 ] || [ $((clen + 1 + len)) -le 260 ]; then
    echo "check-long-path: FAIL — the relative tree is ${len:-?} characters as written from a $clen-character" >&2
    echo "  directory: not under 248 written and past 260 absolute, so it tests nothing; got: $out" >&2
    exit 1
fi
if [ "$rc" -ne 0 ]; then
    echo "check-long-path: FAIL — std::fs broke on a relative path of $len characters whose absolute form is" >&2
    echo "  $((clen + 1 + len)) (probe exit $rc)" >&2
    explain "$rc"; fail=1
else
    echo "  ok: std::fs round-trips a relative $len-character path that is $((clen + 1 + len)) absolute"
fi

# C: the compiler's seam. `kama build` from the deep directory, with a relative input and output: the input's open,
# the output directory, the generated C beside it, and the object and `-o` handed to the linker. The program it
# builds then runs case B's tree, so its link is proven to have made a working binary.
src="c/longpath_probe_0123456789_0123456789_0123456789_0123456789.kama"
exe="o/longpath_probe_0123456789_0123456789_0123456789_0123456789"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) exe="$exe.exe" ;; esac
mkdir -p "$cwd/c"
cp "$FIXTURE" "$cwd/$src"
if ! (cd "$cwd" && "$KAMA" build "$src" -o "$exe") >"$tmp/relbuild.log" 2>&1; then
    echo "check-long-path: FAIL — kama build could not build a relative ${#src}-character input whose absolute form" >&2
    echo "  is $((clen + 1 + ${#src})) characters, from a $clen-character directory:" >&2
    sed -n '1,10p' "$tmp/relbuild.log" >&2; fail=1
else
    out=$(cd "$cwd" && "$exe" r2 short 2>&1) && rc=0 || rc=$?
    if [ "$rc" -ne 0 ]; then
        echo "check-long-path: FAIL — the probe built from a relative path broke on its relative tree (probe exit $rc)" >&2
        explain "$rc"; fail=1
    else
        echo "  ok: kama build takes a relative input and output past 260 absolute, and what it built runs"
    fi
fi
exit "$fail"
