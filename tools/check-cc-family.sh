#!/bin/sh
# check-cc-family.sh — a build flag gated on the C compiler's family (`CC_CLANG`, `CC_GCC`; KR-483) reaches exactly
# the commands whose driver is of that family.
#
# Why it exists. clang and gcc spell some flags differently and each refuses or drops the other's: the 32 KiB
# stack-frame guard is `-Wframe-larger-than=N -Werror=frame-larger-than` on clang, which gcc refuses by name on every
# unit, and `-Werror=frame-larger-than=N` on gcc, which clang warns it does not know and DROPS, so the guard was off
# with no error (measured 0.9.1082). No single spelling serves both, so a flag entry may gate on the family, and kama
# judges it against the driver that RUNS each command: `--cc clang --cxx g++` gives a C unit clang's spelling and a
# C++ unit g++'s, and the one invocation that compiles kama's C and links under g++ gets g++'s too.
#
# 1. Stub drivers (every host): the exact command lines, per unit, per driver, at -j 4 and -j 1.
# 2. A family gate on a driver kama cannot tell is refused, a negated one too; `--define CC_CLANG` is refused.
# 3. The `-v` probe runs in the C locale: a shim answers `gcc version` under LC_ALL=C and `gcc-Version` otherwise,
#    as a translated gcc does, with the guard's own environment German.
# 4. Real compilers, each family the host has (asked by `-v`, since macOS's `gcc` is clang; a missing one SKIPs
#    visibly): tests/flag_cc_family.d agrees with its compiler; the frame guard refuses a 40 KB frame under each
#    family and builds a small one; clang's C beside g++'s C++ with family-gated `cflags` and `cxxflags`.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-cc-family: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-cc-family: FAIL — $1" >&2; exit 1; }
show() { sed 's/^/    /' "$1" >&2; }

proj() {   # proj <dir> <extra manifest keys, JSON members> [<a .cpp csource too: yes>]
    mkdir -p "$tmp/$1/src"
    printf 'fn uint8 main() { return 0; }\n' > "$tmp/$1/src/main.kama"
    if [ "${3:-}" = yes ]; then
        printf 'extern "C" int kama_test_cxx(void) { return 0; }\n' > "$tmp/$1/src/unit.cpp"
    fi
    printf '{ "name": "%s", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",\n  %s,\n  "modules": { ".": { "visibility": "internal" } } }\n' "$1" "$2" > "$tmp/$1/kama.json"
}
GATED='"cflags":   ["-DKRCF_PLAIN", { "flag": "-DKRCF_C_CLANG", "compileFor": ["CC_CLANG"] },
                         { "flag": "-DKRCF_C_GCC", "compileFor": ["CC_GCC"] }],
  "cxxflags": [{ "flag": "-DKRCF_X_CLANG", "compileFor": ["CC_CLANG"] }, { "flag": "-DKRCF_X_GCC", "compileFor": ["CC_GCC"] }],
  "ldflags":  [{ "flag": "-DKRCF_L_CLANG", "compileFor": ["CC_CLANG"] }, { "flag": "-DKRCF_L_GCC", "compileFor": ["CC_GCC"] }]'

# ---- 1. Stub drivers --------------------------------------------------------------------------------------------
# A stub prints its command line; its `-v` line names the family it plays, so `ccFamily` reads it as that family.
proj stub "$GATED"
proj stubx "$GATED,
  \"csources\": [\"src/unit.cpp\"]" yes
CL="echo clang version CC:"; GC="echo gcc version CC:"; GX="echo gcc version CXX:"

"$KAMA" build "$tmp/stub/kama.json" --cc "$CL" --no-cache -o "$tmp/stub/app" > "$tmp/s1" 2>&1 || true
grep -q -- '-DKRCF_C_CLANG' "$tmp/s1" && ! grep -q -- '_GCC' "$tmp/s1" && grep -q -- '-DKRCF_L_CLANG' "$tmp/s1" \
    && grep -q -- '-DKRCF_PLAIN' "$tmp/s1" \
    || { show "$tmp/s1"; fail "under a clang driver, the clang-gated entries must reach the lines and the gcc-gated ones none"; }
