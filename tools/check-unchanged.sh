#!/bin/sh
# check-unchanged.sh — what a build leaves alone because nothing changed is what it would have made.
#
# The rule of every cache kama has: it may miss, and it never says "unchanged" when it is not so. check-obj-cache.sh and
# check-obj-cache-headers.sh hold it for one C file's object. This is the rest of a build.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-unchanged: $KAMA not built" >&2; exit 1; fi

WORK=$(mktemp -d)
trap 'kama_rm_tree "$WORK"' EXIT
fail=0
bad() { echo "check-unchanged: FAIL — $1" >&2; fail=1; }
ok()  { echo "  ok: $1"; }

# 1. An asset beside the program is the project's asset. The copy is skipped when it is still its source's, and a file's own
#    time does not say so: `cp -p`, `tar` and `rsync -t` put an older one in its place. Through 0.10.27 a replacement of the
#    same size with an older time kept the old copy, and the program shipped it.
P="$WORK/assets"
mkdir -p "$P/src" "$P/data"
echo '{ "name": "lays", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "assets": "data",
  "modules": { ".": { "visibility": "internal" } } }' > "$P/kama.json"
echo 'fn uint8 main() { return 0; }' > "$P/src/main.kama"
printf 'one' > "$P/data/a.txt"; printf 'same' > "$P/data/b.txt"
printf 'two' > "$WORK/older"; touch -t 202001010000 "$WORK/older"
lay() { ( cd "$P" && "$KAMA" build kama.json -o made/lays ) > "$WORK/log" 2>&1 || { sed 's/^/    /' "$WORK/log" >&2; bad "the build failed $1"; }; }
lay "with assets"
touch -t 203001010000 "$P/made/assets/b.txt"; touch -t 202901010000 "$WORK/mark"   # a time a second copy would take away
cp -p "$WORK/older" "$P/data/a.txt"
lay "after an asset was replaced"
if [ "$(cat "$P/made/assets/a.txt")" = two ]; then ok "an asset replaced by an older file of its size is copied again"
else bad "an asset replaced by an older file of its size kept its old copy"; fi
if [ -n "$(find "$P/made/assets/b.txt" -newer "$WORK/mark")" ]; then ok "one that did not change is not copied again"
else bad "an asset that did not change was copied again"; fi


# 2. ⚠️ A build of nothing changed says so and ends (KR-768), and it is never said when it is not so. One project that has each
#    kind of thing a build is made from, and one edit of each, with what the next build must do and what the program then says.
#    An edit keeps the size and the time of what it replaces wherever it can, since those are what a weaker stamp would ask.
P="$WORK/p"; OUT="$P/made/all"
mkdir -p "$P/src/part" "$P/csrc" "$P/first" "$P/inc" "$P/libs" "$P/dep/src" "$P/dep/csrc" "$WORK/thing/src"
cat > "$P/kama.json" <<'J'
{ "name": "all", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "dependencies": { "dep": { "path": "dep" } },
  "csources": ["csrc/show.c"], "cincludes": ["first", "inc"], "ldflags": ["-Llibs", "-lthing"],
  "modules": { ".": { "visibility": "internal" }, "part": { "visibility": "internal" } } }
