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
# A target's `packager` (decision D) is the platform's packaging and run: a kama program in the package, built for the
# host, handed the build's context in one file (E3). The stub's reads that file strictly, records it, copies the `file`
# input it requires into the package, and runs a program, answering its status plus 100:
#   - `kama check` builds and runs no packager;
#   - an app is packaged after the link, `package <context>`, in a debug and a release build: the artifact, the package
#     folder and the assets folder absolute, the app's id, label and version, the program's `packagerInputs`;
#   - kama.local.json's input wins over kama.json's, and declaring one there is refused; an input the packager does not
#     take is refused by `kama check`, listing what it takes;
#   - `kama run` hands the packager `run <context> -- <args>`, the context naming the package, or a plain program with no
#     app, and exits with its status;
#   - a packager that fails ends the build with its status, naming the packager.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-platform-hooks: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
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

# ---- The packager (decision D), on the package's HOST beside its hooks, as a console port has both: a run then answers
# the program's status, plus 40 for the hooks' run, plus 100 for the packager's. It reads what kama hands it from the
# context file (E3) strictly, so a key kama adds or drops fails the read, and copies the `file` input it requires.
mkdir -p "$tmp/plat/packager/src" "$tmp/pkgapp/src" "$tmp/pkgapp/assets" "$tmp/pkgapp/meta"
cat > "$tmp/plat/kama.json" <<'EOF'
{ "name": "plat", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } },
  "csources": ["c/path.c", "c/run.cpp"],
  "select": { "TARGET": {
    "HOST":  { "platformInclude": "platform", "packager": "packager", "packagerInputs": {
      "note":   { "type": "string" },
      "config": { "type": "file", "required": true, "about": "the program's packaging config" } } },
    "NOHDR": { "platformInclude": "c" }
  } } }
EOF
cat > "$tmp/plat/packager/kama.json" <<'EOF'
{ "name": "platpackager", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } } }
EOF
cat > "$tmp/plat/packager/src/main.kama" <<'EOF'
import { core::env::args, core::env::envOr, std::process::Command, std::process::Process, std::process::ExitStatus,
         std::io::IoError, std::fs::readText, std::fs::writeText, std::memory::Owned,
         std::serialization::text::json::JsonValue, std::serialization::text::json::deserializeJsonBuffer };

// A member of the context, as text: "-" when there is no such member, "?" when it is not a string.
fn string member(const ref JsonValue v, string key) {
    return match (v.get(key: key)) {
        case Some(value: m): match (give m) { case String(value: s): give s; case _: "?"; };
        case None: "-";
    };
}
fn JsonValue object(const ref JsonValue v, string key) {
    return match (v.get(key: key)) { case Some(value: m): give m; case None: JsonValue::Null; };
}

fn int64 codeOf(ExitStatus s) { return match (s) { case Exited(code: c): cast<int64>(c); case _: 50; }; }
fn string arg(int32 at) { return match (args().get(at: at)) { case Some(value: v): give v; case None: ""; }; }
fn bool put(string path, string text) {
    return match (writeText(path: path, text: text)) { case Ok(value: n): true; case Err(error: e): false; };
}

