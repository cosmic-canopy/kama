#!/bin/sh
# check-obj-cache-headers.sh — a cached object is made again when what its C READ, or where that was FOUND, changes (KR-811).
#
# The other half of check-obj-cache.sh, which asks what one edited kama file or header recompiles. An object is as good as
# the files it was made from AND the places the compiler looked for them, and a compiler lists only the first. So each
# case here is one edit, the build that follows it, and what the program then says: a stale object shows as yesterday's
# answer. Through 0.9.1515 most of these printed it.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-obj-cache-headers: $KAMA not built" >&2; exit 1; fi

KAMA_BUILD_JOBS=2          # the cache is the per-TU path's (see check-obj-cache.sh)
export KAMA_BUILD_JOBS

WORK=$(mktemp -d)
trap 'kama_rm_tree "$WORK"' EXIT
fail=0
bad() { echo "check-obj-cache-headers: FAIL — $1" >&2; fail=1; }
ok()  { echo "  ok: $1"; }
# As check-obj-cache.sh's: which objects a build rewrote.
# A build of nothing changed ends before it looks at an object (KR-768, check-unchanged.sh), so its stamp goes first: what is
# asked here is whether the objects hold.
mark()      { find "$WORK" -name '*.unchanged' -exec rm -f {} \;; sleep 1; : > "$WORK/mark"; sleep 1; }
rewritten() { find "$1" -name '*.o' -newer "$WORK/mark" -print 2>/dev/null | sed 's|.*/||' | sort | tr '\n' ' '; }

# 1. ⚠️ What the C compiler LOOKED FOR, as well as what it read (KR-811). A header that appears in an earlier folder takes
#    an `#include` over, and one that appears anywhere answers a `__has_include`, while every file the object was made
#    from is untouched. Each line below is one edit of a project whose C prints what it sees, built with the cache;
#    through 0.9.1515 most of them printed the line before. In a folder with a space in its name, built from the folder
#    above it, so every path the compiler lists holds the space: through 0.9.1515 nothing edited there was ever noticed.
W="$WORK/w x"; P="$W/p"
mkdir -p "$P/src" "$P/first/sub" "$P/second" "$P/sys"
manifest() { cat > "$P/kama.json" <<JSON
{ "name": "looks", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "csources": ["first/show.c", "second/other.c"], "cflags": [$1],
  "modules": { ".": { "visibility": "internal" } } }
JSON
}
SYS="\"-isystem\", \"w x/p/sys\", \"-Iw x/p/later\", \"-DNAMED=\\\"named.h\\\"\""
manifest "$SYS"
printf 'extern "show.h";\nextern fn int32 show();\nunsafe fn int32 go() { return show(); }\nfn uint8 main() { return cast<uint8>(go()); }\n' > "$P/src/main.kama"
cat > "$P/first/show.c" <<'C'
#include <stdio.h>
#include "conf.h"
#include <sysconf.h>
#include NAMED
#ifndef __has_include              /* as Apple's sys/cdefs.h has it: the name defined here is no question */
#define __has_include(x) 0
#endif
#if defined(__has_include)
# if __has_include("extra.h") /* asked, and
     answered no */ || __has_include("later.h") || __has_include("sub/late.h")