J
echo '{ "name": "dep", "version": "0.1.0", "kind": "library", "source": "src", "cincludes": ["csrc"], "modules": { ".": { "visibility": "public" } } }' > "$P/dep/kama.json"
echo 'export { dep1 }; extern "dep.h"; extern fn int32 dep_here(); unsafe fn int32 dep1() { return dep_here() + 0; }' > "$P/dep/src/dep.kama"
echo 'static inline int dep_here(void) { return 1 + 0; }' > "$P/dep/csrc/dep.h"   # its kama's, which kama lays out in the build's folder
echo 'export { part1 }; fn int32 part1() { return 1; }' > "$P/src/part/part.kama"
cat > "$P/src/main.kama" <<'K'
import { dep::dep1, all::part::part1 };
extern "show.h";
extern fn void show(int32 a, int32 b, int32 c);
unsafe fn int32 go() { show(a: 1, b: part1(), c: dep1()); return 0; }
fn uint8 main() { return cast<uint8>(go()); }
K
echo 'void show(int a, int b, int c);' > "$P/csrc/show.h"
cat > "$P/csrc/show.c" <<'C'
#include <stdio.h>
#include "conf.h"
#if __has_include("extra.h")
#define EXTRA 1
#else
#define EXTRA 0
#endif
int thing(void);
void show(int a, int b, int c) { printf("main %d part %d dep %d conf %d extra %d thing %d\n", a, b, c, CONF, EXTRA, thing()); }
C
echo '#define CONF 1' > "$P/inc/conf.h"
# The library the link names, twice over: two static libraries whose `thing` answers 1 and 2.
echo '{ "name": "thing", "version": "0.1.0", "kind": "library", "source": "src", "csources": ["thing.c"], "modules": { ".": { "visibility": "public" } } }' > "$WORK/thing/kama.json"
echo 'export { unused }; fn int32 unused() { return 0; }' > "$WORK/thing/src/thing.kama"
for n in 1 2; do
    echo "int thing(void) { return $n; }" > "$WORK/thing/thing.c"
    "$KAMA" build "$WORK/thing/kama.json" --select OUTPUT=STATIC -o "$WORK/libthing$n.a" > "$WORK/log" 2>&1 || { cat "$WORK/log" >&2; bad "the library would not build"; }
done
cp "$WORK/libthing1.a" "$P/libs/libthing.a"
( cd "$P" && "$KAMA" pkg install kama.json ) > "$WORK/log" 2>&1 || { cat "$WORK/log" >&2; bad "the install failed"; }

FLAGS="-o made/all"
# Two jobs at least: a build of several files in one job has no stamp (`-j 1` hands them to one command), and the runner sets one.
export KAMA_BUILD_JOBS=2
run_build() { ( cd "$P" && KAMA_TIMING=1 "$KAMA" build kama.json $FLAGS "$@" ) > "$WORK/log" 2>&1; }
# ...in spite of a stamp that holds. In a shell of its own: `X=1 f` of a function `f` leaves X set in bash's `sh`, as macOS has it.
run_verified() { ( KAMA_VERIFY_UNCHANGED=1; export KAMA_VERIFY_UNCHANGED; run_build "$@" ); }
# <what> : the build that follows says nothing changed
holds() {
    run_build || { sed 's/^/    /' "$WORK/log" >&2; bad "the build failed: $1"; return 0; }
    if grep -q ' is up to date$' "$WORK/log"; then ok "$1: up to date"
    else bad "$1: built again ($(sed -n 's/^kama-timing: not up to date: //p' "$WORK/log"))"; fi
}
# <what> <what the program must say> : the build that follows builds, and the one after it does not
builds() {
    run_build || { sed 's/^/    /' "$WORK/log" >&2; bad "the build failed: $1"; return 0; }
    if grep -q ' is up to date$' "$WORK/log"; then bad "$1: said to be up to date"; return 0; fi
    why=$(sed -n 's/^kama-timing: not up to date: //p' "$WORK/log")
    got=$("$OUT" | tr -d '\r') || true
    if [ "$got" = "$2" ]; then ok "$1: built ($why)"; else bad "$1: the program says '$got', expected '$2'"; fi
    run_build && grep -q ' is up to date$' "$WORK/log" || bad "$1: the build after it is not up to date ($(sed -n 's/^kama-timing: not up to date: //p' "$WORK/log"))"
}
# <file> <text>: another text in a file's place, its size and its time as they were
swap() { cp -p "$1" "$WORK/was"; printf '%s\n' "$2" > "$1"; touch -r "$WORK/was" "$1"; [ "$(wc -c < "$1")" = "$(wc -c < "$WORK/was")" ] || bad "the guard's edit of $1 changed its size"; }

