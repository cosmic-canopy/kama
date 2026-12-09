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
# A target's `step` (decision D) is the platform's packaging and run: a kama program in the package, built for the host.
# The stub's records what it is handed (argv, and the build's context in the environment) and runs a program, answering
# its status plus 100:
#   - `kama check` builds and runs no step;
#   - an app is packaged after the link, `package <artifact> <out>`, in a debug and a release build, with the build's
#     assets staged in the folder it is handed;
#   - `kama run` hands the step the package (`run <out> -- <args>`), or a plain program itself, and exits with its status;
#   - a step that fails ends the build with its status, naming the step.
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

# ---- The step (decision D), on the package's HOST beside its hooks, as a console port has both: a run then answers the
# program's status, plus 40 for the hooks' run, plus 100 for the step's.
mkdir -p "$tmp/plat/step/src" "$tmp/stepapp/src" "$tmp/stepapp/assets"
sed 's|"HOST":  { "platformInclude": "platform" }|"HOST":  { "platformInclude": "platform", "step": "step" }|' \
    "$tmp/plat/kama.json" > "$tmp/plat/kama.json.new" && mv "$tmp/plat/kama.json.new" "$tmp/plat/kama.json"
cat > "$tmp/plat/step/kama.json" <<'EOF'
{ "name": "platstep", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } } }
EOF
cat > "$tmp/plat/step/src/main.kama" <<'EOF'
import { core::env::args, core::env::envOr, std::process::Command, std::process::Process, std::process::ExitStatus,
         std::io::IoError, std::fs::readText, std::fs::writeText, std::fs::exists };

fn int64 codeOf(ExitStatus s) { return match (s) { case Exited(code: c): cast<int64>(c); case _: 50; }; }
fn string arg(int32 at) { return match (args().get(at: at)) { case Some(value: v): give v; case None: ""; }; }
fn string context() {
    return envOr(name: "KAMA_BUILD_TYPE", dflt: "-") + " " + envOr(name: "KAMA_TARGET", dflt: "-") + " "
         + envOr(name: "KAMA_TRIPLE", dflt: "-") + " " + envOr(name: "KAMA_STEP_ASSETS", dflt: "-");
}

fn uint8 main() {
    string verb = arg(at: 0);
    string what = arg(at: 1);
    if (verb == "package") {
        if (envOr(name: "PLAT_STEP_FAIL", dflt: "") == "1") { return 3; }
        string out = arg(at: 2);
        match (writeText(path: out + "/record.txt", text: "package " + what + " " + out + "\n" + context() + "\n")) {
            case Ok(value: n): { } case Err(error: e): { return 90; } };
        match (writeText(path: out + "/program.txt", text: what)) { case Ok(value: n): { } case Err(error: e): { return 91; } };
        return 0;
    }
    if (verb != "run" || arg(at: 2) != "--") { return 92; }
    // A package names its program; a plain program is handed over itself.
    string program = copy what;
    if (exists(path: what + "/program.txt")) {
        program = match (readText(path: what + "/program.txt")) { case Ok(value: t): give t; case Err(error: e): ""; };
    }
    Command c = Command.make(program: give program);
    string rest = "";
    for (int32 k = 3; k < args().count(); k++) {
        string a = arg(at: k);
        rest = rest + " " + a;
        c.arg(a: give a);
    }
    match (writeText(path: envOr(name: "PLAT_STEP_LOG", dflt: "step.log"), text: "run " + what + " --" + rest + "\n"
                     + context() + "\n")) { case Ok(value: n): { } case Err(error: e): { return 93; } };
    Result<Process, IoError> sr = c.start();
    Process p = match (give sr) { case Ok(value: pr): { := give pr; } case Err(error: e): { return 94; } };
    Result<ExitStatus, IoError> wr = p.wait();
    return match (wr) { case Ok(value: s): cast<uint8>(codeOf(s: s) + 100); case Err(error: e): 95; };
}
EOF
cat > "$tmp/stepapp/src/main.kama" <<'EOF'
import { core::env::args, core::println };

fn uint8 main() {
    foreach (string a in args()) { println(s: give a); }
    return 3;
}
EOF
echo here > "$tmp/stepapp/assets/a.txt"
stepapp() {   # stepapp <kind>
    id=; [ "$1" = app ] && id='"app": { "id": "com.example.stepapp" },'
    cat > "$tmp/stepapp/kama.json" <<EOF
{ "name": "stepapp", "version": "0.1.0", "kind": "$1", "entry": "src/main.kama", "source": "src", "assets": "assets", $id
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "plat": { "path": "../plat" } },
  "select": { "TARGET": { "HOST": { "from": "plat" } } } }
EOF
}
stepapp app
"$KAMA" pkg install "$tmp/stepapp/kama.json" > "$tmp/install2.log" 2>&1 || fail "the stub package did not install:" "$tmp/install2.log"
export PLAT_STEP_LOG="$tmp/step.log"