#  define EXTRA 1
# endif
#endif
#ifndef EXTRA
#define EXTRA 0
#endif
int show(void) { printf("conf %d sys %d named %d extra %d\n", CONF, SYS, NAMED_V, EXTRA); return 0; }
C
printf 'int show(void);\n' > "$P/first/show.h"
printf 'int other;\n' > "$P/second/other.c"
printf '#define CONF 1\n' > "$P/second/conf.h"
printf '#define SYS 1\n' > "$P/sys/sysconf.h"
printf '#define NAMED_V 1\n' > "$P/second/named.h"
sees() { # <what was edited> <the line the program must print> [kama build flags]
    what=$1 want=$2; shift 2
    ( cd "$WORK" && "$KAMA" build "w x/p/kama.json" -o "w x/p/looks" "$@" ) >"$WORK/build.log" 2>&1 \
        || { sed 's/^/    /' "$WORK/build.log" >&2; bad "the build failed after: $what"; return 0; }
    got=$("$P/looks" | tr -d '\r') || true
    if [ "$got" = "$want" ]; then ok "$what ($got)"; else bad "$what: the program says '$got', expected '$want'"; fi
}
sees "a project whose C reads headers from four folders" "conf 1 sys 1 named 1 extra 0"
mark; sees "nothing" "conf 1 sys 1 named 1 extra 0"
got=$(rewritten "$P/.kama-cache"); [ -z "$got" ] || bad "a rebuild of nothing recompiled: $got"
printf 'notes\n' > "$P/first/notes.txt"; printf '#define X 1\n' > "$P/first/unasked.h"
mark; sees "a file nobody asked for appears in a searched folder" "conf 1 sys 1 named 1 extra 0"
got=$(rewritten "$P/.kama-cache"); [ -z "$got" ] || bad "an unrelated new file recompiled: $got"
printf '#define CONF 2\n' > "$P/second/conf.h";         sees "a listed header is edited" "conf 2 sys 1 named 1 extra 0"
printf 'fn uint8 main() { return cast<uint8>(go()); }\nextern "show.h";\nextern fn int32 show();\nunsafe fn int32 go() { return show() + 7; }\n' > "$P/src/main.kama"
sees "a kama file is edited" "conf 2 sys 1 named 1 extra 0"
rc=0; "$P/looks" >/dev/null || rc=$?; [ "$rc" = 7 ] || bad "an edited kama file did not reach the program: it exits $rc, not 7"
printf '#define CONF 3\n' > "$P/first/conf.h";          sees "a header appears in an earlier folder" "conf 3 sys 1 named 1 extra 0"
printf '#define NAMED_V 2\n' > "$P/first/named.h";      sees "...and one a macro names" "conf 3 sys 1 named 2 extra 0"
rm "$P/first/conf.h" "$P/first/named.h";                sees "both go again" "conf 2 sys 1 named 1 extra 0"
: > "$P/second/extra.h";                                sees "a header a \`__has_include\` asked for appears" "conf 2 sys 1 named 1 extra 1"
rm "$P/second/extra.h";                                 sees "...and goes" "conf 2 sys 1 named 1 extra 0"
mkdir "$P/later"; : > "$P/later/later.h";               sees "a searched folder that did not exist is made" "conf 2 sys 1 named 1 extra 1"
rm "$P/later/later.h";                                  sees "...and emptied" "conf 2 sys 1 named 1 extra 0"
printf '#define SYS 2\n' > "$P/sys/sysconf.h";          sees "a system header is edited" "conf 2 sys 2 named 1 extra 0"
mkdir "$WORK/env"; : > "$WORK/env/extra.h"
CPATH=$(kama_native_path "$WORK/env"); export CPATH;     sees "the environment adds a folder" "conf 2 sys 2 named 1 extra 1"
unset CPATH;                                            sees "...and drops it" "conf 2 sys 2 named 1 extra 0"
printf -- '-DUNUSED=1\n' > "$P/flags.txt"; manifest "$SYS, \"@w x/p/flags.txt\""
printf '#ifndef SYS\n#define SYS 2\n#endif\n' > "$P/sys/sysconf.h"
sees "flags read from a file" "conf 2 sys 2 named 1 extra 0"
printf -- '-DSYS=5\n' > "$P/flags.txt";                 sees "...which is edited" "conf 2 sys 5 named 1 extra 0"

# 2. A compile that did not end well leaves no stamp. The compiler here is a wrapper that does one more thing after it:
#     fails, as an interrupted build ends, with the new object already written; or edits a header the compile has read, as
#     a person at the keyboard does. Then the edit is undone, and the build must not take the object of the edit for it.
#     It also answers as `zig cc` does, which cannot be asked about `NUL` and names a new temp file each time.
cat > "$WORK/cc.sh" <<'SH'
cc=$KAMA_GUARD_CC
case "$*" in
    *-E*NUL*|*-E*/dev/null*) echo "error: CacheCheckFailed" >&2; exit 1 ;;   # as `zig cc` on Windows
    *-v*-E*) echo " cc1 -dependency-file \"/tmp/$$-x.o.d\" -x c" >&2 ;;          # as `zig cc`: a name by chance