builds "the first build" "main 1 part 1 dep 1 conf 1 extra 0 thing 1"
[ "$fail" -eq 0 ] || exit 1          # nothing below can say more
swap "$P/src/part/part.kama" 'export { part1 }; fn int32 part1() { return 2; }'
builds "a module of the project" "main 1 part 2 dep 1 conf 1 extra 0 thing 1"
swap "$P/dep/src/dep.kama" 'export { dep1 }; extern "dep.h"; extern fn int32 dep_here(); unsafe fn int32 dep1() { return dep_here() + 1; }'
builds "a dependency's module" "main 1 part 2 dep 2 conf 1 extra 0 thing 1"
swap "$P/dep/csrc/dep.h" 'static inline int dep_here(void) { return 0 + 1; }'
builds "a dependency's header" "main 1 part 2 dep 2 conf 1 extra 0 thing 1"
swap "$P/inc/conf.h" '#define CONF 2'
builds "a header the C reads" "main 1 part 2 dep 2 conf 2 extra 0 thing 1"
echo '#define CONF 3' > "$P/first/conf.h"
builds "a header that appears in an earlier folder" "main 1 part 2 dep 2 conf 3 extra 0 thing 1"
: > "$P/inc/extra.h"
builds "a header the C asked for and did not find" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
touch -r "$P/libs/libthing.a" "$WORK/libthing2.a"; cp -p "$WORK/libthing2.a" "$P/libs/libthing.a"
builds "a library the link names" "main 1 part 2 dep 2 conf 3 extra 1 thing 2"
cp "$WORK/libthing1.a" "$P/libs/libthing.lib"; mkdir -p "$P/other"; cp "$WORK/libthing1.a" "$P/other/libthing.a"
sed 's/"-Llibs", /"-Lother", "-Llibs", /' "$P/kama.json" > "$WORK/m"; cp "$WORK/m" "$P/kama.json"
builds "the manifest" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
rm "$P/other/libthing.a"
builds "a library that is gone" "main 1 part 2 dep 2 conf 3 extra 1 thing 2"
cp "$WORK/libthing1.a" "$P/other/libthing.a"
builds "a library that appears in an earlier folder" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
# A file nobody imports is one more source of its module, and a second definition of a name is refused.
echo 'export { part1 }; fn int32 part1() { return 9; }' > "$P/src/part/twice.kama"
if run_build; then bad "a file that appears in a module: $(tail -n 1 "$WORK/log")"; else ok "a file that appears in a module: its second \`part1\` is refused"; fi
rm "$P/src/part/twice.kama"
builds "a build that failed, and its cause gone" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
bin=
for f in "$OUT" "$OUT.exe"; do [ -f "$f" ] && bin=$f; done
printf 'x' >> "$bin"
builds "the output itself, written to" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
rm "$bin"
builds "the output itself, removed" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
mkdir -p "$P/made/.kama-cache/all"; echo '#define CONF 8' > "$P/made/.kama-cache/all/conf.h"
builds "a header left in the build's own folder" "main 1 part 2 dep 2 conf 8 extra 1 thing 1"   # it is the first one the C finds
rm "$P/made/.kama-cache/all/conf.h"
builds "that header gone" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
mkdir -p "$WORK/env"; echo '#define CONF 7' > "$WORK/env/conf.h"
CPATH=$(kama_native_path "$WORK/env"); export CPATH
builds "a variable the C compiler reads" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
unset CPATH
builds "that variable gone" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
WT_SESSION=another; SHLVL=9; export WT_SESSION SHLVL
holds "another window of the same shell"
# A run builds the project's objects anew and not its output: the edit it saw, taken back, must not leave the next build on them.
cp -p "$P/src/part/part.kama" "$WORK/part"
swap "$P/src/part/part.kama" 'export { part1 }; fn int32 part1() { return 5; }'
( cd "$P" && "$KAMA" run kama.json ) > "$WORK/log" 2>&1 || bad "the run failed"
grep -q 'part 5' "$WORK/log" || bad "the run did not see its edit: $(cat "$WORK/log")"
swap "$P/src/part/part.kama" "$(cat "$WORK/part")"
run_build && got=$("$OUT" | tr -d '\r') && [ "$got" = "main 1 part 2 dep 2 conf 3 extra 1 thing 1" ] && ok "a run between two builds" || bad "a run between two builds: the program says '$got'"

