#!/bin/sh
# check-cc-gcc.sh — `--cc gcc` builds a kama program, including the FFI callback seam.
#
# What it guards. docs/targets.md names gcc as a `cc` and the driver derives `gcc`→`g++` for C++
# `csources`, so gcc is a SUPPORTED path — and it could not build a hello-world for as long as that was
# written down (KR-72, found 2026-09-17 on msys2 gcc 16.2, reproduced on Linux gcc 13.3). Every compile
# command carried clang's `-Wno-error=incompatible-function-pointer-types`, and an unknown `-Wno-error=`
# spelling is a HARD ERROR on gcc, not an ignored flag:
#
#   cc1: error: '-Wno-error=incompatible-function-pointer-types': no option
#   '-Wincompatible-function-pointer-types'; did you mean '-Wincompatible-pointer-types'?
#
# ⚠️ Hello-world is the shallow half. The DEEP half is the FFI callback seam — handing a kama `fnptr` to
# a C callback field, which is why the demoting flag exists at all. clang names the function-pointer case
# separately, so kama promotes every incompatible pointer to an error and demotes that one back. gcc has
# ONE name for both, so the same promotion REJECTS the seam (measured: `-Werror=incompatible-pointer-types`
# naming the function-pointer assignment). That is why the driver asks the compiler what it is rather than
# stripping one flag, and why this guard builds `tests/callback_qsort.d` rather than just a `main`.
#
# A name test cannot answer the question: `cc` is gcc on most Linux and clang on macOS, and a cross prefix
# or a wrapper can be either. The driver probes `-v` once per distinct `cc` string, so THIS guard
# also pins the `cc` spelling — the one a name test gets wrong.
#
# SKIPS, visibly, where there is no gcc. A visible SKIP is legible in the run output; a silent pass is not.
# Same shape as check-simd-native.sh.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-cc-gcc: $KAMA not built" >&2; exit 1; fi

if ! command -v gcc >/dev/null 2>&1; then
    echo "SKIP check-cc-gcc (no gcc on PATH — this guard is about gcc's own flag spellings)"
    exit 0
fi

TMP=$(mktemp -d)
trap 'kama_rm_tree "$TMP"' EXIT

fail() { echo "check-cc-gcc: FAIL — $1" >&2; exit 1; }

# 1. A hello-world, the shape that could not build at all.
cat > "$TMP/hello.kama" <<'KAMA'
fn uint8 main() { return 7; }
KAMA
if ! "$KAMA" build "$TMP/hello.kama" --cc gcc -o "$TMP/hello" > "$TMP/hello.log" 2>&1; then
    sed 's/^/    /' "$TMP/hello.log" >&2
    fail "\`--cc gcc\` did not build a hello-world"
fi
"$TMP/hello" || rc=$?
[ "${rc:-0}" = 7 ] || fail "the gcc-built hello-world exited ${rc:-0}, expected 7"

# 2. The FFI callback seam: a kama `fnptr` into a C callback field, through gcc's own pointer diagnostics.
EXPECT=$(cat "$ROOT/tests/callback_qsort.d/expect")
if ! "$KAMA" build "$ROOT/tests/callback_qsort.d/sort.kama" --cc gcc -o "$TMP/cb" > "$TMP/cb.log" 2>&1; then
    sed 's/^/    /' "$TMP/cb.log" >&2
    fail "\`--cc gcc\` did not build the FFI callback fixture (tests/callback_qsort.d)"
fi
crc=0; "$TMP/cb" || crc=$?
[ "$crc" = "$EXPECT" ] || fail "the gcc-built callback fixture exited $crc, expected $EXPECT"

# 3. A function that ENDS in an exhaustive `match`. kama proves every path returns; clang agrees, because it
#    treats a switch naming every enumerator of a C enum as total, and gcc does not, so `default: break;` was
#    "control reaches end of non-void function" — fatal under kama's `-Werror=return-type`. Every exhaustive
#    match's default arm now diverges. A tagged enum, a plain enum, and a value-producing match.
cat > "$TMP/match.kama" <<'KAMA'
type enum Tri { A, B, C }
fn int32 pick(Optional<int32> o) { match (o) { case Some(value: v): { return v; } case None: { return 0; } }; }
fn int32 rank(Tri t) { match (t) { case A: { return 1; } case B: { return 2; } case C: { return 3; } }; }
fn int32 val(Tri t) { int32 r = match (t) { case A: 10; case B: 20; case C: 30; }; return r; }
fn uint8 main() { return cast<uint8>(pick(o: Optional::Some(value: 3)) + rank(t: Tri::C) + val(t: Tri::A)); }   // 16
KAMA
if ! "$KAMA" build "$TMP/match.kama" --cc gcc -o "$TMP/match" > "$TMP/match.log" 2>&1; then
    sed 's/^/    /' "$TMP/match.log" >&2
    fail "\`--cc gcc\` did not build functions that end in an exhaustive \`match\`"
fi
mrc=0; "$TMP/match" || mrc=$?
[ "$mrc" = 16 ] || fail "the gcc-built exhaustive-match program exited $mrc, expected 16"

# 4. `--cc cc`, the spelling a name test gets wrong. Skipped where `cc` is absent.
if command -v cc >/dev/null 2>&1; then
    if ! "$KAMA" build "$TMP/hello.kama" --cc cc -o "$TMP/hello_cc" > "$TMP/cc.log" 2>&1; then
        sed 's/^/    /' "$TMP/cc.log" >&2
        fail "\`--cc cc\` did not build a hello-world (the driver must ASK what \`cc\` is, not guess)"
    fi
    crc=0; "$TMP/hello_cc" || crc=$?
    [ "$crc" = 7 ] || fail "the \`cc\`-built hello-world exited $crc, expected 7"
fi

# 5. kama's C from clang and a C++ `csources` unit from g++, in one build. Each command carries the flags of
#    the driver that RUNS it: clang's `-mno-incremental-linker-compatible` (Windows) once rode the shared
#    prefix into g++, which refuses it by name, so every Windows build with a `.cpp` csource and `--cxx g++`
#    failed (0.9.573–0.9.666). Both arms: `-j 4` compiles each unit on its own; `-j 1` compiles kama's C in
#    the one invocation that links, with the C++ driver.
MIXED=""
if command -v clang >/dev/null 2>&1 && command -v g++ >/dev/null 2>&1; then
    CX="$ROOT/tests/csources_cxx.d"; want=$(cat "$CX/expect")
    for j in 1 4; do
        if ! "$KAMA" build "$CX/kama.json" --cc clang --cxx g++ -j "$j" -o "$TMP/cx$j" > "$TMP/cx$j.log" 2>&1; then
            sed 's/^/    /' "$TMP/cx$j.log" >&2
            fail "\`--cc clang --cxx g++\` did not build a C++ \`csources\` unit at -j $j"
        fi
        xrc=0; "$TMP/cx$j" || xrc=$?
        [ "$xrc" = "$want" ] || fail "the clang+g++ build at -j $j exited $xrc, expected $want"
    done
    MIXED=", clang's C beside g++'s C++ at -j 1 and -j 4"
fi

ALSO=""
command -v cc >/dev/null 2>&1 && ALSO=", and so does cc"
echo "check-cc-gcc: PASS (gcc builds a program, the FFI callback seam and functions ending in an exhaustive match$ALSO$MIXED)"
