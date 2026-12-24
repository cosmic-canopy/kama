#!/bin/sh
# check-debug-info.sh — a DEBUG build is debuggable: a breakpoint set on a .kama line resolves.
#
# That is the claim GOALS.md § *Production-grade build & debugging* makes, and it was false on macOS for
# every ordinary build. On ELF the linker copies DWARF out of each object into the executable; Mach-O
# instead leaves a DEBUG MAP pointing back at the `.o` files, and `dsymutil` is what walks it into a
# `.dSYM`. clang runs dsymutil when ONE invocation compiles and links, and never when it is handed
# objects — which is kama's `perTU` arm, taken whenever `-j` is above 1, i.e. by default on any
# multi-core host for any program with an `import`. The objects are then cleaned up and the map dangles:
#
#     error: debug map object file ".../app.o" containing debug info does not exist
#     (lldb) br set -f app.kama -l 12   ->   Breakpoint 1: no locations (pending).
#
# Nothing in the suite could see it, because `tools/run-checks.sh` exports KAMA_BUILD_JOBS=1 and that
# takes the OTHER arm. So this guard drives BOTH arms explicitly rather than trusting the default.
#
# The assertion is the breakpoint, not the artifact: a `.dSYM` that exists but carries no line table
# would pass a file-existence check and still leave a user unable to stop anywhere. Where there is no
# debugger to ask, the artifact check is the most that can be said, and the guard says only that.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-debug-info: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

fail() { echo "check-debug-info: FAIL — $1" >&2; shift; [ $# -eq 0 ] || sed 's/^/  /' "$@" >&2; exit 1; }
ok()   { echo "  ok: $1"; }

# An `import` is what makes this a MULTI-TU program, which is what makes the link take objects.
cat > "$tmp/probe.kama" <<'KAMA'
import { std::collections::DynamicArray };
fn int32 work(int32 seed)
{
    DynamicArray<int32> xs = DynamicArray.empty();
    xs.add(item: seed);
    int32 total = 0;
    foreach (int32 v in xs) { total = total + v; }
    return total;
}
fn uint8 main() { return cast<uint8>(work(seed: 7)); }
KAMA
BPLINE=6        # `int32 total = 0;` — a statement, so it carries a #line of its own

# A Windows build of `-o app` writes `app.exe`, and lldb is handed the file that exists: before lldb was on a Windows
# host this half never ran there, and the first one that had it failed on `app_1` "does not exist".
exe=
case "$(uname -s 2>/dev/null || echo unknown)" in
    Darwin) host=macos ;;
    MINGW*|MSYS*|CYGWIN*) host=windows; exe=.exe ;;
    *)      host=other ;;
esac
have_lldb=no
command -v lldb >/dev/null 2>&1 && have_lldb=yes

# `one_build <label> <jobs>` — build both link arms and assert what each host can assert.
#   -j 1  single clang invocation: compiles and links together, so clang runs dsymutil itself
#   -j 2  per-TU: kama compiles objects and links them, so kama must run dsymutil
one_build() {
    label=$1; jobs=$2
    out="$tmp/app_$jobs"
    "$KAMA" build "$tmp/probe.kama" -j "$jobs" -o "$out" > "$tmp/out" 2>&1 \
        || fail "the $label build failed" "$tmp/out"
    # A build that merely WARNS has already lost on macOS — a dangling debug map warns rather than errors.
    if grep -qi 'warning' "$tmp/out"; then fail "the $label build warned" "$tmp/out"; fi

    if [ "$host" = macos ]; then
        [ -d "$out.dSYM" ] || fail "$label produced no $(basename "$out").dSYM — the Mach-O debug map was never consolidated, so lldb has nothing to read"
        ok "$label: a .dSYM is produced"
    fi

    if [ "$have_lldb" = yes ]; then
        lldb -b -o "br set -f probe.kama -l $BPLINE" "$out$exe" > "$tmp/lldb" 2>&1 || true
        if ! grep -q "probe.kama:$BPLINE" "$tmp/lldb"; then
            fail "$label: a breakpoint on probe.kama:$BPLINE did not resolve to a location" "$tmp/lldb"
        fi
        ok "$label: br set -f probe.kama -l $BPLINE resolves"
    fi
}