# ...a release build as a debug one, in a place of its own.
FLAGS="--release -o made/rel/all"; OUT="$P/made/rel/all"
builds "a release build" "main 1 part 2 dep 2 conf 3 extra 1 thing 1"
swap "$P/src/part/part.kama" 'export { part1 }; fn int32 part1() { return 3; }'
builds "a release build after an edit" "main 1 part 3 dep 2 conf 3 extra 1 thing 1"
rm "$P/inc/extra.h"
builds "a release build without a header it asked for" "main 1 part 3 dep 2 conf 3 extra 0 thing 1"

# ...and a program of one file, built into the project's folder: its link writes where its C is looked for.
mkdir -p "$WORK/one/src"
echo '{ "name": "one", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } } }' > "$WORK/one/kama.json"
echo 'fn uint8 main() { return 0; }' > "$WORK/one/src/main.kama"
for how in "" "--release"; do
    for _ in 1 2; do ( cd "$WORK/one" && KAMA_TIMING=1 "$KAMA" build kama.json -o one $how ) > "$WORK/log" 2>&1 || { sed 's/^/    /' "$WORK/log" >&2; bad "one file would not build"; }; done
    if grep -q ' is up to date$' "$WORK/log"; then ok "a program in its project's folder ${how:-without flags}: up to date"
    else bad "a program in its project's folder ${how:-without flags}: built again ($(sed -n 's/^kama-timing: not up to date: //p' "$WORK/log"))"; fi
done

# 3. The check of all this: build in spite of a stamp that holds, and compare. It passes here, and says so when something that is
#    not in the stamp went into the build. Such a hole, made on purpose: a `--cc` that reads a file no list names, and leaves
#    it out of its account when it is asked what it does (`-v -E`). One that told of it would be built again by itself.
if run_verified && grep -q '^kama: built again and the same' "$WORK/log"; then ok "a verified build is the same"; else sed 's/^/    /' "$WORK/log" >&2; bad "a verified build is not the same"; fi
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) CC_="sh $(kama_native_path "$WORK")/cc" ;;
    *) CC_="sh $WORK/cc" ;;
esac
REAL=clang; command -v clang >/dev/null 2>&1 || REAL=cc
printf '#!/bin/sh\ncase " $* " in *" -E "*) exec %s "$@" ;; esac\nexec %s "-DSECRET=$(cat "%s/secret")" "$@"\n' "$REAL" "$REAL" "$WORK" > "$WORK/cc"
printf '#include <stdio.h>\nvoid show(int a, int b, int c) { printf("%%d\\n", SECRET + a + b + c); }\n' > "$P/csrc/show.c"
echo 10 > "$WORK/secret"
run_build --cc "$CC_" || { sed 's/^/    /' "$WORK/log" >&2; bad "the build with a wrapper failed"; }
run_build --cc "$CC_" && grep -q ' is up to date$' "$WORK/log" || bad "a build with a wrapper is not up to date after itself ($(sed -n 's/^kama-timing: not up to date: //p' "$WORK/log"))"
echo 20 > "$WORK/secret"
if run_verified --cc "$CC_"; then bad "the verified build did not notice what a wrapper read"
elif grep -q 'made another file' "$WORK/log"; then ok "a verified build notices what the stamp does not hold"
else sed 's/^/    /' "$WORK/log" >&2; bad "the verified build failed for another reason"; fi

# 4. What a build reads goes through the functions that write it down (`Asked` in src/kama.driver.cpp). A direct open beside them
#    is a question the stamp never hears of, so each that stays says `raw:` and why.
direct=$(grep -nE 'std::ifstream|fopen\([^;]*"r|[^_[:alnum:]]l?stat\(|[^_[:alnum:]]access\(|realpath\(|readlink\(|opendir\(|popen\(|std::filesystem' \
    "$ROOT"/src/kama.driver.cpp "$ROOT"/src/kama.cemit*.cpp | grep -v 'raw:' | grep -vE ':[0-9]+: *(//|")' || true)
if [ -z "$direct" ]; then ok "every direct question to the disk says why it is one"
else echo "$direct" | cut -c1-200 >&2; bad "the above ask the disk without the build's stamp hearing of it: use readInput, InFile, fileExists, dirExists, listDir, absolutePath or runCmdCapture, or say \`raw:\` and why"; fi

[ "$fail" -eq 0 ] || exit 1
echo "check-unchanged: PASS"
