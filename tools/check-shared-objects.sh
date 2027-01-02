#!/bin/sh
# check-shared-objects.sh — a fetched package's C is compiled once for a user, and what is shared is what a clean build makes (KR-768).
#
# `.kama-cache/` belongs to one output, so a package's C was compiled again in every project. Its objects are kept beside the
# package store too (`<store>/.objects/<kama's version>/`), and a build whose own cache has none takes them from there.
#
# ⚠️ As in check-obj-cache.sh the dangerous direction is REUSE, so most of what is asked here is what must MISS: another
# flag, a changed header, an entry cut short or edited, an object that names its project, a package being edited. And what is taken
# must be the bytes `--no-cache` compiles in that project.
#
# It is all asked with the host's own compiler, and the first part again with the other of clang and gcc, where there is one: each says
# what it was asked, and sets the folder debug information is relative to, in its own way.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-shared-objects: $KAMA not built" >&2; exit 1; fi

# The objects are kept on the per-file compile path, which `-j 1` is not (see check-obj-cache.sh).
KAMA_BUILD_JOBS=2; export KAMA_BUILD_JOBS
KAMA_TIMING=1; export KAMA_TIMING          # a build says each object it takes: `kama-timing: shared: csrc__clib__add.c.o`

TMP=$(mktemp -d)
trap 'kama_rm_tree "$TMP"' EXIT
fail=0
bad() { echo "check-shared-objects: FAIL — $1" >&2; fail=1; }
ok()  { echo "  ok: $1"; }

W=$(kama_native_path "$TMP")
KAMA_STORE="$W/store"; export KAMA_STORE
OBJECTS="$TMP/store/.objects"

mkdir -p "$TMP/clib/csrc" "$TMP/clib/inc" "$TMP/sys"
cat > "$TMP/clib/kama.json" <<'JSON'
{ "name": "clib", "version": "1.2.3", "kind": "library", "entry": "src/clib.kama", "source": "src",
  "csources": ["csrc/add.c", "csrc/more.cpp"], "cincludes": ["inc"], "modules": { ".": { "visibility": "public" } } }
JSON
mkdir -p "$TMP/clib/src"
cat > "$TMP/clib/src/clib.kama" <<'KAMA'
export { total };
extern "clib.h";
extern fn int32 clib_add(int32 a, int32 b);
extern fn int32 clib_more(int32 a);
unsafe fn int32 total(int32 a) { return clib_more(a: clib_add(a: a, b: 1)); }
KAMA
printf '#pragma once\n#include <stdint.h>\n#ifdef __cplusplus\nextern "C" {\n#endif\nint32_t clib_add(int32_t a, int32_t b);\nint32_t clib_more(int32_t a);\n#ifdef __cplusplus\n}\n#endif\n' > "$TMP/clib/inc/clib.h"
# `extra.h` is one of the system's, here in a folder the environment names, so it can change under the package.
printf '#include "clib.h"\n#include <extra.h>\nint32_t clib_add(int32_t a, int32_t b) { return a + b + EXTRA; }\n' > "$TMP/clib/csrc/add.c"
printf '#include "clib.h"\nint32_t clib_more(int32_t a) { return a * 2; }\n' > "$TMP/clib/csrc/more.cpp"
echo '#define EXTRA 0' > "$TMP/sys/extra.h"
CPATH="$W/sys"; export CPATH
( cd "$TMP" && tar -czf clib.tgz clib )

