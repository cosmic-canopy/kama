# kama-bin.sh — resolve the compiler binary in a dev checkout, and the guards' shared helpers. SOURCED, never run:
#
#   ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
#   . "$ROOT/tools/kama-bin.sh"      # sets $KAMA
#
# The Makefile builds into out/<os>-<arch>/ so a host (mach-o) and a container (ELF) build coexist,
# and leaves the root ./kama a symlink to whichever platform built LAST. Prefer this platform's binary
# so a host run and a `tools/cdev` run can interleave without a rebuild in between; fall back to the
# root symlink (an installed/packaged tree has no out/ at all). An externally set $KAMA always wins.
#
# The leaf name comes from tools/platform.sh, the SAME derivation the Makefile uses — see that file
# for why msys2 needs $MSYSTEM and uname is not enough. Spelling it here independently is what let
# the two drift apart in the first place.
if [ -z "${KAMA:-}" ]; then
    KAMA="$ROOT/out/$(sh "$ROOT/tools/platform.sh")/kama"
    [ -x "$KAMA" ] || KAMA="$ROOT/kama"
fi

# Spell an absolute path the way a NATIVE binary reads it. Use it for any path handed to kama through the
# ENVIRONMENT rather than as an argument.
#
# The distinction is the whole point: msys2 rewrites POSIX-looking absolute paths when it spawns a native
# child, so `"$KAMA" build "$tmp/x.kama"` arrives as `C:/msys64/tmp/…` and just works — which is why almost
# every guard passes on Windows without thinking about this. Environment variables get no such treatment
# (only a fixed list: PATH, TMP, TEMP, HOME, …). So `KAMA_STORE=/tmp/x` reached kama.exe verbatim, _fullpath
# read it as `\tmp\x` on the CURRENT DRIVE, and the package store was created in a directory unrelated to
# the one the guard had built its fixtures in. Everywhere else this is the identity function.
kama_native_path() {
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) cygpath -m "$1" ;;
        *)                    printf '%s' "$1" ;;
    esac
}

# Where a build keeps its generated C (`--keep-c`), from the `-o` it was given: `.kama-cache/<output, less its
# extension>/` beside the output, the build's own directory, which it names as it ends (KR-586). Through 0.9.1242 the C
# was beside the output itself, so two programs built at once into one directory compiled each other's.
kama_kept_c() {
    _kkc_b=$(basename -- "$1")
    printf '%s/.kama-cache/%s' "$(dirname -- "$1")" "${_kkc_b%.*}"
}

# Remove a guard's scratch trees: `trap 'kama_rm_tree "$tmp"' EXIT`, and the same for a tree removed mid-run.
#
# On Windows a file a guard has just run or written can stay held for a moment after the process that used it ended
# (an image the OS has not yet released, a scanner reading a new file), and msys2's rm then says "Device or resource
# busy". Under `set -e` that fails a guard that passed: CI #672's windows-x64 leg failed check-builtin-path so, after
# every one of its checks had passed, on the copy of kama.exe it had just run. So this does what Go's testing.TempDir
# cleanup does (src/testing/testing.go `removeAll`, testing_windows.go `isWindowsRetryable`): it retries the two errors
# that pass on their own, ERROR_SHARING_VIOLATION ("Device or resource busy" here) and ERROR_ACCESS_DENIED
# ("Permission denied"), for about 2 s, then fails with the last attempt's message. A file still held by then is a real
# leftover, such as a process the guard left running. Any other error fails at once. Elsewhere this is `rm -rf`.
kama_rm_tree() {
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) ;;
        *) rm -rf "$@"; return ;;
    esac
    for _krt_nap in 0.01 0.02 0.04 0.08 0.16 0.32 0.64 0.8; do
        _krt_err=$(rm -rf "$@" 2>&1) && return 0
        case "$_krt_err" in
            *'Device or resource busy'*|*'Permission denied'*) sleep "$_krt_nap" ;;
            *) break ;;
        esac
    done
    rm -rf "$@"
}
