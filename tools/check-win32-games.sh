#!/bin/sh
# check-win32-games.sh — kama's runtime builds for the console's Win32, and answers there as documented (KR-463).
#
# The Xbox is the Win32 family on the MSVC ABI (`x86_64-xbox-msvc`, which derives `WIN32` and not `OS_WINDOWS`). Its
# programs compile against the SDK's Games partition: Microsoft's console toolchain defines
# `WINAPI_FAMILY=WINAPI_FAMILY_GAMES`, and that partition is public, in the Windows SDK. It declares no access lists, SIDs
# or tokens, no symbolic links, no registry and no job objects. Measured 2026-12-08 against SDK 10.0.26100, 30 functions
# kama's runtime called were in none of it, so every console build failed to compile `kama_os.h`. Each helper that needs
# one is now desktop's (`KAMA__WIN_DESKTOP`): the call answers ENOSYS (`IoErrorKind::Unsupported`), and a stat reports no owner
# and the nine bits from the read-only attribute, which is what desktop reports for an access list it may not read.
#
# What this holds, on a Windows host where kama finds Visual Studio (elsewhere it says so and skips):
#   1. Every runtime header compiles under the Games partition, fibers, the GUI subsystem and a DLL's exports included.
#      A new Win32 call outside the partition fails here, naming the function.
#   2. A program built for `x86_64-xbox-msvc` under the partition runs. Its import libraries are desktop's, so it runs
#      on this host: files, stat, paths and the temp directory work, and what the console lacks answers Unsupported.
#      It runs inside its platform package's run hook (C++, on the MSVC ABI).
#   3. The platform package's step packages the app, handed the console's triple, and `kama run` runs it through the
#      package: the hooks and the step of a console port, proven on the console's own triple and ABI.
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-win32-games: $KAMA not built" >&2; exit 1; fi
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) echo "check-win32-games: skipped (the Games partition is the Windows SDK's)"; exit 0 ;; esac

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# Visual Studio's toolset, found as kama finds it (the developer prompt's variable, else vswhere).
tools=${VCToolsInstallDir:-}
if [ -z "$tools" ]; then
    pf=$(printenv 'ProgramFiles(x86)' 2>/dev/null || echo 'C:/Program Files (x86)')
    vswhere="$(cygpath -u "$pf")/Microsoft Visual Studio/Installer/vswhere.exe"
    vs=$("$vswhere" -latest -products '*' -property installationPath 2>/dev/null | tr -d '\r' || true)
    [ -n "$vs" ] && tools=$(ls -d "$(cygpath -u "$vs")"/VC/Tools/MSVC/* 2>/dev/null | sort | tail -1)
fi
if [ -z "$tools" ] || ! command -v clang > /dev/null 2>&1; then
    echo "check-win32-games: skipped (no Visual Studio toolset or no clang on this host)"; exit 0
fi

# 1. Every header, under the partition.
{
    echo '#include "kama_runtime.h"'
    for h in "$ROOT"/include/*.h; do
        b=$(basename "$h")
        case "$b" in kama_runtime.h|kama_android_app.h) ;; *) echo "#include \"$b\"" ;; esac
    done
} > "$tmp/all.c"
if ! clang --target=x86_64-windows-msvc -Xmicrosoft-visualc-tools-root "$(cygpath -w "$tools")" -std=gnu11 -fsyntax-only \
        -ferror-limit=0 -DWINAPI_FAMILY=WINAPI_FAMILY_GAMES -DKAMA_FIBERS=1 -DKAMA_SUBSYSTEM_WINDOWS=1 -DKAMA_OUTPUT_SHARED=1 \
        -I"$ROOT/include" "$tmp/all.c" > "$tmp/hdr.log" 2>&1; then
    echo "check-win32-games: FAIL — the runtime headers do not compile under the SDK's Games partition (the console's Win32):" >&2
    grep 'error:' "$tmp/hdr.log" | sed -n '1,12p' | sed 's/^/    /' >&2
    echo "  A Win32 call outside the partition belongs behind KAMA__WIN_DESKTOP, with a console arm (kama_os.h)." >&2
    exit 1
fi

# 2. A console program, run here. Its target is a platform package's, which it adopts (decision B): this stub names the
#    partition, and desktop's import libraries so the program runs on this host. The stub is a console port's whole
#    shape, so its hooks and its step are proven on the console's own triple and ABI, which check-platform-hooks (on the
#    host's) cannot reach (E, ruled 2026-12-09):
#    - its `platformInclude` replaces the run seam in C++, as the GDK's glue must be (`XGameRuntimeInitialize` around the
#      program), and the wrapper adds 40 to the program's status;
#    - its `step` is a kama program built for the host: `package` records the program in the folder kama hands it, and
#      `run` starts the packaged program and adds 100. The game is a kind `app`, which is what a step packages.
mkdir -p "$tmp/p/src" "$tmp/plat/src" "$tmp/plat/platform" "$tmp/plat/c" "$tmp/plat/step/src"
cat > "$tmp/plat/kama.json" <<'EOF'
{ "name": "plat", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } },
  "csources": ["c/run.cpp"],
  "select": { "TARGET": { "XBOX": { "triple": "x86_64-xbox-msvc", "cflags": ["-DWINAPI_FAMILY=WINAPI_FAMILY_GAMES"],
                                    "link": ["ws2_32", "iphlpapi", "bcrypt", "shell32", "advapi32"],
                                    "platformInclude": "platform", "step": "step" } } } }
EOF
printf 'export { plat };\nfn int32 plat() { return 1; }\n' > "$tmp/plat/src/plat.kama"
printf '#define KAMA_PLATFORM_RUN 1\n' > "$tmp/plat/platform/kama_platform.h"
cat > "$tmp/plat/c/run.cpp" <<'EOF'
extern "C" int kama_platform_run(int argc, char** argv, int (*program)(int, char**)) {
    return program(argc, argv) + 40;
}
EOF
cat > "$tmp/plat/step/kama.json" <<'EOF'
{ "name": "platstep", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } } }
EOF
cat > "$tmp/plat/step/src/main.kama" <<'EOF'
import { core::env::args, core::env::envOr, std::process::Command, std::process::Process, std::process::ExitStatus,
         std::io::IoError, std::fs::readText, std::fs::writeText };

fn int64 codeOf(ExitStatus s) { return match (s) { case Exited(code: c): cast<int64>(c); case _: 50; }; }
fn string arg(int32 at) { return match (args().get(at: at)) { case Some(value: v): give v; case None: ""; }; }

fn uint8 main() {
    string verb = arg(at: 0);
    string what = arg(at: 1);
    if (verb == "package") {
        string out = arg(at: 2);
        match (writeText(path: out + "/triple.txt", text: envOr(name: "KAMA_TRIPLE", dflt: "-"))) { case Ok(value: n): { } case Err(error: e): { return 90; } };
        match (writeText(path: out + "/program.txt", text: what)) { case Ok(value: n): { } case Err(error: e): { return 91; } };
        return 0;
    }
    if (verb != "run" || arg(at: 2) != "--") { return 92; }
    string program = match (readText(path: what + "/program.txt")) { case Ok(value: t): give t; case Err(error: e): { return 93; } };
    Command c = Command.make(program: give program);
    Result<Process, IoError> sr = c.start();
    Process p = match (give sr) { case Ok(value: pr): { := give pr; } case Err(error: e): { return 95; } };
    Result<ExitStatus, IoError> wr = p.wait();
    return match (wr) { case Ok(value: s): cast<uint8>(codeOf(s: s) + 100); case Err(error: e): 96; };
}
EOF
cat > "$tmp/p/kama.json" <<'EOF'
{ "name": "games", "version": "0.1.0", "kind": "app", "entry": "src/main.kama", "source": "src",
  "app": { "id": "com.example.games" },
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "plat": { "path": "../plat" } },
  "select": { "TARGET": { "XBOX": { "from": "plat" } } } }
EOF
cat > "$tmp/p/src/main.kama" <<'EOF'
// Each check returns its own status, so a failure names itself.
import {
    std::fs::Metadata, std::fs::Permissions, std::fs::stat, std::fs::writeText, std::fs::readText, std::fs::remove,
    std::fs::setPermissions, std::fs::symlink, std::io::IoError, std::io::IoErrorKind, std::process::currentUser,
    std::process::temporaryDirectory, std::path::join, std::path::separator,
};

fn bool unsupported(const ref IoError e) { return match (e.kind()) { case Unsupported: true; case _: false; }; }

unsafe fn uint8 run() {
    string dir = match (temporaryDirectory()) { case Ok(value: d): give d; case Err(error: e): { return 1ui8; } };
    string p = join(path: ref dir, with: "kama-win32-games.txt");
    string l = join(path: ref dir, with: "kama-win32-games.lnk");
    match (writeText(path: p, text: "console")) { case Ok(value: n): {} case Err(error: e): { return 2ui8; } };
    string back = match (readText(path: p)) { case Ok(value: t): give t; case Err(error: e): { return 3ui8; } };
    if (back != "console") { return 4ui8; }
    Metadata m = match (stat(path: p)) { case Ok(value: md): md; case Err(error: e): { return 5ui8; } };
    if (m.size != 7) { return 6ui8; }
    match (m.owner) { case Some(value: u): { return 7ui8; } case None: {} };     // no descriptor to read on the console
    if (m.permissions.mode() != 0o666ui32) { return 8ui8; }                      // from the read-only attribute
    Permissions ro = match (Permissions.fromMode(mode: 0o444ui32)) { case Ok(value: x): x; case Err(error: e): { return 9ui8; } };
    match (setPermissions(path: p, permissions: ro)) { case Ok(value: u): { return 10ui8; } case Err(error: e): { if (!unsupported(e: e)) { return 11ui8; } } };
    match (symlink(original: p, link: l)) { case Ok(value: u): { return 12ui8; } case Err(error: e): { if (!unsupported(e: e)) { return 13ui8; } } };
    match (currentUser()) { case Ok(value: u): { return 14ui8; } case Err(error: e): { if (!unsupported(e: e)) { return 15ui8; } } };
    if (separator() != "\\") { return 16ui8; }
    _ = remove(path: p);
    return 0ui8;
}

fn uint8 main() { return run(); }
EOF
if ! "$KAMA" pkg install "$tmp/p/kama.json" > "$tmp/install.log" 2>&1; then
    echo "check-win32-games: FAIL — the stub platform package did not install:" >&2; sed 's/^/    /' "$tmp/install.log" >&2; exit 1
fi
if ! "$KAMA" build --target XBOX "$tmp/p/kama.json" -o "$tmp/p/games.exe" > "$tmp/build.log" 2>&1; then
    if grep -q "no Visual Studio" "$tmp/build.log"; then echo "check-win32-games: skipped (kama found no Visual Studio)"; exit 0; fi
    echo "check-win32-games: FAIL — a program for x86_64-xbox-msvc did not build under the Games partition:" >&2
    sed -n '1,12p' "$tmp/build.log" | sed 's/^/    /' >&2; exit 1
fi
rc=0; "$tmp/p/games.exe" > "$tmp/run.log" 2>&1 || rc=$?
if [ "$rc" -ne 40 ]; then
    if [ "$rc" -gt 40 ] && [ "$rc" -lt 60 ]; then
        echo "check-win32-games: FAIL — the console program's check $((rc - 40)) failed (see the numbered returns in this guard)" >&2
    else
        echo "check-win32-games: FAIL — the console program exited $rc, where the package's run hook returns its 0 plus 40" >&2
    fi
    sed -n '1,5p' "$tmp/run.log" | sed 's/^/    /' >&2; exit 1
fi

# 3. The step packaged the app after the link, handed the console's triple, and `kama run` runs it through the package.
rec="$tmp/p/games.package/program.txt"
[ -f "$rec" ] || { echo "check-win32-games: FAIL — the step did not package the app into games.package:" >&2; sed 's/^/    /' "$tmp/build.log" >&2; exit 1; }
[ "$(tr -d '\r' < "$tmp/p/games.package/triple.txt")" = x86_64-xbox-msvc ] \
    || { echo "check-win32-games: FAIL — the step was not handed the console's triple:" >&2; sed 's/^/    /' "$tmp/p/games.package/triple.txt" >&2; exit 1; }
rc=0; "$KAMA" run --target XBOX "$tmp/p/kama.json" > "$tmp/krun.log" 2>&1 || rc=$?
if [ "$rc" -ne 140 ]; then
    echo "check-win32-games: FAIL — kama run exited $rc, where the step answers the program's 0 plus 40 plus 100:" >&2
    sed -n '1,12p' "$tmp/krun.log" | sed 's/^/    /' >&2; exit 1
fi
echo "check-win32-games: OK (the runtime's headers under WINAPI_FAMILY_GAMES; an x86_64-xbox-msvc program ran its 16 checks inside the platform's run hook, and its step packaged it and ran it)"