# A project of its own that calls the package, and its flags for all the C of its build, the package's too.
manifest() {   # <folder> <name> [<flag>, as JSON]
    cat > "$TMP/$1/kama.json" <<JSON
{ "name": "$2", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src", "cflags": [${3-}],
  "dependencies": { "clib": { "url": "file:///${W#/}/clib.tgz" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
}
project() {    # <folder> <name>
    mkdir -p "$TMP/$1/src"
    manifest "$1" "$2"
    printf 'import { clib::total };\nfn uint8 main() { return cast<uint8>(total(a: 20)); }\n' > "$TMP/$1/src/main.kama"
    ( cd "$TMP/$1" && "$KAMA" pkg install kama.json ) > "$TMP/install.log" 2>&1 || { cat "$TMP/install.log" >&2; bad "$1 did not install"; }
}
# Builds it, each project's output by a name of its own, runs it, and sets `took` to the objects it took and `answer` to what it returned.
build() {
    in=$1; shift
    app=${APP:-$(basename "$in")}
    ( cd "$TMP/$in" && "$KAMA" build kama.json -o "out/$app" "$@" ) > "$TMP/build.log" 2>&1 || { sed 's/^/    /' "$TMP/build.log" >&2; bad "$in did not build ($*)"; return 0; }
    took=$(sed -n 's/^kama-timing: shared: csrc__clib__//p' "$TMP/build.log" | tr -d '\r' | sort | tr '\n' ' ')
    answer=0; "$TMP/$in/out/$app" || answer=$?
}
objects() { find "$TMP/$1" -name 'csrc__clib__*.o' | sort; }
entries() { find "$OBJECTS" -type f ! -name .swept 2>/dev/null | wc -l | tr -d ' '; }
forget() { rm -rf "$TMP/$1/out"; }

project one one
project two two
project "deep down/three" three
other=
if command -v gcc >/dev/null 2>&1 && command -v g++ >/dev/null 2>&1 && ! gcc --version | grep -qi clang; then other="--cc gcc --cxx g++"; fi

# 1. The second project compiles none of it, nor does one in a folder of another depth with a space in its name, debug and release;
#    and what each took is what it compiles by itself.
for how in "" --release ${other:+"$other" "$other --release"}; do
    forget one; forget two; forget "deep down/three"
    build one $how
    [ -z "$took" ] && [ "$answer" = 42 ] || bad "the first project${how:+ ($how)}: took '$took', answered $answer"
    for p in two "deep down/three"; do
        build "$p" $how
        if [ "$took" = "add.c.o more.cpp.o " ] && [ "$answer" = 42 ]; then ok "$p takes the package's objects${how:+ ($how)}"
        else bad "$p${how:+ ($how)} took '$took' and answered $answer"; sed 's/^/    /' "$TMP/build.log" >&2; fi
        objects "$p" > "$TMP/list"
        rm -rf "$TMP/had"; mkdir "$TMP/had"
        while read -r o; do cp "$o" "$TMP/had/"; done < "$TMP/list"
        mv "$OBJECTS" "$TMP/aside"; forget "$p"
        build "$p" $how
        [ -z "$took" ] || bad "$p took '$took' from an empty cache"
        while read -r o; do cmp -s "$o" "$TMP/had/$(basename "$o")" || bad "$p${how:+ ($how)}: $(basename "$o") taken is not the one compiled there"; done < "$TMP/list"
        rm -rf "$OBJECTS"; mv "$TMP/aside" "$OBJECTS"
    done
done
[ "$fail" = 1 ] || ok "an object that was taken is the one the project compiles"

# 2. A project's own cache comes first, and one object taken is one more in it: nothing is taken twice.
printf '// a comment\n' >> "$TMP/two/src/main.kama"
forget two; build two
printf 'import { clib::total };\nfn uint8 main() { return cast<uint8>(total(a: 20) - 1); }\n' > "$TMP/two/src/main.kama"
build two
if [ -z "$took" ] && [ "$answer" = 41 ]; then ok "what was taken is in the project's own cache"
else bad "the next build took '$took' and answered $answer"; fi
#    The program a project builds beside it has a cache of its own, and takes them too.
APP=beside; build two; APP=
if [ "$took" = "add.c.o more.cpp.o " ] && [ "$answer" = 41 ]; then ok "a second program of one project takes them"
else bad "a second program took '$took' and answered $answer"; fi

# 3. Misses. Another flag:
manifest two two '"-DOTHER=1"'; forget two; build two
if [ -z "$took" ]; then ok "another flag is another object"; else bad "a build with another flag took '$took'"; fi
manifest two two
#    a header of the system's with another content, and back again, where the first object still holds:
echo '#define EXTRA 5' > "$TMP/sys/extra.h"
forget two; build two
if [ "$took" = "more.cpp.o " ] && [ "$answer" = 51 ]; then ok "a changed header is another object"
else bad "with a changed header the build took '$took' and answered $answer"; fi
echo '#define EXTRA 0' > "$TMP/sys/extra.h"
forget two; build two
if [ "$took" = "add.c.o more.cpp.o " ] && [ "$answer" = 41 ]; then ok "...and the first one holds again when it is back"
else bad "with the header back the build took '$took' and answered $answer"; fi
#    a header that appears where the package's `#include` looks first:
echo '#define EXTRA 7' > "$TMP/store/$(ls "$TMP/store" | grep '^clib-')/inc/extra.h"
forget two; build two
if [ "$took" = "more.cpp.o " ] && [ "$answer" = 55 ]; then ok "a header that appears in an earlier folder is asked for"
else bad "with a header in an earlier folder the build took '$took' and answered $answer"; fi
rm -f "$TMP"/store/clib-*/inc/extra.h

# 4. An entry that was edited, or cut short, is no entry.
harm() { for e in $(cd "$OBJECTS" && find . -type f ! -name .swept); do "$1" "$OBJECTS/$e"; done; }
edit()  { printf 'x' >> "$1"; }
short() { head -c 4000 "$1" > "$TMP/part"; cat "$TMP/part" > "$1"; }
for h in edit short; do
    rm -rf "$OBJECTS"; forget one; build one
    harm $h; forget two; build two
    if [ -z "$took" ] && [ "$answer" = 41 ]; then ok "an entry damaged so is not taken: $h"
    else bad "a damaged entry ($h): took '$took', answered $answer"; fi
done

# 5. An object that names its output stays its project's: the counts a coverage build writes go beside the object it was made as.
rm -rf "$OBJECTS"; forget one; manifest one one '"-ftest-coverage", "-fprofile-arcs"'
( cd "$TMP/one" && "$KAMA" build kama.json -o out/app ) > "$TMP/build.log" 2>&1 || true   # whether it links is the toolchain's
if [ -z "$(objects one)" ]; then bad "the coverage build compiled nothing"
elif [ "$(entries)" = 0 ]; then ok "an object that names its own output is not shared"
else bad "$(entries) objects that name their output were shared"; fi
manifest one one

# 6. `--no-cache` takes nothing and gives nothing.
rm -rf "$OBJECTS"; forget one; build one --no-cache
[ "$(entries)" = 0 ] && [ -z "$took" ] && ok "--no-cache gives and takes nothing" || bad "--no-cache: $(entries) entries, took '$took'"

# 7. A package that is being edited (a path dependency) is its project's.
mkdir -p "$TMP/four/src"
sed "s|{ \"url\": \"[^\"]*\" }|{ \"path\": \"../clib\" }|; s/\"one\"/\"four\"/" "$TMP/one/kama.json" > "$TMP/four/kama.json"
cp "$TMP/one/src/main.kama" "$TMP/four/src/main.kama"
( cd "$TMP/four" && "$KAMA" pkg install kama.json ) > "$TMP/install.log" 2>&1 || { cat "$TMP/install.log" >&2; bad "the project with a path dependency did not install"; }
build four
[ "$(entries)" = 0 ] && [ "$answer" = 42 ] && ok "a path dependency's C is not shared" || bad "a path dependency: $(entries) entries, answered $answer"

# 8. What 5 days did not use goes, whichever kama made it, and it is looked for once a day.
forget one; build one
had=$(entries)
mkdir -p "$OBJECTS/0.0.1/k"; echo old > "$OBJECTS/0.0.1/k/e"
touch -t 202001010000 "$OBJECTS/0.0.1/k/e"
manifest two two '"-DANOTHER=1"'; forget two; build two
[ -e "$OBJECTS/0.0.1/k/e" ] || bad "the folder was looked through twice in a day"
touch -t 202001010000 "$OBJECTS/.swept"
manifest two two '"-DANOTHER=2"'; forget two; build two
if [ -e "$OBJECTS/0.0.1" ]; then bad "an object nobody used since 2020 is still there"
elif [ "$(entries)" -lt "$had" ]; then bad "what was just used went too ($(entries) of $had left)"
else ok "what 5 days did not use is gone, and the rest is there"; fi

[ "$fail" = 0 ] && echo "check-shared-objects: OK"
exit "$fail"