"$KAMA" build "$tmp/stub/kama.json" --cc "$GC" --no-cache -o "$tmp/stub/app" > "$tmp/s2" 2>&1 || true
grep -q -- '-DKRCF_C_GCC' "$tmp/s2" && ! grep -q -- '_CLANG' "$tmp/s2" && grep -q -- '-DKRCF_L_GCC' "$tmp/s2" \
    || { show "$tmp/s2"; fail "under a gcc driver, the gcc-gated entries must reach the lines and the clang-gated ones none"; }

# clang for C, g++ for C++, each unit on its own (-j 4): a C unit gets clang's spelling, the C++ unit g++'s, and the
# link (the C++ driver's, since C++ links) g++'s.
"$KAMA" build "$tmp/stubx/kama.json" --cc "$CL" --cxx "$GX" -j 4 --no-cache -o "$tmp/stubx/app" > "$tmp/s3" 2>&1 || true
grep '^clang version CC:.* -c ' "$tmp/s3" > "$tmp/s3c" || true
grep '^gcc version CXX:.* -c ' "$tmp/s3" > "$tmp/s3x" || true
grep '^gcc version CXX:' "$tmp/s3" | grep -v ' -c ' > "$tmp/s3l" || true
[ -s "$tmp/s3c" ] && [ -s "$tmp/s3x" ] && [ -s "$tmp/s3l" ] \
    || { show "$tmp/s3"; fail "-j 4 with --cc clang --cxx g++ did not compile each unit on its own and link with the C++ driver"; }
! grep -q -- '_GCC' "$tmp/s3c" && grep -q -- '-DKRCF_C_CLANG' "$tmp/s3c" \
    || { show "$tmp/s3c"; fail "a C unit under clang must carry clang's cflags entry, and no gcc one"; }
! grep -q -- '_CLANG' "$tmp/s3x" && grep -q -- '-DKRCF_C_GCC' "$tmp/s3x" && grep -q -- '-DKRCF_X_GCC' "$tmp/s3x" \
    || { show "$tmp/s3x"; fail "the C++ unit under g++ must carry g++'s cflags and cxxflags entries, and no clang one"; }
! grep -q -- '_CLANG' "$tmp/s3l" && grep -q -- '-DKRCF_L_GCC' "$tmp/s3l" \
    || { show "$tmp/s3l"; fail "the link under g++ must carry g++'s ldflags entry, and no clang one"; }
# -j 1: kama's C compiles in the one invocation that links, under g++, so it takes g++'s cflags entry.
"$KAMA" build "$tmp/stubx/kama.json" --cc "$CL" --cxx "$GX" -j 1 --no-cache -o "$tmp/stubx/app" > "$tmp/s4" 2>&1 || true
grep '^gcc version CXX:' "$tmp/s4" | grep -v ' -c ' > "$tmp/s4l" || true
[ -s "$tmp/s4l" ] && ! grep -q -- '_CLANG' "$tmp/s4l" && grep -q -- '-DKRCF_C_GCC' "$tmp/s4l" \
    || { show "$tmp/s4"; fail "-j 1: kama's C, compiled by g++ in the linking invocation, must carry g++'s cflags entry alone"; }

# ---- 2. Refusals ------------------------------------------------------------------------------------------------
if "$KAMA" build "$tmp/stub/kama.json" --cc "echo CC:" --no-cache -o "$tmp/stub/app" > "$tmp/r1" 2>&1; then
    fail "a family-gated flag on a driver whose family kama cannot tell was built"
