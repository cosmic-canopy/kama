#!/bin/sh
# check-platform-hooks.sh — a platform package's runtime hooks replace kama's own seams (KR-463 decision C).
#
# A target that names a `platformInclude` folder is built with it on `-I` and `-DKAMA_PLATFORM_HEADER`, and
# kama_runtime.h reads its `kama_platform.h` first. The header defines `KAMA_PLATFORM_<SEAM>` for each seam the platform
# replaces, and the package's own C defines that seam's function. A stub package here adopts the HOST target, so every
# host builds and runs it with its own compiler and no SDK:
#   - `KAMA_PLATFORM_RUN`, in C++ as the GDK's glue must be: the wrapper marks that it started, runs the program, and
#     returns the program's status plus 40, which the process exits with;
#   - `KAMA_PLATFORM_PROGRAM_PATH`, in C: `programPath()` answers the package's string, which says whether the run had
#     started when the program asked;
#   - built without the adopted target, the same program answers its real path and its own status;
#   - a `platformInclude` folder with no kama_platform.h is refused by name, in a package's adopted target.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-platform-hooks: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "check-platform-hooks: FAIL — $1" >&2; [ -f "${2:-}" ] && sed 's/^/    /' "$2" >&2; exit 1; }

mkdir -p "$tmp/plat/src" "$tmp/plat/platform" "$tmp/plat/c" "$tmp/app/src" "$tmp/out"
cat > "$tmp/plat/kama.json" <<'EOF'
{ "name": "plat", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } },
  "csources": ["c/path.c", "c/run.cpp"],
  "select": { "TARGET": {
    "HOST":  { "platformInclude": "platform" },
    "NOHDR": { "platformInclude": "c" }
  } } }
EOF
printf 'export { plat };\nfn int32 plat() { return 1; }\n' > "$tmp/plat/src/plat.kama"
cat > "$tmp/plat/platform/kama_platform.h" <<'EOF'
#define KAMA_PLATFORM_RUN 1
#define KAMA_PLATFORM_PROGRAM_PATH 1
EOF
cat > "$tmp/plat/c/run.cpp" <<'EOF'
extern "C" int plat__started;
int plat__started = 0;
extern "C" int kama_platform_run(int argc, char** argv, int (*program)(int, char**)) {
    plat__started = 1;
    return program(argc, argv) + 40;
}
EOF
cat > "$tmp/plat/c/path.c" <<'EOF'
#include "kama_runtime.h"
#include <string.h>
extern int plat__started;
int kama_program_path(kama_string* out) {
    const char* p = plat__started ? "/plat/started" : "/plat/unstarted";
    *out = kama_string_from_raw((const uint8_t*)p, 0, (int32_t)strlen(p));
    return 1;
}
EOF
cat > "$tmp/app/src/main.kama" <<'EOF'
import { core::env::programPath, core::println };

fn uint8 main() {
    println(s: match (programPath()) { case Some(value: p): give p; case None: "none"; });
    return 3;
}
EOF
app() {   # app <the program's select.TARGET body>
    cat > "$tmp/app/kama.json" <<EOF
{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "plat": { "path": "../plat" } },
  "select": { "TARGET": { $1 } } }
EOF
}
app '"HOST": { "from": "plat" }'
"$KAMA" pkg install "$tmp/app/kama.json" > "$tmp/install.log" 2>&1 || fail "the stub package did not install:" "$tmp/install.log"

# run <label> <exe> — its stdout, CR-free, in $tmp/<label>.out; its status in $st
run() { st=0; "$2" > "$tmp/$1.raw" 2> "$tmp/$1.err" || st=$?; tr -d '\r' < "$tmp/$1.raw" > "$tmp/$1.out"; }

"$KAMA" build "$tmp/app/kama.json" --target HOST -o "$tmp/out/hooked" > "$tmp/hooked.log" 2>&1 \
    || fail "the adopted HOST with the package's hooks did not build:" "$tmp/hooked.log"
run hooked "$tmp/out/hooked"
[ "$(cat "$tmp/hooked.out")" = "/plat/started" ] \
    || fail "programPath() did not answer the package's seam, after its run had started:" "$tmp/hooked.out"
[ "$st" = 43 ] || fail "the process exited $st, where the package's run returns the program's 3 plus 40" "$tmp/hooked.err"

# The same program with no platform: kama's own arms. (Adopting `HOST` makes the package's the default build too, so the
# program stops adopting it.)
app ''
"$KAMA" build "$tmp/app/kama.json" -o "$tmp/out/plain" > "$tmp/plain.log" 2>&1 || fail "the plain build did not build:" "$tmp/plain.log"
run plain "$tmp/out/plain"
case "$(cat "$tmp/plain.out")" in
    */plain|*/plain.exe|*\\plain.exe) ;;
    *) fail "without the hooks, programPath() did not answer the program's own path:" "$tmp/plain.out" ;;
esac
[ "$st" = 3 ] || fail "without the hooks, the process exited $st, not the program's 3" "$tmp/plain.err"

# A folder with no kama_platform.h, named by an adopted target, by name.
app '"NOHDR": { "from": "plat" }'
if "$KAMA" build "$tmp/app/kama.json" --target NOHDR -o "$tmp/out/nohdr" > "$tmp/nohdr.log" 2>&1; then
    fail "a platformInclude folder with no kama_platform.h built:" "$tmp/nohdr.log"
fi
grep -qF "holds no kama_platform.h" "$tmp/nohdr.log" || fail "the missing kama_platform.h was not named:" "$tmp/nohdr.log"

echo "check-platform-hooks: OK (a package's run wraps the program and its status, its programPath answers, kama's own arms without it; a folder with no kama_platform.h refused)"