# `kama check` builds no step and runs none.
"$KAMA" check "$tmp/stepapp/kama.json" --target HOST > "$tmp/scheck.log" 2>&1 || fail "kama check of the step's target failed:" "$tmp/scheck.log"
[ ! -e "$tmp/stepapp/out" ] && [ ! -e "$tmp/step.log" ] || fail "kama check built or ran the step"

# An app is packaged by the step after the link, in a folder kama hands it, with the build's context and assets.
# line <n> <file> — the file's n-th line, CR-free
line() { sed -n "${1}p" "$2" | tr -d '\r'; }
for type in debug release; do
    flag=; [ "$type" = release ] && flag=--release
    "$KAMA" build "$tmp/stepapp/kama.json" --target HOST $flag -o "$tmp/sout/stepapp" > "$tmp/sbuild.log" 2>&1 \
        || fail "the app on a target with a step did not build ($type):" "$tmp/sbuild.log"
    rec="$tmp/sout/stepapp.package/record.txt"
    [ -f "$rec" ] || fail "the step did not package the $type app into stepapp.package:" "$tmp/sbuild.log"
    case "$(line 1 "$rec")" in
        "package "*stepapp*" "*stepapp.package) ;;
        *) fail "the step was not handed \`package <artifact> <out>\`:" "$rec" ;;
    esac
    set -- $(line 2 "$rec")
    [ "$1" = "$type" ] && [ "$2" = HOST ] && [ "$3" != - ] || fail "the step's context is not the $type build of HOST:" "$rec"
    case "$4" in */assets) ;; *) fail "the step was not handed the assets folder:" "$rec" ;; esac
    [ "$(tr -d '\r' < "$tmp/sout/assets/a.txt")" = here ] || fail "the app's asset is not in the folder the step is handed"
    grep -qF "stepapp.package" "$tmp/sbuild.log" || fail "the build did not name the package as what it built:" "$tmp/sbuild.log"
    # A step is a package's code running on this machine: the first build into an output folder names it and its
    # package (the debug build here), and a later one, the step already built there, stays quiet.
    if [ "$type" = debug ]; then
        grep -qF "built plat's step for the target \`HOST\`" "$tmp/sbuild.log" \
            || fail "the first build of the step did not name it and its package:" "$tmp/sbuild.log"
    elif grep -qF "s step for the target" "$tmp/sbuild.log"; then
        fail "a build with the step already built named it again:" "$tmp/sbuild.log"
    fi
done

# `kama run` hands the step the package it made, with the program's arguments, and exits with the step's status.
st=0; "$KAMA" run "$tmp/stepapp/kama.json" --target HOST -- seven > "$tmp/srun.out" 2> "$tmp/srun.err" || st=$?
[ "$st" = 143 ] || fail "kama run exited $st, where the step answers the program's 3 plus 40 plus 100:" "$tmp/srun.err"
grep -qx "seven" "$tmp/srun.out" || [ "$(tr -d '\r' < "$tmp/srun.out")" = seven ] \
    || fail "the program did not print the argument kama run was given:" "$tmp/srun.out"
case "$(line 1 "$tmp/step.log")" in
    "run "*stepapp.package" -- seven") ;;
    *) fail "kama run did not hand the step \`run <package> -- <args>\`:" "$tmp/step.log" ;;
esac

# A plain program is not packaged, and `kama run` hands the step the program itself.
stepapp executable
rm -f "$tmp/step.log"
"$KAMA" build "$tmp/stepapp/kama.json" --target HOST -o "$tmp/pout/stepapp" > "$tmp/pbuild.log" 2>&1 \
    || fail "the program on a target with a step did not build:" "$tmp/pbuild.log"
[ ! -e "$tmp/pout/stepapp.package" ] && [ ! -e "$tmp/step.log" ] || fail "a plain program was packaged"
st=0; "$KAMA" run "$tmp/stepapp/kama.json" --target HOST -- eight > "$tmp/prun.out" 2> "$tmp/prun.err" || st=$?
[ "$st" = 143 ] || fail "kama run of a plain program exited $st, not the step's 143:" "$tmp/prun.err"
case "$(line 1 "$tmp/step.log")" in
    "run "*stepapp*" -- eight") case "$(line 1 "$tmp/step.log")" in *.package*) fail "a plain program's run was handed a package:" "$tmp/step.log" ;; esac ;;
    *) fail "kama run did not hand the step \`run <program> -- <args>\`:" "$tmp/step.log" ;;
esac

# A step that fails ends the build with its status, naming the step.
stepapp app
st=0; PLAT_STEP_FAIL=1 "$KAMA" build "$tmp/stepapp/kama.json" --target HOST -o "$tmp/fout/stepapp" > "$tmp/fbuild.log" 2>&1 || st=$?
[ "$st" = 3 ] || fail "a step failing with 3 ended the build with $st:" "$tmp/fbuild.log"
grep -qF "failed (exit 3) packaging" "$tmp/fbuild.log" || fail "the failing step was not named:" "$tmp/fbuild.log"

echo "check-platform-hooks: OK (a package's run wraps the program and its status, its programPath answers, kama's own arms without it; a folder with no kama_platform.h refused; a step packages an app and runs it or a program, never on check, its failure the build's)"