esac
"$cc" "$@"; rc=$?
case "$*" in *show.c*-o*) [ -z "${KAMA_GUARD_AFTER:-}" ] || sh -c "$KAMA_GUARD_AFTER" || rc=1 ;; esac
exit $rc
SH
KAMA_GUARD_CC=${CC:-cc}; command -v clang >/dev/null 2>&1 && KAMA_GUARD_CC=clang; export KAMA_GUARD_CC
CCW="sh $(kama_native_path "$WORK/cc.sh")"
sees "a compiler behind a script" "conf 2 sys 5 named 1 extra 0" --cc "$CCW"
mark; sees "...and nothing" "conf 2 sys 5 named 1 extra 0" --cc "$CCW"
got=$(rewritten "$P/.kama-cache"); [ -z "$got" ] || bad "a rebuild of nothing recompiled, by a compiler that answers as zig does: $got"
printf '#define CONF 4\n' > "$P/second/conf.h"
( cd "$WORK" && KAMA_GUARD_AFTER=false "$KAMA" build "w x/p/kama.json" -o "w x/p/looks" --cc "$CCW" ) >/dev/null 2>&1 && bad "a failing compiler did not fail the build"
printf '#define CONF 2\n' > "$P/second/conf.h";         sees "an edit whose build failed is undone" "conf 2 sys 5 named 1 extra 0" --cc "$CCW"
printf '#define CONF 5\n' > "$P/second/conf.h"
kama_rm_tree "$P/.kama-cache"   # a first compile: nothing it reads was hashed before it ran
( cd "$WORK" && KAMA_GUARD_AFTER="printf '#define CONF 6\n' > '$P/second/conf.h'" "$KAMA" build "w x/p/kama.json" -o "w x/p/looks" --cc "$CCW" ) >/dev/null 2>&1 || bad "the build failed as a header was edited"
sees "a header edited while its compile ran" "conf 6 sys 5 named 1 extra 0" --cc "$CCW"
# Through 0.10.28 only the folders on the compiler's list were asked whether they had changed, not one below them.
kama_rm_tree "$P/.kama-cache"
( cd "$WORK" && KAMA_GUARD_AFTER=": > '$P/first/sub/late.h'" "$KAMA" build "w x/p/kama.json" -o "w x/p/looks" --cc "$CCW" ) >/dev/null 2>&1 || bad "the build failed as a header appeared"
sees "a header that appeared below a searched folder while a compile ran" "conf 6 sys 5 named 1 extra 1" --cc "$CCW"

# 3. An assembler's `.incbin` reads a file no compiler lists, so an object holding one is made every time.
mkdir -p "$WORK/i/src"
printf '{ "name": "inc", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",\n  "csources": ["src/blob.c"], "modules": { ".": { "visibility": "internal" } } }\n' > "$WORK/i/kama.json"
printf 'int blob(void);\n' > "$WORK/i/src/blob.h"
printf 'extern "blob.h";\nextern fn int32 blob();\nunsafe fn int32 go() { return blob(); }\nfn uint8 main() { return cast<uint8>(go()); }\n' > "$WORK/i/src/main.kama"
cat > "$WORK/i/src/blob.c" <<'C'
#ifdef __APPLE__
#define NAME "_kama_guard_blob"
#else
#define NAME "kama_guard_blob"
#endif
__asm__(".data\n.globl " NAME "\n" NAME ":\n.incbin \"src/blob.bin\"\n.text\n");
extern const unsigned char kama_guard_blob[];
int blob(void) { return kama_guard_blob[0] - 'A'; }
C
for want in 3 5; do
    [ "$want" = 3 ] && printf D > "$WORK/i/src/blob.bin" || printf F > "$WORK/i/src/blob.bin"
    ( cd "$WORK/i" && "$KAMA" build kama.json -o inc ) >"$WORK/build.log" 2>&1 || { sed 's/^/    /' "$WORK/build.log" >&2; bad "the .incbin build failed"; }
    rc=0; "$WORK/i/inc" || rc=$?
    if [ "$rc" = "$want" ]; then ok "a file an assembler reads is seen ($rc)"; else bad "a file an assembler reads: the program exits $rc, not $want"; fi
done
# ...and so is one whose header asks through a macro: no line says which name.
printf '#define HAS(f) __has_include(f)\n#if HAS("more.h")\nint blob(void) { return 5; }\n#else\nint blob(void) { return 3; }\n#endif\n' > "$WORK/i/src/blob.c"
for want in 3 5; do
    [ "$want" = 3 ] || : > "$WORK/i/src/more.h"
    ( cd "$WORK/i" && "$KAMA" build kama.json -o inc ) >"$WORK/build.log" 2>&1 || { sed 's/^/    /' "$WORK/build.log" >&2; bad "the build of a macro that asks failed"; }
    rc=0; "$WORK/i/inc" || rc=$?
    if [ "$rc" = "$want" ]; then ok "a header asked for through a macro is seen ($rc)"; else bad "a header asked for through a macro: the program exits $rc, not $want"; fi
done

[ "$fail" -eq 0 ] || exit 1
echo "check-obj-cache-headers: PASS (an object is made again when a header it read, or the place one was looked for, changes)"