fn uint8 main() {
    string verb = arg(at: 0);
    string text = match (readText(path: arg(at: 1))) { case Ok(value: t): give t; case Err(error: e): { return 89; } };
    Result<JsonValue, Owned<Error>> read = deserializeJsonBuffer::<JsonValue>(src: give text, strict: true);
    JsonValue c = match (give read) { case Ok(value: v): give v; case Err(error: e): { return 88; } };
    // The keys the context documents and no other: `app` for an app alone.
    if (c.length() != (c.has(key: "app") ? 8 : 7)) { return 85; }
    JsonValue app = object(v: c, key: "app");
    JsonValue inputs = object(v: c, key: "inputs");
    string pkg = member(v: c, key: "package");
    string artifact = member(v: c, key: "artifact");
    string context = member(v: c, key: "buildType") + " " + member(v: c, key: "target") + " " + member(v: c, key: "triple")
                   + " " + member(v: c, key: "assets") + "\napp " + member(v: app, key: "id") + " "
                   + member(v: app, key: "label") + " " + member(v: app, key: "version") + "\ninputs "
                   + member(v: inputs, key: "note") + " " + member(v: inputs, key: "config") + "\n";
    if (verb == "package") {
        if (envOr(name: "PLAT_PACKAGER_FAIL", dflt: "") == "1") { return 3; }
        if (!put(path: pkg + "/record.txt", text: "package " + artifact + " " + pkg + "\n" + context)) { return 90; }
        if (!put(path: pkg + "/program.txt", text: copy artifact)) { return 91; }
        string config = match (readText(path: member(v: inputs, key: "config"))) { case Ok(value: t): give t; case Err(error: e): { return 87; } };
        if (!put(path: pkg + "/config.txt", text: give config)) { return 86; }
        return 0;
    }
    if (verb != "run" || arg(at: 2) != "--") { return 92; }
    // A package names its program; a plain program is handed over itself.
    string what = pkg == "" ? copy artifact : copy pkg;
    string program = copy artifact;
    if (pkg != "") {
        program = match (readText(path: pkg + "/program.txt")) { case Ok(value: t): give t; case Err(error: e): ""; };
    }
    Command cmd = Command.make(program: give program);
    string rest = "";
    for (int32 k = 3; k < args().count(); k++) {
        string a = arg(at: k);
        rest = rest + " " + a;
        cmd.arg(a: give a);
    }
    if (!put(path: envOr(name: "PLAT_PACKAGER_LOG", dflt: "packager.log"), text: "run " + what + " --" + rest + "\n" + context)) {
        return 93;
    }
    Result<Process, IoError> sr = cmd.start();
    Process p = match (give sr) { case Ok(value: pr): { := give pr; } case Err(error: e): { return 94; } };
    Result<ExitStatus, IoError> wr = p.wait();
    return match (wr) { case Ok(value: s): cast<uint8>(codeOf(s: s) + 100); case Err(error: e): 95; };
}
EOF
cat > "$tmp/pkgapp/src/main.kama" <<'EOF'
import { core::env::args, core::println };

fn uint8 main() {
    foreach (string a in args()) { println(s: give a); }
    return 3;
}
EOF
echo here > "$tmp/pkgapp/assets/a.txt"
echo cfg > "$tmp/pkgapp/meta/pack.cfg"
pkgapp() {   # pkgapp <kind> [the adopting entry's packagerInputs]
    inputs=${2:-'"config": "meta/pack.cfg"'}
    id=; [ "$1" = app ] && id='"app": { "id": "com.example.pkgapp" },'
    cat > "$tmp/pkgapp/kama.json" <<EOF
{ "name": "pkgapp", "version": "0.1.0", "kind": "$1", "entry": "src/main.kama", "source": "src", "assets": "assets", $id
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "plat": { "path": "../plat" } },
  "select": { "TARGET": { "HOST": { "from": "plat", "packagerInputs": { $inputs } } } } }
EOF
}
pkgapp app
"$KAMA" pkg install "$tmp/pkgapp/kama.json" > "$tmp/install2.log" 2>&1 || fail "the stub package did not install:" "$tmp/install2.log"
export PLAT_PACKAGER_LOG="$tmp/packager.log"

# `kama check` builds no packager and runs none.
"$KAMA" check "$tmp/pkgapp/kama.json" --target HOST > "$tmp/scheck.log" 2>&1 || fail "kama check of the packager's target failed:" "$tmp/scheck.log"
[ ! -e "$tmp/pkgapp/out" ] && [ ! -e "$tmp/packager.log" ] || fail "kama check built or ran the packager"