fi
grep -q "cannot tell which family" "$tmp/r1" || { show "$tmp/r1"; fail "the unknown-family refusal did not say so"; }
proj neg '"cflags": [{ "flag": "-DKRCF_NOT_GCC", "compileFor": ["!CC_GCC"] }]'
if "$KAMA" build "$tmp/neg/kama.json" --cc "echo CC:" --no-cache -o "$tmp/neg/app" > "$tmp/r2" 2>&1; then
    fail "a negated family gate on an unknown driver was built: \`!CC_GCC\` there is a guess"
fi
grep -q "cannot tell which family" "$tmp/r2" || { show "$tmp/r2"; fail "the negated unknown-family refusal did not say so"; }
proj plain '"cflags": ["-DKRCF_PLAIN"]'
"$KAMA" build "$tmp/plain/kama.json" --cc "echo CC:" --no-cache -o "$tmp/plain/app" > "$tmp/r3" 2>&1 || true
grep -q "cannot tell which family" "$tmp/r3" && { show "$tmp/r3"; fail "a build with no family gate was refused for its driver's family"; }
for spelling in "--define CC_CLANG" "--undefine CC_GCC"; do
    # shellcheck disable=SC2086  # two words on purpose
    if "$KAMA" check $spelling "$tmp/plain/kama.json" > "$tmp/r4" 2>&1; then fail "\`$spelling\` was accepted"; fi
    grep -q "kama derives" "$tmp/r4" || { show "$tmp/r4"; fail "\`$spelling\` was refused, but not as a derived fact"; }
done

# ---- 3. The probe's locale --------------------------------------------------------------------------------------
cat > "$tmp/gccshim" <<'EOF'
#!/bin/sh
# Answers `-v` as a gcc built with translations does: its version line through gettext.
case " $* " in
    *" -v "*) if [ "${LC_ALL:-}" = C ]; then echo "gcc version 99.0.0 (shim)"; else echo "gcc-Version 99.0.0 (shim)"; fi
              exit 0 ;;
esac
echo "GCCSHIM: $*"
EOF
chmod +x "$tmp/gccshim"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) SHIM="sh $(kama_native_path "$tmp")/gccshim" ;;
    *)                    SHIM="$tmp/gccshim" ;;
esac
LC_ALL=de_DE.UTF-8 LANG=de_DE.UTF-8 "$KAMA" build "$tmp/stub/kama.json" --cc "$SHIM" --no-cache -o "$tmp/stub/app" > "$tmp/l1" 2>&1 || true
grep -q -- '-DKRCF_C_GCC' "$tmp/l1" && ! grep -q "cannot tell which family" "$tmp/l1" \
    || { show "$tmp/l1"; fail "a gcc that translates its \`-v\` was not read as gcc: the probe must run in the C locale"; }

# ---- 4. Real compilers --------------------------------------------------------------------------------------------
family_of() {   # the family a driver's own -v names, "" when absent or neither
    v=$("$1" -v 2>&1 | grep -E 'clang version|gcc version' | head -1) || true
    case "$v" in *"clang version"*) echo clang ;; *"gcc version"*) echo gcc ;; *) echo "" ;; esac
}
HAVE=""
for cc in clang gcc; do
    command -v "$cc" >/dev/null 2>&1 || continue
    [ "$(family_of "$cc")" = "$cc" ] || continue    # macOS's `gcc` is clang: it proves nothing new
    HAVE="$HAVE $cc"
done
[ -n "$HAVE" ] || { echo "SKIP check-cc-family §4 (neither a clang nor a gcc on PATH)"; }