one_build "single-invocation (-j 1)" 1
one_build "per-TU (-j 2)"            2

# RELEASE is the other half of the contract: `--release` turns `-g` off on purpose, so it
# must NOT pay for a .dSYM. This also catches the opposite regression — running dsymutil unconditionally.
"$KAMA" build "$tmp/probe.kama" -j 2 --release -o "$tmp/rel" > "$tmp/out" 2>&1 \
    || fail "the release build failed" "$tmp/out"
if [ "$host" = macos ]; then
    [ -d "$tmp/rel.dSYM" ] && fail "a --release build produced a .dSYM; release is deliberately without debug info"
    ok "release: no .dSYM"
fi

# The MSVC ABI (KR-462 decision 7), on a Windows host with Visual Studio: debug info is CodeView in a PDB beside the
# binary. link.exe wrote an incremental `.ilk` there too, which kama never relinks, and the binary named its PDB by the
# absolute path it was built at, a user's name inside it; it names the file alone (rustc's `/PDBALTPATH:%_PDB%`).
msvc=no
if [ "$host" = windows ]; then
    for jobs in 1 2; do
        d="$tmp/msvc_$jobs"; mkdir -p "$d"
        if ! "$KAMA" build "$tmp/probe.kama" --target x86_64-windows-msvc -j "$jobs" -o "$d/app.exe" > "$tmp/out" 2>&1; then
            if grep -qF 'no Visual Studio' "$tmp/out"; then echo "  skip: the MSVC ABI — no Visual Studio on this host"; break; fi
            fail "the msvc -j $jobs debug build failed" "$tmp/out"
        fi
        msvc=yes
        if grep -qi 'warning' "$tmp/out"; then fail "the msvc -j $jobs debug build warned" "$tmp/out"; fi
        files=$(cd "$d" && ls -A | grep -v '^\.kama-cache$' | tr '\n' ' ')
        [ "$files" = "app.exe app.pdb " ] || fail "msvc -j $jobs: a debug build wrote '$files', not the binary and its PDB alone"
        objdump -p "$d/app.exe" > "$tmp/pe" 2>&1 || true
        grep -q 'RSDS.* pdb app\.pdb)' "$tmp/pe" \
            || fail "msvc -j $jobs: the binary does not name its PDB by file name alone" "$tmp/pe"
        ok "msvc -j $jobs: app.exe and app.pdb, named by file name alone"
        if [ "$have_lldb" = yes ]; then
            lldb -b -o "br set -f probe.kama -l $BPLINE" "$d/app.exe" > "$tmp/lldb" 2>&1 || true
            grep -q "probe.kama:$BPLINE" "$tmp/lldb" \
                || fail "msvc -j $jobs: a breakpoint on probe.kama:$BPLINE did not resolve from the PDB" "$tmp/lldb"
            ok "msvc -j $jobs: br set -f probe.kama -l $BPLINE resolves from the PDB"
        fi
    done
    if [ "$msvc" = yes ]; then
        d="$tmp/msvc_rel"; mkdir -p "$d"
        "$KAMA" build "$tmp/probe.kama" --target x86_64-windows-msvc --release -o "$d/app.exe" > "$tmp/out" 2>&1 \
            || fail "the msvc release build failed" "$tmp/out"
        [ -e "$d/app.pdb" ] && fail "an msvc --release build wrote a PDB; release is deliberately without debug info"
        ok "msvc release: no PDB"
    fi
fi

if [ "$have_lldb" = no ]; then
    echo "check-debug-info: OK (artifacts only — no lldb on this host to set a breakpoint with)"
else
    echo "check-debug-info: OK (a .kama line breakpoint resolves in a debug build from both link arms)"
fi