# An app is packaged by the packager after the link, in a folder kama makes, with the build's context and assets.
# line <n> <file> — the file's n-th line, CR-free
line() { sed -n "${1}p" "$2" | tr -d '\r'; }
absolute() { case "$1" in /*|?:/*) return 0 ;; *) return 1 ;; esac; }
for type in debug release; do
    flag=; [ "$type" = release ] && flag=--release
    "$KAMA" build "$tmp/pkgapp/kama.json" --target HOST $flag -o "$tmp/sout/pkgapp" > "$tmp/sbuild.log" 2>&1 \
        || fail "the app on a target with a packager did not build ($type):" "$tmp/sbuild.log"
    rec="$tmp/sout/pkgapp.package/record.txt"
    [ -f "$rec" ] || fail "the packager did not package the $type app into pkgapp.package:" "$tmp/sbuild.log"
    [ -f "$tmp/sout/.kama-packager/context.json" ] || fail "kama wrote no context file beside the packager"
    set -- $(line 1 "$rec")
    [ "$1" = package ] && absolute "$2" && absolute "$3" || fail "the context's artifact and package are not absolute:" "$rec"
    case "$2 $3" in *pkgapp*" "*pkgapp.package) ;; *) fail "the context does not name the artifact and its package:" "$rec" ;; esac
    set -- $(line 2 "$rec")
    [ "$1" = "$type" ] && [ "$2" = HOST ] && [ -n "$3" ] || fail "the context is not the $type build of HOST:" "$rec"
    case "$4" in */assets) ;; *) fail "the context does not name the assets folder:" "$rec" ;; esac
    [ "$(line 3 "$rec")" = "app com.example.pkgapp pkgapp 0.1.0" ] || fail "the context's app is not the program's id, name and version:" "$rec"
    set -- $(line 4 "$rec")
    [ "$2" = - ] && absolute "$3" || fail "the context's inputs are not the unset note and an absolute config:" "$rec"
    case "$3" in */meta/pack.cfg) ;; *) fail "the config input is not the program's meta/pack.cfg:" "$rec" ;; esac
    [ "$(tr -d '\r' < "$tmp/sout/pkgapp.package/config.txt")" = cfg ] || fail "the packager did not copy the config input"
    [ "$(tr -d '\r' < "$tmp/sout/assets/a.txt")" = here ] || fail "the app's asset is not in the folder the context names"
    grep -qF "pkgapp.package" "$tmp/sbuild.log" || fail "the build did not name the package as what it built:" "$tmp/sbuild.log"
    # A packager is a package's code running on this machine: the first build into an output folder names it and its
    # package (the debug build here), and a later one, the packager already built there, stays quiet.
    if [ "$type" = debug ]; then
        grep -qF "built plat's packager for the target \`HOST\`" "$tmp/sbuild.log" \
            || fail "the first build of the packager did not name it and its package:" "$tmp/sbuild.log"
    elif grep -qF "s packager for the target" "$tmp/sbuild.log"; then
        fail "a build with the packager already built named it again:" "$tmp/sbuild.log"
    fi
done

# A machine's own value goes in kama.local.json and wins per input; it declares none. The package is named for the
# artifact `-o` names, not the project (through 0.9.1102 this build packaged into `pkgapp.package`).
echo '{ "select": { "TARGET": { "HOST": { "packagerInputs": { "note": "mine" } } } } }' > "$tmp/pkgapp/kama.local.json"
"$KAMA" build "$tmp/pkgapp/kama.json" --target HOST -o "$tmp/lout/renamed" > "$tmp/lbuild.log" 2>&1 \
    || fail "the app with kama.local.json's packager input did not build:" "$tmp/lbuild.log"
[ -f "$tmp/lout/renamed.package/record.txt" ] && [ ! -e "$tmp/lout/pkgapp.package" ] \
    || fail "the package was not named for the artifact -o names (renamed.package):" "$tmp/lbuild.log"
set -- $(line 4 "$tmp/lout/renamed.package/record.txt")
[ "$2" = mine ] && case "$3" in */meta/pack.cfg) true ;; *) false ;; esac \
    || fail "kama.local.json's note did not win beside kama.json's config:" "$tmp/lout/renamed.package/record.txt"
echo '{ "select": { "TARGET": { "HOST": { "packagerInputs": { "note": { "type": "string" } } } } } }' > "$tmp/pkgapp/kama.local.json"
if "$KAMA" check "$tmp/pkgapp/kama.json" --target HOST > "$tmp/ldecl.log" 2>&1; then fail "kama.local.json declared a packager input:" "$tmp/ldecl.log"; fi
grep -qF "kama.local.json sets a target's packager inputs" "$tmp/ldecl.log" || fail "a declaration in kama.local.json was not refused by name:" "$tmp/ldecl.log"
rm -f "$tmp/pkgapp/kama.local.json"