FX="$ROOT/tests/flag_cc_family.d"; want=$(cat "$FX/expect")
mkdir -p "$tmp/frame/src"
cat > "$tmp/frame/src/main.kama" <<'KAMA'
extern "frame.h";
extern fn int32 kama_test_frame(int32 n);
unsafe fn int32 run() { return kama_test_frame(n: 3); }
fn uint8 main() { return cast<uint8>(run()); }
KAMA
printf 'int kama_test_frame(int n);\n' > "$tmp/frame/src/frame.h"
frame_proj() {   # frame_proj <small|big>: a frame of 400 or 40,000 bytes, under the per-family guard
    kama_rm_tree "$tmp/f_$1" && cp -r "$tmp/frame" "$tmp/f_$1"
    bytes=400; [ "$1" = big ] && bytes=40000
    printf '#include "frame.h"\n#include <string.h>\nint kama_test_frame(int n) { volatile char b[%s]; memset((char *)b, n, sizeof b); return b[n] + 39; }\n' \
        "$bytes" > "$tmp/f_$1/src/frame.c"
    printf '{ "name": "frame", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "csources": ["src/frame.c"],
  "cflags": ["-Wframe-larger-than=32768",
             { "flag": "-Werror=frame-larger-than",       "compileFor": ["CC_CLANG"] },
             { "flag": "-Werror=frame-larger-than=32768", "compileFor": ["CC_GCC"] }],
  "modules": { ".": { "visibility": "internal" } } }\n' > "$tmp/f_$1/kama.json"
}
frame_proj small; frame_proj big
for cc in $HAVE; do
    if ! "$KAMA" build "$FX/kama.json" --cc "$cc" -o "$tmp/fam_$cc" > "$tmp/fam_$cc.log" 2>&1; then
        show "$tmp/fam_$cc.log"; fail "tests/flag_cc_family.d did not build with --cc $cc"
    fi
    rc=0; "$tmp/fam_$cc" || rc=$?
    [ "$rc" = "$want" ] || fail "tests/flag_cc_family.d under $cc exited $rc, expected $want: a gate disagreed with its compiler"
    if ! "$KAMA" build "$tmp/f_small/kama.json" --cc "$cc" -o "$tmp/fs_$cc" > "$tmp/fs_$cc.log" 2>&1; then
        show "$tmp/fs_$cc.log"; fail "the frame guard refused a 400-byte frame under $cc"
    fi
    if "$KAMA" build "$tmp/f_big/kama.json" --cc "$cc" -o "$tmp/fb_$cc" > "$tmp/fb_$cc.log" 2>&1; then
        fail "the frame guard let a 40,000-byte frame through under $cc: its spelling did not reach $cc"
    fi
    grep -qi "frame" "$tmp/fb_$cc.log" || { show "$tmp/fb_$cc.log"; fail "the 40 KB frame under $cc failed, but not on the frame guard"; }
done

MIXED=""
if command -v clang >/dev/null 2>&1 && command -v g++ >/dev/null 2>&1 \
   && [ "$(family_of clang)" = clang ] && [ "$(family_of g++)" = gcc ]; then
    proj realx '"cflags":   [{ "flag": "-fbracket-depth=4096", "compileFor": ["CC_CLANG"] }],
  "cxxflags": [{ "flag": "-fbracket-depth=4096", "compileFor": ["CC_CLANG"] },
               { "flag": "-Werror=frame-larger-than=32768", "compileFor": ["CC_GCC"] }],
  "csources": ["src/unit.cpp"]' yes
    for j in 1 4; do
        if ! "$KAMA" build "$tmp/realx/kama.json" --cc clang --cxx g++ -j "$j" -o "$tmp/realx$j" > "$tmp/realx$j.log" 2>&1; then
            show "$tmp/realx$j.log"; fail "--cc clang --cxx g++ at -j $j: a clang-gated flag reached g++, or a gcc-gated one clang"
        fi
    done
    MIXED=", and clang's C beside g++'s C++ at -j 1 and -j 4"
fi

echo "check-cc-family: PASS (a family-gated flag reaches each command by the family of the driver that runs it, at -j 4"
echo "  and -j 1; an unknown driver refuses a family gate, negated too; the probe reads a translated gcc in the C locale;"
echo "  real compilers checked:${HAVE:- none}, each agreeing with its gates and holding the frame guard$MIXED)"