# `kama check` refuses an input the packager does not take, listing what it takes, as a build and the editor do.
pkgapp app '"config": "meta/pack.cfg", "nite": "x"'
if "$KAMA" check "$tmp/pkgapp/kama.json" --target HOST > "$tmp/unknown.log" 2>&1; then fail "kama check took an input the packager does not take:" "$tmp/unknown.log"; fi
grep -qF "which \`plat\`'s packager does not take — it takes \`config\` (file, required): the program's packaging config; \`note\` (string)" "$tmp/unknown.log" \
    || fail "the unknown input's refusal did not list what the packager takes:" "$tmp/unknown.log"

# `kama run` hands the packager the package it made, with the program's arguments, and exits with its status.
pkgapp app
st=0; "$KAMA" run "$tmp/pkgapp/kama.json" --target HOST -- seven > "$tmp/srun.out" 2> "$tmp/srun.err" || st=$?
[ "$st" = 143 ] || fail "kama run exited $st, where the packager answers the program's 3 plus 40 plus 100:" "$tmp/srun.err"
grep -qx "seven" "$tmp/srun.out" || [ "$(tr -d '\r' < "$tmp/srun.out")" = seven ] \
    || fail "the program did not print the argument kama run was given:" "$tmp/srun.out"
case "$(line 1 "$tmp/packager.log")" in
    "run "*pkgapp.package" -- seven") ;;
    *) fail "kama run did not hand the packager \`run <context> -- <args>\` naming the package:" "$tmp/packager.log" ;;
esac

# A plain program is not packaged, and `kama run` hands the packager the program itself, with no app in the context.
pkgapp executable
rm -f "$tmp/packager.log"
"$KAMA" build "$tmp/pkgapp/kama.json" --target HOST -o "$tmp/pout/pkgapp" > "$tmp/pbuild.log" 2>&1 \
    || fail "the program on a target with a packager did not build:" "$tmp/pbuild.log"
[ ! -e "$tmp/pout/pkgapp.package" ] && [ ! -e "$tmp/packager.log" ] || fail "a plain program was packaged"
st=0; "$KAMA" run "$tmp/pkgapp/kama.json" --target HOST -- eight > "$tmp/prun.out" 2> "$tmp/prun.err" || st=$?
[ "$st" = 143 ] || fail "kama run of a plain program exited $st, not the packager's 143:" "$tmp/prun.err"
case "$(line 1 "$tmp/packager.log")" in
    "run "*pkgapp*" -- eight") case "$(line 1 "$tmp/packager.log")" in *.package*) fail "a plain program's run was handed a package:" "$tmp/packager.log" ;; esac ;;
    *) fail "kama run did not hand the packager \`run <context> -- <args>\` naming the program:" "$tmp/packager.log" ;;
esac
[ "$(line 3 "$tmp/packager.log")" = "app - - -" ] || fail "a plain program's context carries an app:" "$tmp/packager.log"

# A packager that fails ends the build with its status, naming the packager.
pkgapp app
st=0; PLAT_PACKAGER_FAIL=1 "$KAMA" build "$tmp/pkgapp/kama.json" --target HOST -o "$tmp/fout/pkgapp" > "$tmp/fbuild.log" 2>&1 || st=$?
[ "$st" = 3 ] || fail "a packager failing with 3 ended the build with $st:" "$tmp/fbuild.log"
grep -qF "failed (exit 3) packaging" "$tmp/fbuild.log" || fail "the failing packager was not named:" "$tmp/fbuild.log"

# The output named relative to the project, as a user types it, so the packager kama runs is a relative path. kama
# hands the host's shell that path as a program: through 0.9.1110 cmd.exe split it at its first `/` and a Windows
# build with `-o out/<name>` failed, "'out' is not recognized as an internal or external command".
(cd "$tmp/pkgapp" && "$KAMA" build kama.json --target HOST -o rout/pkgapp) > "$tmp/rbuild.log" 2>&1 \
    || fail "an app built with a relative -o was not packaged:" "$tmp/rbuild.log"
[ -s "$tmp/pkgapp/rout/pkgapp.package/record.txt" ] || fail "an app built with a relative -o has no package:" "$tmp/rbuild.log"

echo "check-platform-hooks: OK (a package's run wraps the program and its status, its programPath answers, kama's own arms without it; a folder with no kama_platform.h refused; a packager packages an app from its context file and runs it or a program, never on check, its failure the build's; its inputs set in kama.json, kama.local.json's winning, an unknown one refused listing what it takes)"
