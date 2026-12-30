#!/bin/sh
# check-target.sh — build-configuration guard for the TARGET axis: the toolchain flags a build hands to
# the C compiler must come from the SELECTED TARGET, never from the machine the kama binary was built on.
#
# Until the build-configuration campaign, these were `#ifdef __APPLE__` / `#ifdef _WIN32` evaluated when
# the COMPILER itself was compiled. That is correct only while host == target, and it was the one hard
# blocker to cross-compilation — most sharply with `-lws2_32`, which a Windows build produced on Linux
# silently omitted, so every std::net program would fail to link.
#
# We prove the keying without needing a cross toolchain installed: `--cc "echo …"` substitutes the C
# compiler for `echo`, so the fully-assembled command line is printed instead of run.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
FIXTURE="$ROOT/tests/arith.kama"

if [ ! -x "$KAMA" ]; then echo "check-target: $KAMA not built" >&2; exit 1; fi
if [ ! -f "$FIXTURE" ]; then echo "check-target: missing $FIXTURE" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

# ⚠️ A "cross" triple has to be derived from THIS host, never hardcoded. Two assertions below used to
# hardcode `x86_64-linux-gnu` and `x86_64-windows-gnu`, and each of those IS the host triple on one of the
# CI runners (hostTarget() in kama.driver.cpp spells the Windows/MSYS2 host `x86_64-windows-gnu`). kama then
# correctly omits `-target` for a same-host build — and the assertion failed for being wrong, not for the
# compiler being wrong.
#
# ⚠️⚠️ …and the arch has to come from KAMA, not from `uname -m`, which answers a different question.
# This used to flip uname's answer, on the reasoning that a differing arch is foreign on any host. It is
# not: on an ARM64 Windows box running the x86_64 msys2 environment, `bash` is itself an emulated x86_64
# binary reporting on ITSELF, so `uname -m` says x86_64 while an ARM64-built kama.exe targets aarch64.
# Flipping then nominated aarch64 — the host — as the "cross" target, kama rightly omitted `-target`, and
# §8 failed for being wrong. (See docs/platforms/windows.md § "Two msys2 environments".)
#
# So probe instead of infer: kama adds `-target` exactly when the arch differs from its own, so the arch
# it stays SILENT about is the host's. The first one it names is genuinely foreign, whatever built kama.
CROSS_ARCH=
for _a in aarch64 x86_64 riscv64; do
    if "$KAMA" build --cc "echo zig cc" "$FIXTURE" --target "$_a-windows-gnu" -o "$tmp/archprobe" 2>/dev/null \
       | grep -qF -- "-target $_a-windows-gnu"; then CROSS_ARCH=$_a; break; fi
done
[ -n "$CROSS_ARCH" ] || { echo "check-target: could not find an arch foreign to this kama" >&2; exit 1; }
CROSS_WINDOWS="$CROSS_ARCH-windows-gnu"
# The Linux triple needs its OWN probe. The loop above establishes foreignness against `-windows-gnu`,
# where a DIFFERENT OS makes any arch foreign — including the host's. Reusing that arch for `-linux-gnu`
# then asks whether `aarch64-linux-gnu` is a cross build, which on an aarch64 LINUX host it is not: kama
# correctly passes no -target, and the assertion below read that as a failure. Invisible on x86_64 CI and
# on macOS (both genuinely cross to aarch64-linux-gnu); it fires on an ARM Linux host, which is what this
# repo's own dev container is.
CROSS_LINUX=
for _a in aarch64 x86_64 riscv64; do
    if "$KAMA" build --cc "echo zig cc" "$FIXTURE" --target "$_a-linux-gnu" -o "$tmp/archprobe2" 2>/dev/null \
       | grep -qF -- "-target $_a-linux-gnu"; then CROSS_LINUX="$_a-linux-gnu"; break; fi
done
[ -n "$CROSS_LINUX" ] || { echo "check-target: could not find a linux arch foreign to this kama" >&2; exit 1; }

# The named target used in §6 to prove the cross-toolchain rules has to be genuinely FOREIGN to this
# host. WINDOWS is not foreign when the host is Windows: kama builds it natively and correctly, so the
# "no cross toolchain, therefore refuse" branch was asserting a refusal that must never happen there.
# Every other case in this file stubs the compiler out and only inspects the command line, so the host
# does not enter into them.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) CROSS_OS=LINUX;   CROSS_FILE_MAGIC="ELF" ;;
    *)                    CROSS_OS=WINDOWS; CROSS_FILE_MAGIC="MS Windows" ;;
esac

# The assembled cc command line for a given target, with the compiler stubbed out. The optional second
# argument picks a different input: most assertions here hold for any program, but the pay-for-what-you-use
# link flags (`-lpthread`) only appear when the program actually pulls in the seam that needs them.
ccline() {
    "$KAMA" build --release --cc "echo" "${2:-$FIXTURE}" --target "$1" -o "$tmp/out" 2>/dev/null
}

# Run a stubbed build and echo its stdout, KEEPING stderr for a failure report. A bare `2>/dev/null` here
# turns "the build errored" and "the build succeeded but printed the wrong thing" into the same message,
# which is how the Windows `.dll` failure arrived with no way to tell which it was.
tryline() {   # tryline <label> <args...>
    _lbl=$1; shift
    "$KAMA" "$@" >"$tmp/$_lbl.out" 2>"$tmp/$_lbl.err" || true
    cat "$tmp/$_lbl.out"
}
why() {   # why <label> — print whatever the stubbed build said, for a failing assertion
    if [ -s "$tmp/$1.err" ]; then
        echo "  the build reported:" >&2
        sed 's/^/    /' "$tmp/$1.err" >&2
    fi
    if [ -s "$tmp/$1.out" ]; then
        echo "  its command line was:" >&2
        sed 's/^/    /' "$tmp/$1.out" >&2
    else
        echo "  it produced NO command line at all (so it failed before the link step)." >&2
    fi
}

want() {   # want <target> <substring> <description> [fixture]
    if ! ccline "$1" "${4:-}" | grep -qF -- "$2"; then
        echo "check-target: FAIL — target $1 did not pass '$2' ($3)" >&2
        echo "  command line was:" >&2
        ccline "$1" "${4:-}" | sed 's/^/    /' >&2
        exit 1
    fi
}

reject() {   # reject <target> <substring> <description> [fixture]
    if ccline "$1" "${4:-}" | grep -qF -- "$2"; then
        echo "check-target: FAIL — target $1 passed '$2' but must not ($3)" >&2
        echo "  command line was:" >&2
        ccline "$1" "${4:-}" | sed 's/^/    /' >&2
        exit 1
    fi
}

# 1. WINSOCK — the flagship cross-compilation case. `-lws2_32` must follow the TARGET being Windows,
#    from any host, and must not appear for any other target.
want   WINDOWS -lws2_32 "std::net needs Winsock on Windows"
want   WINDOWS -ladvapi32 "std::fs permissions are an access list on Windows (advapi32)"
reject LINUX   -lws2_32 "POSIX sockets need no extra library"
reject MACOS   -lws2_32 "POSIX sockets need no extra library"

# 2. SECTION GC — ld64 and GNU ld/lld spell dead-code stripping differently, and ld64 treats `-s` as
#    obsolete (it warned on every release link before this was target-keyed).
want   MACOS   -Wl,-dead_strip   "ld64 spells section GC -dead_strip"
reject MACOS   -Wl,--gc-sections "that is the GNU-style spelling"
reject MACOS   " -s "            "ld64 warns that -s is obsolete"
want   LINUX   -Wl,--gc-sections "GNU ld/lld spell section GC --gc-sections"
want   WINDOWS -Wl,--gc-sections "a mingw target links with a GNU-style linker"

#     ...and a section for each function and constant is what it drops by, but not in kama's own C for a mingw target: a
#     release is one object, COFF takes three sections a function, and GNU ld reads a section's number as a signed 16 bits, so
#     past 32,767 of them it refused every reference into a later one, "relocation truncated to fit" (measured `0.9.1399`,
#     46,020 sections). A package's C keeps them, and the MSVC linker counts higher.
want   LINUX   "-ffunction-sections -fdata-sections" "a release is pruned by the section"
reject WINDOWS -ffunction-sections "GNU ld cannot read an object of more than 32,767 sections"
reject WINDOWS -fdata-sections     "GNU ld cannot read an object of more than 32,767 sections"
ccline WINDOWS "$ROOT/tests/csources_basic.d/kama.json" > "$tmp/csrc.line"
grep -F -- "-ffunction-sections -fdata-sections" "$tmp/csrc.line" | grep -qF "/csrc/" \
    || { echo "check-target: FAIL — a package's C lost its sections on WINDOWS:" >&2; sed "s/^/    /" "$tmp/csrc.line" >&2; exit 1; }

# 2b. RUNTIME LINKAGE — a Windows program must not depend on a runtime DLL it cannot ship.
#     Windows' threads, locks and condvars are Win32's own (KR-462 decision 4, 0.9.1052), so a threaded
#     Windows program links no thread library at all. Through 0.9.1051 they were mingw's winpthreads, and a
#     bare `-lpthread` bound libwinpthread-1.dll out of the msys2 tree (mingw-w64 installs libpthread.dll.a
#     beside libpthread.a and the linker prefers the import library): tests/isolate_basic.kama built on
#     Windows exited 0xC0000135 (STATUS_DLL_NOT_FOUND) from a plain PowerShell, on the machine that built it.
#     A `-lpthread` coming back, static or not, is the winpthreads seam coming back.
THREADED="$ROOT/tests/isolate_basic.kama"
if [ ! -f "$THREADED" ]; then echo "check-target: missing $THREADED" >&2; exit 1; fi

want   WINDOWS "-lws2_32"     "the threaded Windows line is assembled (an empty one passes every reject below)" "$THREADED"
reject WINDOWS "-lpthread"    "a Windows program threads on Win32 and links no pthread library" "$THREADED"
reject WINDOWS "-Wl,-Bstatic" "a C-only Windows program has no non-system runtime to make static" "$THREADED"
#     Keyed on the TARGET: Linux links its pthreads (and -static there would statically link glibc), and on
#     macOS pthreads live in libc so there is nothing to choose. This is the half that fails if someone
#     "fixes" it with a host #ifdef.
want   LINUX   " -lpthread " "Linux links pthreads dynamically, as it should" "$THREADED"
reject LINUX   "-Wl,-Bstatic" "static linkage on Linux would swallow glibc" "$THREADED"
reject MACOS   "-Wl,-Bstatic" "macOS pthreads live in libc — nothing to link statically" "$THREADED"
#     Pay-for-what-you-use survives: a program that never touches the isolate seam links no pthread.
reject LINUX   "-lpthread" "a non-threaded program links no pthread"

# 2b-ii. THE C++ RUNTIME, the same rule reached through a C++ `csources` entry. Measured verifying KR-71 on
#     the Windows box: tests/csources_cxx.d built there imported libstdc++-6.dll and libgcc_s_seh-1.dll from
#     the msys2 tree and exited 0xC0000135 from a plain PowerShell, exactly as the pthread case did.
#     `-static-libstdc++` is NOT the fix (mingw's static libstdc++ then needs winpthread, which the C++
#     driver appends dynamically after every user argument): a TRAILING `-Wl,-Bstatic` covers the driver's
#     own tail, and `-static-libgcc` covers libgcc_s_seh-1.dll. Trailing, so a user's --link/--webgpu
#     libraries are already bound and keep their dynamic linkage.
CXXFIXTURE="$ROOT/tests/csources_cxx.d/kama.json"
if [ ! -f "$CXXFIXTURE" ]; then echo "check-target: missing $CXXFIXTURE" >&2; exit 1; fi
# Its own line builder: a C++ build refuses a stubbed `cc` it cannot derive a C++ spelling from, so name both.
cxxline() {
    "$KAMA" build --release --cc "echo" --cxx "echo" "$CXXFIXTURE" --target "$1" -o "$tmp/out" 2>/dev/null
}
cxxwant() {   # cxxwant <target> <substring> <description>
    if ! cxxline "$1" | grep -qF -- "$2"; then
        echo "check-target: FAIL — a C++ build for $1 did not pass '$2' ($3)" >&2
        cxxline "$1" | sed 's/^/    /' >&2; exit 1
    fi
}
cxxreject() {   # cxxreject <target> <substring> <description>
    if cxxline "$1" | grep -qF -- "$2"; then
        echo "check-target: FAIL — a C++ build for $1 passed '$2' but must not ($3)" >&2
        cxxline "$1" | sed 's/^/    /' >&2; exit 1
    fi
}
cxxwant   WINDOWS "-static-libgcc -Wl,-Bstatic"           "a Windows C++ program must not need libstdc++-6.dll or libgcc_s_seh-1.dll to start"
cxxreject LINUX   "-static-libgcc" "libstdc++ is a system component on Linux; static linkage is not the rule there"
cxxreject MACOS   "-static-libgcc" "macOS has no libgcc_s to link and does not support a static libSystem"
# Pay-for-what-you-use: a program with no C++ in it gets no C++ runtime flags.
reject    WINDOWS "-static-libgcc" "a C-only program links no C++ runtime to make static"

# 2c. WASM THREADS ARE A HOSTING MODEL, not a link flag: `-pthread` + PROXY_TO_PTHREAD run `main` on a worker
#     and need a SharedArrayBuffer, so the page must be cross-origin isolated (COOP + COEP headers). That costs
#     the page its cross-origin `no-cors` loads without a CORP header (an image, a script without `crossorigin`;
#     COEP `credentialless` lifts it outside Safari), its cross-origin iframes and `window.opener` to another
#     origin — not a WebSocket, which Fetch never puts through the CORP check. So a browser build
#     is threaded only when the program CREATES a thread (`spawn`/`isolate`/`parallel_for`) — never because it
#     imported `std::concurrent::Atomic`, whose module also carries `Isolate` (that one import
#     made a WebGPU client die four layers away, reading `getContext` on a worker with no `document`).
ATOMIC_ONLY="$ROOT/tests/atomic_signed.kama"
if [ ! -f "$ATOMIC_ONLY" ]; then echo "check-target: missing $ATOMIC_ONLY" >&2; exit 1; fi
want   WASM "-pthread"        "a program that spawns needs emscripten pthreads" "$THREADED"
want   WASM "PROXY_TO_PTHREAD" "…and main on a worker, so it may block on join" "$THREADED"
reject WASM "-pthread"        "importing Atomic creates no thread" "$ATOMIC_ONLY"
reject WASM "PROXY_TO_PTHREAD" "importing Atomic must not move main to a worker" "$ATOMIC_ONLY"

#     The opt-IN to the dynamic runtime, both spellings. `--shared` was already taken (it picks the OUTPUT
#     kind), so this is its own switch — and it has to be a real one, because the target's `ldflags` escape
#     hatch cannot cleanly UNDO a -Bstatic the driver already emitted. On Windows it now decides only the
#     C++ runtime (2b-ii): a threaded C program links no pthread either way.
dynline=$(tryline dynrt build --release --cc "echo" "$THREADED" --target WINDOWS --dynamic-runtime -o "$tmp/dyn")
if ! printf '%s' "$dynline" | grep -qF -- "-lws2_32"; then
    echo "check-target: FAIL — --dynamic-runtime produced no Windows link line to judge" >&2
    why dynrt; exit 1
fi
if printf '%s' "$dynline" | grep -qF -- "-Wl,-Bstatic"; then
    echo "check-target: FAIL — --dynamic-runtime still linked the runtime statically" >&2
    why dynrt; exit 1
fi
if printf '%s' "$dynline" | grep -qF -- "-lpthread"; then
    echo "check-target: FAIL — --dynamic-runtime linked a pthread library into a Windows program, which threads on Win32" >&2
    why dynrt; exit 1
fi

#     The same choice per-project, as a target property in kama.json — it belongs beside cc/sysroot/cflags
#     rather than in a select group, because linkage is a toolchain fact and `@compileFor` has no business
#     branching on it. (A RUNTIME select group would also collide with OUTPUT=STATIC: the flag namespace
#     is flat.) What it decides on Windows is the C++ runtime, so both spellings are judged on the C++
#     fixture, where the default links it statically (2b-ii).
cxxdyn=$("$KAMA" build --release --cc "echo" --cxx "echo" "$CXXFIXTURE" --target WINDOWS --dynamic-runtime -o "$tmp/out" 2>/dev/null || true)
if ! printf '%s' "$cxxdyn" | grep -qF -- "-lws2_32" || printf '%s' "$cxxdyn" | grep -qF -- "-static-libgcc"; then
    echo "check-target: FAIL — --dynamic-runtime did not keep a Windows C++ build's runtime dynamic" >&2
    printf '%s\n' "$cxxdyn" | sed 's/^/    /' >&2
    exit 1
fi
rt="$tmp/rt"; mkdir -p "$rt"
cp -r "$ROOT/tests/csources_cxx.d/src" "$ROOT/tests/csources_cxx.d/csrc" "$rt/"
cat > "$rt/kama.json" <<'JSON'
{ "name": "rtdemo", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "csources": ["csrc/count.c", "csrc/count.cpp"],
  "select": { "TARGET": { "WINDOWS": { "runtime": "dynamic" } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
rtline=$("$KAMA" build --release --cc "echo" --cxx "echo" "$rt/kama.json" --target WINDOWS -o "$rt/app" 2>/dev/null || true)
if ! printf '%s' "$rtline" | grep -qF -- "-lws2_32" || printf '%s' "$rtline" | grep -qF -- "-static-libgcc"; then
    echo "check-target: FAIL — a target's \"runtime\": \"dynamic\" did not reach the link tail" >&2
    printf '%s\n' "$rtline" | sed 's/^/    /' >&2
    exit 1
fi
#     A typo must not read as "not dynamic" and silently hand back the default it was trying to change.
printf '%s\n' '{ "name": "rtdemo", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "csources": ["csrc/count.c", "csrc/count.cpp"],
  "modules": { ".": { "visibility": "internal" } },
  "select": { "TARGET": { "WINDOWS": { "runtime": "shared" } } } }' > "$rt/kama.json"
if "$KAMA" build --release --cc "echo" --cxx "echo" "$rt/kama.json" --target WINDOWS -o "$rt/app" >/dev/null 2>"$rt/err"; then
    echo "check-target: FAIL — an unknown \"runtime\" value was accepted" >&2
    exit 1
fi
if ! grep -qF 'must be "static" or "dynamic"' "$rt/err"; then
    echo "check-target: FAIL — a bad \"runtime\" value failed, but not with the value diagnostic:" >&2
    sed 's/^/  /' "$rt/err" >&2
    exit 1
fi

# 2b. PE SUBSYSTEM — the same three-part shape as runtime linkage above (CLI flag, manifest key, validated
#     value), because it is the same kind of question: a permanent property of the artifact, chosen per
#     target. Console is the default and must stay byte-for-byte what it always was.
if ccline WINDOWS | grep -qF -- "--subsystem"; then
    echo "check-target: FAIL — a default Windows build asked for a subsystem; console must stay the default" >&2
    exit 1
fi
#     Opting in emits TWO flags into DIFFERENT phases: the linker gets --subsystem, and the C compiler gets
#     a -D so kama_args_init() reattaches the parent console. Assert both — a -D that silently landed in the
#     link tail instead of the compile flags would be lost by every per-TU `-c` job, and the symptom (a GUI
#     program that prints nothing) looks exactly like the feature never shipped.
guiline=$(tryline gui build --release --cc "echo" "$FIXTURE" --target WINDOWS --subsystem windows -o "$tmp/gui")
for flag in "-Wl,--subsystem,windows" "-DKAMA_SUBSYSTEM_WINDOWS=1"; do
    if ! printf '%s' "$guiline" | grep -qF -- "$flag"; then
        echo "check-target: FAIL — --subsystem windows did not emit $flag" >&2
        why gui; exit 1
    fi
done
#     …and on Windows it must actually COMPILE, which is the half `--cc "echo"` cannot see. Everything
#     above asserts that the two flags are EMITTED, and all of it passed while `--subsystem windows` could
#     not build any program that touched a file or a socket: the `-D` turns on a console reattach that
#     declares `CreateFileA` at block scope, and `std::fs`/`std::net` pull kama_os.h -> <winsock2.h> ->
#     <windows.h>, which declares it too. clang refused `fileapi.h` itself with *conflicting types*.
#     Found shipping a first Windows bundle, whose build worked around it with
#     objcopy and lost the terminal reattach. So: one real build per seam, on the one host that can.
case "$(uname -s)" in
  MSYS*|MINGW*|CYGWIN*)
    for what in fs net; do
        case "$what" in
          fs)  imp='import { std::fs::exists };' ;;
          net) imp='import { std::net::parseIp };' ;;
        esac
        printf '%s\nfn uint8 main() { return 0; }\n' "$imp" > "$tmp/gui_$what.kama"
        if ! "$KAMA" build --subsystem windows "$tmp/gui_$what.kama" -o "$tmp/gui_$what.exe" \
             >/dev/null 2>"$tmp/gui_$what.err"; then
            echo "check-target: FAIL — --subsystem windows cannot compile a program using std::$what" >&2
            grep -m 3 'error' "$tmp/gui_$what.err" | sed 's/^/    /' >&2
            exit 1
        fi
    done
    #     ...and the console reattach must not EAT a redirect. It exists so a GUI exe launched from a
    #     terminal still prints, and it used to rebind fds 0/1/2 whenever AttachConsole succeeded — but a
    #     process launched with STARTF_USESTDHANDLES (a shell redirect, a pipe, a CI runner) was already
    #     handed a stdout, and the parent of a redirect usually has a console too, so the attach succeeded
    #     and the file got NOTHING. `app > log.txt` wrote 0 bytes where a console build wrote 13.
    #     The console build is the control: the two must agree, whatever the number is.
    printf 'import { core::print };\nfn uint8 main() { print(s: "redirected\\n"); return 0; }\n' > "$tmp/gui_out.kama"
    # ⚠️ Checked, and loudly. These two were unchecked, so when `print` became an import-or-error `core`
    # capability (KR-87) both builds failed, neither exe existed, and the assertion below read the two
    # missing outputs as "0 bytes == 0 bytes" — `set -e` then killed the guard with NO message at all.
    # A build this guard depends on says so when it fails.
    for sub in gui con; do
        case "$sub" in gui) flags="--subsystem windows" ;; *) flags="" ;; esac
        # shellcheck disable=SC2086
        "$KAMA" build $flags "$tmp/gui_out.kama" -o "$tmp/${sub}_out.exe" >"$tmp/${sub}_out.err" 2>&1 || {
            echo "check-target: FAIL — the ${sub} build of the redirect probe did not compile" >&2
            sed -n '1,10p' "$tmp/${sub}_out.err" | sed 's/^/    /' >&2
            exit 1
        }
    done
    "$tmp/gui_out.exe" > "$tmp/gui_out.txt" 2>/dev/null || true
    "$tmp/con_out.exe" > "$tmp/con_out.txt" 2>/dev/null || true
    guibytes=$(wc -c < "$tmp/gui_out.txt" | tr -d ' ')
    conbytes=$(wc -c < "$tmp/con_out.txt" | tr -d ' ')
    if [ "$guibytes" != "$conbytes" ] || [ "$conbytes" = 0 ]; then
        echo "check-target: FAIL — a --subsystem windows build wrote $guibytes bytes to a redirect where" >&2
        echo "  the same program as a console build wrote $conbytes; the reattach is overriding a stdout" >&2
        echo "  the process was handed" >&2
        exit 1
    fi
    #     ⚠️ THE OTHER HALF IS NOT GUARDED HERE, DELIBERATELY, AND THAT IS WORTH READING BEFORE YOU ADD IT.
    #     The assertion above passes whether the reattach works or not — a redirect takes the skip branch
    #     either way — so it stayed green through a whole regression, during which a GUI build launched
    #     from a TERMINAL printed nothing at all. The missing case needs a process whose stdout is a real
    #     console, and no agent or CI shell here has one: three arrangements were tried and each was
    #     measured VACUOUS — it reported success against a deliberately broken header —
    #       * `cmd //c …` from msys2: /usr/bin/cmd is a shell shim, not cmd.exe (exit 127);
    #       * `/c/Windows/System32/cmd.exe /c …` inheriting this shell's stdio: HANGS;
    #       * `powershell -Command Start-Process cmd -WindowStyle Hidden -Wait`: runs, and the child's
    #         stdout is not a console, so the CRT binds fd 1 and the bug does not appear.
    #     A check that cannot be shown RED is the thing this repo refuses (see check-c-names §3), so it is
    #     a written-down BY-HAND check instead: docs/platforms/windows.md § "Things that are true on
    #     Windows and nowhere else" carries the recipe that did reproduce it, and the proof it reproduces.
    ;;
esac
#     …and everywhere else it is an accepted NO-OP, not an error, so one cross-platform build script can
#     carry the flag. No other object format has a subsystem field to set.
if tryline guilinux build --release --cc "echo" "$FIXTURE" --target LINUX --subsystem windows -o "$tmp/gl" \
   | grep -qF -- "--subsystem"; then
    echo "check-target: FAIL — --subsystem leaked into a non-Windows link" >&2
    why guilinux; exit 1
fi
#     The same choice per-project, as a target property in kama.json — beside `runtime`, for its reasons.
sub="$tmp/sub"; mkdir -p "$sub/src"
cat > "$sub/kama.json" <<'JSON'
{ "name": "subdemo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "select": { "TARGET": { "WINDOWS": { "subsystem": "windows" } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cp "$FIXTURE" "$sub/src/app.kama"
subline=$("$KAMA" build --release --cc "echo" "$sub/kama.json" --target WINDOWS -o "$sub/app" 2>/dev/null || true)
if ! printf '%s' "$subline" | grep -qF -- "-Wl,--subsystem,windows"; then
    echo "check-target: FAIL — a target's \"subsystem\": \"windows\" did not reach the link tail" >&2
    printf '%s\n' "$subline" | sed 's/^/    /' >&2
    exit 1
fi
#     A typo must not read as "not windows" and silently hand back the console default being changed.
printf '%s\n' '{ "name": "subdemo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "select": { "TARGET": { "WINDOWS": { "subsystem": "gui" } } } }' > "$sub/kama.json"
if "$KAMA" build --release --cc "echo" "$sub/kama.json" --target WINDOWS -o "$sub/app" >/dev/null 2>"$sub/err"; then
    echo "check-target: FAIL — an unknown \"subsystem\" value was accepted" >&2
    exit 1
fi
if ! grep -qF 'must be "console" or "windows"' "$sub/err"; then
    echo "check-target: FAIL — a bad \"subsystem\" value failed, but not with the value diagnostic:" >&2
    sed 's/^/  /' "$sub/err" >&2
    exit 1
fi
#     …and so must a bad value on the CLI, which is a separate code path from the manifest reader.
if "$KAMA" build --release --cc "echo" "$FIXTURE" --target WINDOWS --subsystem gui -o "$tmp/bad" \
   >/dev/null 2>"$tmp/badsub.err"; then
    echo "check-target: FAIL — an unknown --subsystem value was accepted" >&2
    exit 1
fi
if ! grep -qF 'must be "console" or "windows"' "$tmp/badsub.err"; then
    echo "check-target: FAIL — a bad --subsystem value failed, but not with the value diagnostic:" >&2
    sed 's/^/  /' "$tmp/badsub.err" >&2
    exit 1
fi

# 3. SHARED-LIBRARY EXTENSION — the default output name follows the target's platform convention, so a
#    cross build does not produce a `.dylib` for Windows. No `-o`, since the default is what is checked, so the build
#    writes beside its input: a copy in the guard's own directory, or the object cache beside it lands in tests/ (an
#    empty `tests/.kama-cache/arith/` did, which git cannot see, until a lock file put there for a while showed it).
cp "$FIXTURE" "$tmp/arith.kama"
for spec in "WINDOWS .dll" "MACOS .dylib" "LINUX .so"; do
    set -- $spec
    # `tr -d '"'` because the driver always emits `-o "<path>"`, and whether the stub `--cc echo` strips
    # those quotes depends on the SHELL `system()` hands the command to: POSIX `sh` removes them, but a
    # natively-built Windows kama goes through `cmd.exe`, whose `echo` prints them verbatim. Without this
    # the anchored match sees `"…/arith.dll"` and fails on Windows only — reported as "did not default its
    # shared-library output to *.dll" even though the very next line of the report says it built arith.dll.
    out=$(tryline "shared$1" build --shared --cc "echo" "$tmp/arith.kama" --target "$1" \
          | tr ' ' '\n' | tr -d '"' | grep -E "arith\\$2$" || true)
    if [ -z "$out" ]; then
        echo "check-target: FAIL — target $1 did not default its shared-library output to *$2" >&2
        why "shared$1"
        exit 1
    fi
done

# 4. BARE METAL is a TRIPLE PROPERTY, not a magic target name. Any `os=none` triple must get the
#    freestanding treatment — that is what lets a real board triple work without the compiler knowing it.
for t in EMBEDDED riscv32-none-elf thumbv7em-none-eabihf; do
    line=$("$KAMA" build --cc "echo" "$FIXTURE" --target "$t" -o "$tmp/o.o" 2>/dev/null || true)
    for flag in -ffreestanding -nostdlib -DKAMA_TARGET_EMBEDDED; do
        if ! printf '%s' "$line" | grep -qF -- "$flag"; then
            echo "check-target: FAIL — os=none target $t did not get $flag" >&2
            exit 1
        fi
    done
done

# 5. A HOSTED triple must NOT get the freestanding treatment — the complement of case 4, so a mistake
#    that turns freestanding on unconditionally cannot pass.
if ccline aarch64-linux-gnu | grep -qF -- "-nostdlib"; then
    echo "check-target: FAIL — a hosted triple was compiled freestanding" >&2
    exit 1
fi

# 6. NO TOOLCHAIN -> a clear refusal; A TOOLCHAIN -> it just works. Which of the two we assert depends
#    on whether this machine has a zig, since zig is picked up automatically for a cross build (it is the
#    one widely-available compiler that bundles every target's libc, so it is the only thing kama can
#    substitute unprompted and expect to succeed).
if command -v zig >/dev/null 2>&1; then
    if ! "$KAMA" build "$FIXTURE" --target $CROSS_OS -o "$tmp/auto.exe" >/dev/null 2>"$tmp/auto.err"; then
        echo "check-target: FAIL — a cross build did not pick up the zig on PATH:" >&2
        sed 's/^/  /' "$tmp/auto.err" >&2
        exit 1
    fi
    # ...and it must be a real binary FOR THAT TARGET, not a host one with a foreign name.
    if command -v file >/dev/null 2>&1; then
        if ! file "$tmp/auto.exe" | grep -qi "$CROSS_FILE_MAGIC"; then
            echo "check-target: FAIL — --target $CROSS_OS produced something that is not a $CROSS_FILE_MAGIC binary:" >&2
            file "$tmp/auto.exe" | sed 's/^/  /' >&2
            exit 1
        fi
        # …and while a real cross toolchain is in hand, prove the SUBSYSTEM end to end rather than only at
        # the command line: `file` reads the PE subsystem field directly, so a build each way is the whole
        # assertion — no execution, no Windows host. Only meaningful when the foreign target IS Windows
        # (on a Windows host CROSS_OS is LINUX, and ELF has no subsystem field).
        #
        # ⚠️ This must go through the ORDINARY build path, never `--cc`: an override suppresses the target
        # triple, and `kama: built <path>` is printed off the C compiler's exit status without stat-ing the
        # output — so a --cc that produced nothing still says "built". Assert on `file`, never on that.
        if [ "$CROSS_OS" = WINDOWS ]; then
            if ! file "$tmp/auto.exe" | grep -qi 'console'; then
                echo "check-target: FAIL — the default Windows binary is not console-subsystem:" >&2
                file "$tmp/auto.exe" | sed 's/^/  /' >&2
                exit 1
            fi
            if ! "$KAMA" build "$FIXTURE" --target WINDOWS --subsystem windows -o "$tmp/autogui.exe" \
                 >/dev/null 2>"$tmp/autogui.err"; then
                echo "check-target: FAIL — a --subsystem windows cross build did not link:" >&2
                sed 's/^/  /' "$tmp/autogui.err" >&2
                exit 1
            fi
            if ! file "$tmp/autogui.exe" | grep -qi 'GUI'; then
                echo "check-target: FAIL — --subsystem windows did not produce a GUI-subsystem PE:" >&2
                file "$tmp/autogui.exe" | sed 's/^/  /' >&2
                exit 1
            fi
            # …and the Windows branch of kama_os.h COMPILES, which nothing else here proves: the fixture
            # above imports nothing, and kama_os.h's `#if defined(_WIN32)` half is otherwise compiled only
            # by a Windows host. tests/fs_permissions.kama reaches the access-list seam (KR-92) — the
            # largest Windows-only body in the header — and std::fs around it. Both architectures: this
            # host's (what `WINDOWS` names) and x86_64, which is what CI and the release build.
            for triple in WINDOWS x86_64-windows-gnu; do
                if ! "$KAMA" build "$ROOT/tests/fs_permissions.kama" --target "$triple" -o "$tmp/fsperm.exe" \
                     >/dev/null 2>"$tmp/fsperm.err"; then
                    echo "check-target: FAIL — std::fs does not build for $triple (kama_os.h's Windows branch):" >&2
                    sed -n '1,20p' "$tmp/fsperm.err" | sed 's/^/  /' >&2
                    exit 1
                fi
                if ! file "$tmp/fsperm.exe" | grep -qi 'MS Windows'; then
                    echo "check-target: FAIL — --target $triple did not produce a Windows binary:" >&2
                    file "$tmp/fsperm.exe" | sed 's/^/  /' >&2
                    exit 1
                fi
            done
        fi
    fi
else
    if "$KAMA" build "$FIXTURE" --target $CROSS_OS -o "$tmp/x" >/dev/null 2>"$tmp/cross.err"; then
        echo "check-target: FAIL — a cross build with no cross toolchain was accepted" >&2
        exit 1
    fi
    if ! grep -qF "has no libc for it" "$tmp/cross.err"; then
        echo "check-target: FAIL — a cross build failed, but not with the toolchain diagnostic:" >&2
        sed 's/^/  /' "$tmp/cross.err" >&2
        exit 1
    fi
fi

# 6b. …but "crossing" means the host compiler genuinely CANNOT do the job, not merely that the triple
#     string differs. Bare metal on the host's OWN arch is `-ffreestanding -nostdlib -c` stopping at an
#     object — something the host clang does perfectly well, and what has always made bare-metal builds
#     triple-agnostic. A foreign ARCH is a real cross build and must still refuse. Getting this wrong in
#     either direction is invisible until someone actually builds firmware, hence both halves.
if ! "$KAMA" build "$FIXTURE" --target EMBEDDED -o "$tmp/host.o" >/dev/null 2>"$tmp/emb.err"; then
    echo "check-target: FAIL — bare metal on the host's own arch was treated as a cross build:" >&2
    sed 's/^/  /' "$tmp/emb.err" >&2
    exit 1
fi
if "$KAMA" build "$FIXTURE" --target riscv32-none-elf -o "$tmp/rv.o" >/dev/null 2>"$tmp/rv.err"; then
    echo "check-target: FAIL — a foreign-arch bare-metal target built with the host compiler" >&2
    exit 1
fi

# 7. TRANSPILE IS ALWAYS ALLOWED — emitting C for someone else's toolchain needs no toolchain here, and
#    it is the escape hatch the refusal above points at, so it must actually work.
if ! "$KAMA" transpile --no-line "$FIXTURE" --target WINDOWS -o "$tmp/foreign.c" >/dev/null 2>&1; then
    echo "check-target: FAIL — transpile refused a foreign target (it needs no toolchain)" >&2
    exit 1
fi

# 8. `zig cc` TAKES ITS TARGET AS A FLAG. A cross gcc has the triple baked into its NAME and must not be
#    given -target; zig is one binary for every target and must be. Our triple is already Zig's 3-part
#    <arch>-<os>-<abi> form, so it passes straight through. Stubbed with echo — this asserts kama's
#    plumbing, which is kama's half; whether zig then emits a PE binary is zig's.
zigline=$(tryline zig build "$FIXTURE" --target "$CROSS_WINDOWS" --cc "echo zig cc" -o "$tmp/z")
if ! printf '%s' "$zigline" | grep -qF -- "-target $CROSS_WINDOWS"; then
    echo "check-target: FAIL — zig cc did not receive -target for a cross build ($CROSS_WINDOWS)" >&2
    why zig
    exit 1
fi
# A same-host zig build is handed its triple on macOS and Windows: untold, zig tunes for the machine it runs on (on a
# Zen 5, AVX-512), and on a Mac it also stamps the running macOS, since it reads no MACOSX_DEPLOYMENT_TARGET (KR-455,
# check-macos-minos.sh). Linux is handed the baseline CPU alone (KR-466): a triple would put zig in cross mode, which
# searches none of the host's library paths, so a system library would stop linking.
hostline=$(tryline zighost build "$FIXTURE" --cc "echo zig cc" -o "$tmp/z2")
case "$(uname -s)" in
    Darwin) hostwant="-target [a-z0-9_]+-macos\.[0-9.]+-none( |$)"; hostwhat="the macOS it stamps (<arch>-macos.<version>-none)" ;;
    MINGW*|MSYS*|CYGWIN*) hostwant="-target [a-z0-9_]+-windows-gnu( |$)"; hostwhat="its triple (<arch>-windows-gnu), so it builds for the baseline CPU" ;;
    Linux) hostwant="^zig cc -mcpu=baseline( |$)"; hostwhat="-mcpu=baseline, so it builds for the baseline CPU" ;;
    *) hostwant= ;;
esac
if [ "$(uname -s)" = Linux ] && printf '%s' "$hostline" | grep -qF -- "-target "; then
    echo "check-target: FAIL — a same-host zig build on Linux was handed -target, which leaves the host's library paths" >&2
    why zighost
    exit 1
fi
if [ -n "$hostwant" ]; then
    if ! printf '%s' "$hostline" | grep -qE -- "$hostwant"; then
        echo "check-target: FAIL — a same-host zig build was not handed $hostwhat" >&2
        why zighost
        exit 1
    fi
elif printf '%s' "$hostline" | grep -qF -- "-target "; then
    echo "check-target: FAIL — a same-host build passed -target (it should be left alone)" >&2
    why zighost
    exit 1
fi
# Plain clang is a multi-target driver too — it has always been able to cross, it just needs the
# target's headers/libs. So an EXISTING toolchain is a first-class path; zig is only the one that
# bundles the libc. Whereas a per-target binary (aarch64-linux-gnu-gcc) has its triple in its NAME and
# must NOT be handed -target, or it breaks.
clangline=$(tryline clang build "$FIXTURE" --target "$CROSS_LINUX" --cc "echo clang" -o "$tmp/c1")
if ! printf '%s' "$clangline" | grep -qF -- "-target $CROSS_LINUX"; then
    echo "check-target: FAIL — clang did not receive -target for a cross build ($CROSS_LINUX)" >&2
    why clang
    exit 1
fi
gccline=$(tryline gcc build "$FIXTURE" --target "$CROSS_LINUX" --cc "echo $CROSS_LINUX-gcc" -o "$tmp/c2")
if printf '%s' "$gccline" | grep -qF -- "-target "; then
    echo "check-target: FAIL — a per-target gcc was handed -target (its triple is in its name)" >&2
    why gcc
    exit 1
fi
# …and so does an NDK wrapper, whose name ends in `clang`. Matched as "clang anywhere in the name", it was handed
# `-target aarch64-linux-android`, which overrides the API level its name carries, and NDK r30's headers refuse
# the result: "Unversioned target triples are not supported!" (0.9.803).
ndkline=$(tryline ndk build "$FIXTURE" --target "$CROSS_LINUX" --cc "echo aarch64-linux-android29-clang" -o "$tmp/c3")
if printf '%s' "$ndkline" | grep -qF -- "-target "; then
    echo "check-target: FAIL — an NDK wrapper (aarch64-linux-android29-clang) was handed -target" >&2
    why ndk
    exit 1
fi
# A path to clang is still clang, versioned or not.
for c in "echo /usr/lib/llvm-18/bin/clang" "echo clang-18"; do
    if ! tryline clangpath build "$FIXTURE" --target "$CROSS_LINUX" --cc "$c" -o "$tmp/c4" | grep -qF -- "-target $CROSS_LINUX"; then
        echo "check-target: FAIL — \`$c\` did not receive -target for a cross build" >&2
        why clangpath
        exit 1
    fi
done

# 8a. ANDROID (KR-280). The API level is the abi's suffix, `aarch64-linux-android29`, and clang is handed the triple
#     whole, on every host: bionic makes even a same-arch build a cross one (the x86_64 row is that case on an
#     x86_64 Linux host). Bionic keeps pthreads in libc and the NDK ships no libpthread, so none is linked.
for t in aarch64-linux-android29 x86_64-linux-android29; do
    if ! tryline android build "$FIXTURE" --target "$t" --cc "echo clang" -o "$tmp/a1" | grep -qF -- "-target $t"; then
        echo "check-target: FAIL — clang was not handed -target $t whole" >&2
        why android
        exit 1
    fi
done
reject aarch64-linux-android29 "-lpthread" "bionic has no libpthread for the link to find" "$THREADED"
#     With no `cc`, kama finds the NDK: $ANDROID_NDK_HOME, else the newest ndk/<version> of $ANDROID_HOME's SDK,
#     else of Android Studio's default SDK under the user's home. Each fake NDK's clang is a stub that fails, so
#     the build fails, and the failure names the clang it ran: that is the choice. A kama program, not a script or
#     an empty file: cmd.exe runs a build's commands on Windows, and an empty `clang.exe` hung it.
exe=""; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) exe=.exe ;; esac
printf 'import { core::println };\nfn uint8 main() { println(s: "clang version 0.0.0 (a stub that fails)"); return 1; }\n' > "$tmp/ndkstub.kama"
"$KAMA" build "$tmp/ndkstub.kama" -o "$tmp/ndkstub$exe" >/dev/null 2>&1 || { echo "check-target: FAIL — the NDK stub did not build" >&2; exit 1; }
ndkfake() {   # ndkfake <ndk root>
    mkdir -p "$1/toolchains/llvm/prebuilt/host/bin"; cp "$tmp/ndkstub$exe" "$1/toolchains/llvm/prebuilt/host/bin/clang$exe"
}
ah="$tmp/ahome"
for sdk in "$ah/Android/Sdk" "$ah/Library/Android/sdk" "$ah/AppData/Local/Android/sdk"; do   # gomobile's three
    ndkfake "$sdk/ndk/9.0.7"; ndkfake "$sdk/ndk/30.0.16248370"; mkdir -p "$sdk/ndk/notaversion"
done
ndkpick() {   # ndkpick <label> <want in the failure> <env assignments...>
    _l=$1; _w=$2; shift 2
    env -u ANDROID_NDK_HOME -u ANDROID_HOME HOME="$ah" USERPROFILE="$(kama_native_path "$ah")" "$@" \
        "$KAMA" build "$FIXTURE" --target aarch64-linux-android29 -o "$tmp/a2" >"$tmp/$_l.out" 2>&1 || true   # it fails: the stub
    if ! grep -qF -- "$_w" "$tmp/$_l.out"; then
        echo "check-target: FAIL — Android NDK discovery ($_l) did not name \`$_w\`:" >&2
        sed 's/^/    /' "$tmp/$_l.out" >&2; exit 1
    fi
}
ndkpick ndkdefault "ndk/30.0.16248370/toolchains"   # newest by number: 30 over 9, which a string sort gets wrong
ndkfake "$ah/sdk2/ndk/30.0.16248370"
ndkpick ndkhome "sdk2/ndk/30.0.16248370" ANDROID_HOME="$(kama_native_path "$ah/sdk2")"
ndkfake "$ah/one"
ndkpick ndkroot "one/toolchains" ANDROID_NDK_HOME="$(kama_native_path "$ah/one")" ANDROID_HOME="$(kama_native_path "$ah/sdk2")"
ndkpick ndknone "Android Studio's default SDK" HOME="$tmp/nohome" USERPROFILE="$(kama_native_path "$tmp/nohome")"

# 8b. CLANG'S VENDOR SPELLING IS REFUSED, NOT MISREAD. Three parts are read as <arch>-<os>-<abi>, so
#     `aarch64-apple-darwin` derived OS_APPLE while clang, handed the same string, built for macOS: std's
#     OS_MACOS gates and the driver's isMacOS() disagreed with the compiler, and nothing said so (0.9.803).
#     Each is refused naming kama's spelling, on --target and as a kama.json `triple` alike.
vendorRefused() {   # vendorRefused <triple> <kama's spelling> <transpile args...>
    bad=$1; good=$2; shift 2
    if "$KAMA" transpile "$@" -o "$tmp/vt.c" >"$tmp/vt.out" 2>&1 || ! grep -qF -- "write \`$good\`" "$tmp/vt.out"; then
        echo "check-target: FAIL — the triple $bad was not refused naming \`$good\`:" >&2
        sed 's/^/    /' "$tmp/vt.out" >&2; exit 1
    fi
}
vendorRefused aarch64-apple-darwin aarch64-macos-none  "$FIXTURE" --target aarch64-apple-darwin
vendorRefused arm64-apple-ios      aarch64-ios17.0-none "$FIXTURE" --target arm64-apple-ios
vendorRefused arm64-apple-ios18.2  aarch64-ios18.2-none "$FIXTURE" --target arm64-apple-ios18.2
vendorRefused x86_64-w64-mingw32   x86_64-windows-gnu  "$FIXTURE" --target x86_64-w64-mingw32
vendorRefused arm64-linux-gnu      aarch64-linux-gnu   "$FIXTURE" --target arm64-linux-gnu
vt="$tmp/vt"; mkdir -p "$vt/src"
printf '@compileFor(OS_MACOS) fn uint8 probe() { return 0; }\nfn uint8 main() { return probe(); }\n' > "$vt/src/app.kama"
printf '{ "name": "vt", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "select": { "TARGET": { "MAC": { "triple": "aarch64-apple-darwin" } } },
  "modules": { ".": { "visibility": "internal" } } }\n' > "$vt/kama.json"
vendorRefused "aarch64-apple-darwin (in kama.json)" aarch64-macos-none "$vt/kama.json" --target MAC
# An Android triple without its API level is refused the same way: the NDK's headers refuse it anyway (KR-280).
vendorRefused aarch64-linux-android aarch64-linux-android29 "$FIXTURE" --target aarch64-linux-android
sed 's/"MAC": { "triple": "aarch64-apple-darwin" }/"QUEST": { "triple": "x86_64-linux-android" }/' "$vt/kama.json" > "$tmp/vq.json"
mkdir -p "$tmp/vq"; mv "$tmp/vq.json" "$tmp/vq/kama.json"; cp -r "$vt/src" "$tmp/vq/src"
vendorRefused "x86_64-linux-android (in kama.json)" x86_64-linux-android29 "$tmp/vq/kama.json" --target QUEST
# The MSVC ABI is Visual Studio's, which builds for Windows alone (KR-462).
vendorRefused x86_64-linux-msvc    x86_64-windows-msvc "$FIXTURE" --target x86_64-linux-msvc

# 8b'. THE MSVC ABI LINKS WITH `link.exe`, which reads none of GNU ld's spellings (KR-462 decision 5): `--stack,N` reached
#      it as `/-stack` and an input named `8388608.obj`, and `-lm` as an `m.lib` that does not exist. `--cc "echo"` names
#      the compiler, so Visual Studio is not looked for and every host checks the line, as a kama.json `triple` too.
MATHFIXTURE="$ROOT/tests/math_chain.kama"
msvcline() {   # msvcline <label> <args...> — the stubbed MSVC-ABI line, its build's errors kept for `why`
    _ml=$1; shift
    tryline "$_ml" build --release --cc "echo" "$@" -o "$tmp/$_ml"
}
msvcwant() {   # msvcwant <label> <line> <flag...> — each flag present
    _ml=$1; _line=$2; shift 2
    for _f in "$@"; do
        printf '%s' "$_line" | grep -qF -- "$_f" && continue
        echo "check-target: FAIL — the MSVC-ABI build ($_ml) did not pass $_f" >&2; why "$_ml"; exit 1
    done
}
msvcreject() {   # msvcreject <label> <line> <flag...> — each flag absent (a non-empty line, so the check is not vacuous)
    _ml=$1; _line=$2; shift 2
    [ -n "$_line" ] || { echo "check-target: FAIL — the MSVC-ABI build ($_ml) produced no command line" >&2; why "$_ml"; exit 1; }
    for _f in "$@"; do
        printf '%s' "$_line" | grep -qF -- "$_f" || continue
        echo "check-target: FAIL — the MSVC-ABI build ($_ml) passed $_f, which it must not" >&2; why "$_ml"; exit 1
    done
}
for _a in x86_64 aarch64; do
    ml=$(msvcline "msvc$_a" "$FIXTURE" --target "$_a-windows-msvc")
    msvcwant   "msvc$_a" "$ml" "-Wl,/STACK:8388608" "-Wl,/OPT:REF" "-ffunction-sections -fdata-sections" "-D_CRT_SECURE_NO_WARNINGS" "-lws2_32"
    msvcreject "msvc$_a" "$ml" "--stack" "--gc-sections" " -s " "--subsystem" "-Bstatic"
done
want LINUX " -lm " "a program using std::math links libm" "$MATHFIXTURE"
ml=$(msvcline msvcmath "$MATHFIXTURE" --target x86_64-windows-msvc)
msvcreject msvcmath "$ml" " -lm "
ml=$(msvcline msvcgui "$FIXTURE" --target x86_64-windows-msvc --subsystem windows)
msvcwant   msvcgui "$ml" "-Wl,/SUBSYSTEM:WINDOWS" "-Wl,/ENTRY:mainCRTStartup" "-DKAMA_SUBSYSTEM_WINDOWS=1"
msvcreject msvcgui "$ml" "--subsystem" "KAMA_OUTPUT_SHARED" "/IMPLIB"
#      A DLL (decision 8) gets no `-fPIC`, which clang refuses on this ABI, and no subsystem or entry point, which are an
#      executable's. Its import library is `<name>.dll.lib`. KAMA_OUTPUT_SHARED makes an `expose fn` `dllexport`, here only:
#      an executable that exported one made `link.exe` write a `.lib` and `.exp` beside it.
ml=$(msvcline msvcdll.dll "$FIXTURE" --target x86_64-windows-msvc --shared --subsystem windows)
msvcwant   msvcdll.dll "$ml" "-shared" "-DKAMA_OUTPUT_SHARED" "-Wl,/IMPLIB:" "msvcdll.dll.lib"
msvcreject msvcdll.dll "$ml" "-fPIC" "/SUBSYSTEM" "/ENTRY" "KAMA_SUBSYSTEM_WINDOWS"
#      The C runtime (decision 3): the hybrid CRT, `/MT` with the UCRT taken from the system, and `/MD` under
#      `--dynamic-runtime`. Every compile names it, a C++ `csources` entry's too, since the MSVC STL's headers pick their
#      runtime by it, and none of mingw's `-static-libgcc`/`-Bstatic` reaches `link.exe` (it warned `LNK4044`).
for _rt in static dynamic; do
    if [ "$_rt" = static ]; then
        _fl=; _want="-fms-runtime-lib=static -Wl,/NODEFAULTLIB:libucrt.lib -Wl,/DEFAULTLIB:ucrt.lib"; _not="-fms-runtime-lib=dll libcmt.lib"
    else
        _fl=--dynamic-runtime; _want="-fms-runtime-lib=dll -Wl,/NODEFAULTLIB:libcmt.lib"; _not="-fms-runtime-lib=static ucrt.lib"
    fi
    ml=$(msvcline "msvccrt$_rt" "$FIXTURE" --target x86_64-windows-msvc $_fl)
    msvcwant   "msvccrt$_rt" "$ml" $_want
    msvcreject "msvccrt$_rt" "$ml" $_not
    ml=$(tryline "msvccxx$_rt" build --release --cc "echo" --cxx "echo" "$CXXFIXTURE" --target x86_64-windows-msvc $_fl -o "$tmp/msvccxx")
    msvcwant   "msvccxx$_rt" "$ml" $_want
    msvcreject "msvccxx$_rt" "$ml" $_not "-static-libgcc" "-Bstatic"
done
sed 's/"MAC": { "triple": "aarch64-apple-darwin" }/"WIN": { "triple": "x86_64-windows-msvc" }/' "$vt/kama.json" > "$tmp/vm.json"
mkdir -p "$tmp/vm/src"; mv "$tmp/vm.json" "$tmp/vm/kama.json"; cp "$FIXTURE" "$tmp/vm/src/app.kama"
ml=$(msvcline msvcjson "$tmp/vm/kama.json" --target WIN)
msvcwant   msvcjson "$ml" "-Wl,/STACK:8388608"
msvcreject msvcjson "$ml" "--stack"
#      A Windows executable is named `.exe` by kama, on both ABIs, and never left to the linker (KR-474): GNU ld appends one
#      to a name with no extension and `link.exe` does not, so through 0.9.1073 the MSVC ABI wrote `lone` and `-o plain`
#      as files cmd could not run. The default name too, which is the input's stem.
ml=$(msvcline msvcexe "$FIXTURE" --target x86_64-windows-msvc)
msvcwant   msvcexe "$ml" "msvcexe.exe"
want   WINDOWS "out.exe" "kama names a Windows executable .exe, not the linker (KR-474)"
reject LINUX   "out.exe" "only a Windows executable is named .exe"
mkdir -p "$tmp/dflt"; cp "$FIXTURE" "$tmp/dflt/lone.kama"
for _t in WINDOWS x86_64-windows-msvc; do
    ml=$(tryline "dflt$_t" build --release --cc "echo" "$tmp/dflt/lone.kama" --target "$_t")
    printf '%s' "$ml" | grep -qF "lone.exe" && continue
    echo "check-target: FAIL — lone.kama built for $_t with no -o is not named lone.exe (KR-474)" >&2; why "dflt$_t"; exit 1
done
#      A DLL with no extension is named `.dll` by the same rule (KR-476). Through 0.9.1075, `--shared -o lib` gave mingw a
#      DLL named `lib.exe` and the MSVC ABI a bare `lib`, and `LoadLibrary("lib")`, which looks for `lib.dll`, found
#      neither. The link's `-o` is read rather than the whole line, because the MSVC ABI's import library `lib.dll.lib`
#      holds `lib.dll` either way. Elsewhere the name is kept as given.
dllout() {   # dllout <target> — the path the stubbed DLL link writes for `-o $tmp/dll<target>`
    tryline "dll$1" build --release --cc "echo" "$FIXTURE" --shared --target "$1" -o "$tmp/dll$1" \
        | tr ' ' '\n' | grep -A1 -x -- '-o' | tail -1 | tr -d '"'
}
for _t in WINDOWS x86_64-windows-msvc LINUX; do
    _o=$(dllout "$_t"); _w="dll$_t.dll"; [ "$_t" = LINUX ] && _w="dll$_t"
    case "$_o" in */"$_w") continue ;; esac
    echo "check-target: FAIL — a DLL built for $_t with -o dll$_t is linked as \`$_o\`, not $_w (KR-476)" >&2; why "dll$_t"; exit 1
done
#      With no compiler named, kama finds Visual Studio itself (decision 2), and a host with none is refused naming
#      where it looked: no developer prompt's variables, and no Installer under an empty `ProgramFiles(x86)`.
mkdir -p "$tmp/novs"
vsnone=$(env -u VCToolsInstallDir -u VCINSTALLDIR "ProgramFiles(x86)=$(kama_native_path "$tmp/novs")" \
         "$KAMA" build "$FIXTURE" --target x86_64-windows-msvc -o "$tmp/vsnone" 2>&1 || true)
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) vswant="vswhere.exe" ;; *) vswant="runs only on Windows" ;; esac
for _w in "no Visual Studio" "$vswant"; do
    printf '%s' "$vsnone" | grep -qF -- "$_w" && continue
    echo "check-target: FAIL — a host with no Visual Studio was not refused naming \`$_w\`:" >&2
    printf '%s\n' "$vsnone" | sed 's/^/    /' >&2; exit 1
done
# 8b''. THE XBOX IS THE WIN32 FAMILY ON THE MSVC ABI (KR-463). clang knows no `xbox` os and defines no `_WIN32` for one,
#       so the C compiler is handed Windows' triple. The image follows the family (`.exe`, `/STACK`), and desktop's five
#       system libraries are not linked: the console's are a platform package's to name.
vendorRefused x86_64-xbox      x86_64-xbox-msvc "$FIXTURE" --target x86_64-xbox
vendorRefused x86_64-xbox-gnu  x86_64-xbox-msvc "$FIXTURE" --target x86_64-xbox-gnu
# Its toolchain is a platform package's, which the program adopts (decision B), so the bare triple builds nothing, even
# handed a compiler. check-target-adopt.sh holds the adopted route and its command line.
tryline xbox build --release --cc "echo clang" "$FIXTURE" --target x86_64-xbox-msvc -o "$tmp/xbox" > /dev/null
grep -qF "Adopt its target" "$tmp/xbox.err" || {
    echo "check-target: FAIL — the bare x86_64-xbox-msvc was built, or refused without naming the adoption:" >&2; why xbox; exit 1; }
# kama's own spelling derives OS_MACOS, and a four-part triple drops its vendor, as it always has.
for t in aarch64-macos-none aarch64-apple-macos-none; do
    "$KAMA" transpile "$vt/src/app.kama" --target "$t" -o "$tmp/vt.c" >"$tmp/vt.out" 2>&1 || {
        echo "check-target: FAIL — --target $t did not derive OS_MACOS:" >&2; sed 's/^/    /' "$tmp/vt.out" >&2; exit 1; }
done
# WIN32 is the Win32 family (KR-463): both Windows ABIs and the Xbox derive it, and nothing else does (the console's LLP64
# `long`, folded from the same family, is check-layout-model's).
printf '@compileFor(WIN32) fn uint8 probe() { return 0; }\nfn uint8 main() { return probe(); }\n' > "$tmp/w32.kama"
for t in x86_64-windows-gnu x86_64-windows-msvc x86_64-xbox-msvc LINUX MACOS; do
    _ok=0; "$KAMA" transpile "$tmp/w32.kama" --target "$t" -o "$tmp/w32.c" >"$tmp/w32.out" 2>&1 && _ok=1
    case "$t" in LINUX|MACOS) _want=0 ;; *) _want=1 ;; esac
    [ "$_ok" = "$_want" ] && continue
    echo "check-target: FAIL — --target $t $([ $_want = 1 ] && echo 'did not derive' || echo 'derived') WIN32:" >&2
    sed 's/^/    /' "$tmp/w32.out" >&2; exit 1
done

# 8c. A TRIPLE'S ABI IS PART OF THE TARGET (KR-461). Crossing compared arch and OS only, so the host's own arch and OS
#     with another ABI got the host's command, no -target and the host's libraries: `x86_64-linux-musl` built a glibc
#     binary on a glibc host, and `x86_64-windows-gnullvm` a mingw one under msys2, each without a word. The host's
#     triple is the one kama builds with no -target (probed, as the cross arch above is, through clang: zig is handed a
#     macOS host's own triple too, section 8); the same arch and OS with any other ABI is a cross build.
HOST_TRIPLE=
for _t in x86_64-linux-gnu aarch64-linux-gnu x86_64-linux-musl aarch64-linux-musl \
          x86_64-windows-gnu aarch64-windows-gnu aarch64-macos-none x86_64-macos-none; do
    _l=$(tryline hostprobe build "$FIXTURE" --target "$_t" --cc "echo clang" -o "$tmp/hp")
    case "$_l" in *"clang "*) printf '%s' "$_l" | grep -qF -- "-target " || { HOST_TRIPLE=$_t; break; } ;; esac
done
[ -n "$HOST_TRIPLE" ] || { echo "check-target: could not find the triple this kama builds as the host's" >&2; exit 1; }
case "$HOST_TRIPLE" in
    *-linux-gnu)  OTHER_ABI="${HOST_TRIPLE%-gnu}-musl" ;;
    *-linux-musl) OTHER_ABI="${HOST_TRIPLE%-musl}-gnu" ;;
    *-windows-gnu) OTHER_ABI="${HOST_TRIPLE%-gnu}-gnullvm" ;;
    *)            OTHER_ABI="${HOST_TRIPLE%-none}-gnu" ;;
esac
abiline=$(tryline abi build "$FIXTURE" --target "$OTHER_ABI" --cc "echo zig cc" -o "$tmp/ab")
case "$OTHER_ABI" in   # zig spells a macOS triple with the version it stamps (section 8)
    *-macos-*) want_abi="-target ${OTHER_ABI%%-macos-*}-macos\.[0-9.]+-${OTHER_ABI##*-macos-}( |$)" ;;
    *)         want_abi="-target $OTHER_ABI( |$)" ;;
esac
if ! printf '%s' "$abiline" | grep -qE -- "$want_abi"; then
    echo "check-target: FAIL — $OTHER_ABI, the host's ($HOST_TRIPLE) arch and OS with another ABI, was not handed -target" >&2
    why abi
    exit 1
fi

# 9. TARGET SPECS — a target declared in kama.json carries its own toolchain, so a team shares one
#    checked-in cross setup instead of each developer remembering flags.
spec="$tmp/spec"
mkdir -p "$spec/src"
cat > "$spec/kama.json" <<'JSON'
{ "name": "crossdemo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "select": { "TARGET": { "RPI": { "triple": "aarch64-linux-gnu", "cc": "echo RPICC:",
                                   "sysroot": "/opt/rpi-sysroot",
                                   "cflags": ["-mcpu=cortex-a72"], "ldflags": ["-Wl,--as-needed"] } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cp "$FIXTURE" "$spec/src/app.kama"
specline=$("$KAMA" build "$spec/kama.json" --target RPI -o "$spec/app" 2>/dev/null || true)
for want in "RPICC:" "--sysroot=" "-mcpu=cortex-a72" "-Wl,--as-needed"; do
    if ! printf '%s' "$specline" | grep -qF -- "$want"; then
        echo "check-target: FAIL — a kama.json target spec did not contribute '$want'" >&2
        printf '%s\n' "$specline" | sed 's/^/    /' >&2
        exit 1
    fi
done
# and its derived flags come from the DECLARED triple, not the host
if ! "$KAMA" transpile --no-line "$spec/kama.json" --target RPI -o "$spec/app.c" >/dev/null 2>&1; then
    echo "check-target: FAIL — a declared cross target could not be transpiled" >&2
    exit 1
fi

# 9b. A DECLARED DEFAULT TARGET (LSP M6 A1.2). Every other select value could carry `"default": true`,
#     but `select.TARGET` parsed only triple/cc/ar/sysroot/cflags/ldflags — so a project that only ever
#     builds for one board had to retype `--target` forever, and (the reason this got fixed here) an
#     editor had no way to know which target to analyze for. Precedence must be:
#         built-in HOST  <  kama.json default  <  kama.local.json default  <  --target
dflt="$tmp/dflt"
mkdir -p "$dflt/src"
cat > "$dflt/kama.json" <<'JSON'
{ "name": "boardonly", "version": "0.1.0", "kind": "library",
  "select": { "TARGET": { "BOARD": { "triple": "riscv32-none-elf", "default": true } } },
  "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$dflt/src/gated.kama" <<'KAMA'
@compileFor(OS_NONE)  fn int32 bare() { return 1; }
@compileFor(!OS_NONE) fn int32 hosted() { return 0; }
KAMA
# The manifest sets the SCOPE (and with it the default target this section is about); the file stays
# what is being asked about. `query` is target-addressed, so the two compose.
symbols() { "$KAMA" query "$dflt/kama.json" "$dflt/src/gated.kama" --symbols 2>/dev/null; }
if ! symbols | grep -q 'function bare'; then
    echo "check-target: FAIL — a kama.json default target did not take effect (expected OS_NONE)" >&2
    symbols | sed 's/^/    /' >&2; exit 1
fi
if symbols | grep -q 'function hosted'; then
    echo "check-target: FAIL — the default target was declared bare-metal but HOSTED decls survived" >&2
    exit 1
fi
# an explicit --target still wins over the manifest default
if ! "$KAMA" query "$dflt/src/gated.kama" --symbols --target HOST 2>/dev/null | grep -q 'function hosted'; then
    echo "check-target: FAIL — --target did not override the manifest's default target" >&2
    exit 1
fi
# and kama.local.json overrides the manifest default (this is the LSP's configuration channel, so it
# has to work through exactly the same precedence the CLI uses — one mechanism, not two)
cat > "$dflt/kama.local.json" <<'JSON'
{ "select": { "TARGET": { "HOSTDEV": { "triple": "aarch64-macos-none", "default": true } } } }
JSON
if ! symbols | grep -q 'function hosted'; then
    echo "check-target: FAIL — kama.local.json did not override the manifest's default target" >&2
    symbols | sed 's/^/    /' >&2; exit 1
fi
rm -f "$dflt/kama.local.json"

# 9c. THE PROJECT TIER of `cflags`/`ldflags`. They used to exist only under `select.TARGET.<NAME>`, which
#     is matched BY NAME — so `--target aarch64-linux-gnu` (an anonymous triple) matched no entry and got
#     none of them, and a DEPENDENCY, which cannot know how its consumer spells the target, could
#     contribute nothing at all. The tiers compose in one direction: project first, then target, so the
#     more specific list gets the last word with a C compiler that resolves a repeated flag last-wins.
tier="$tmp/tier"
mkdir -p "$tier/src"
cat > "$tier/kama.json" <<'JSON'
{ "name": "flagtiers", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "cflags": ["-DPROJECT_TIER"], "ldflags": ["-Wl,--project-tier"],
  "select": { "TARGET": { "HOST": { "cflags": ["-DTARGET_TIER"], "ldflags": ["-Wl,--target-tier"] } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cp "$FIXTURE" "$tier/src/app.kama"
tierline=$("$KAMA" build "$tier/kama.json" --cc "echo TIERCC:" -o "$tier/app" 2>/dev/null || true)
for want in "-DPROJECT_TIER" "-DTARGET_TIER" "-Wl,--project-tier" "-Wl,--target-tier"; do
    if ! printf '%s' "$tierline" | grep -qF -- "$want"; then
        echo "check-target: FAIL — a project-tier/target-tier flag did not reach the command line: $want" >&2
        printf '%s\n' "$tierline" | sed 's/^/    /' >&2
        exit 1
    fi
done
# ORDER, not just presence: project before target, in both lists. Written with `sed` rather than by
# comparing `grep -b` offsets so it reads the same on every awk/grep in the matrix.
order=$(printf '%s' "$tierline" | tr ' ' '\n' | grep -n -- '-DPROJECT_TIER\|-DTARGET_TIER\|--project-tier\|--target-tier' | cut -d: -f2 | tr '\n' ' ')
case "$order" in
    "-DPROJECT_TIER -DTARGET_TIER"*"-Wl,--project-tier -Wl,--target-tier"*) ;;
    *) echo "check-target: FAIL — project-tier flags must precede the target's; got: $order" >&2
       exit 1 ;;
esac

# 10. OUTPUT AXIS — the artifact kind is its own single-select group rather than a `--shared` boolean plus
#     "bare metal implies object". STATIC is new capability (kama could not produce a `.a` at all), and
#     OBJECT on a HOSTED target proves object output is no longer welded to bare metal.
lib="$tmp/lib"
mkdir -p "$lib"
cp "$FIXTURE" "$lib/mathlib.kama"
"$KAMA" build "$lib/mathlib.kama" --select OUTPUT=STATIC >/dev/null 2>"$tmp/static.err" || {
    echo "check-target: FAIL — OUTPUT=STATIC did not build:" >&2; sed 's/^/  /' "$tmp/static.err" >&2; exit 1; }
if [ ! -f "$lib/libmathlib.a" ]; then
    echo "check-target: FAIL — OUTPUT=STATIC did not produce lib<name>.a" >&2
    exit 1
fi
# a real archive with a symbol table, not an empty or truncated file
if ! nm "$lib/libmathlib.a" 2>/dev/null | grep -q "kama_main"; then
    echo "check-target: FAIL — the static library holds no kama_main symbol" >&2
    exit 1
fi
"$KAMA" build "$lib/mathlib.kama" --select OUTPUT=OBJECT -o "$lib/m.o" >/dev/null 2>"$tmp/obj.err" || {
    echo "check-target: FAIL — OUTPUT=OBJECT on a hosted target did not build:" >&2
    sed 's/^/  /' "$tmp/obj.err" >&2; exit 1; }
if [ ! -s "$lib/m.o" ]; then
    echo "check-target: FAIL — OUTPUT=OBJECT produced no object on a hosted target" >&2
    exit 1
fi
# --shared remains sugar for OUTPUT=SHARED, defaulting its name to the target's convention
"$KAMA" build "$lib/mathlib.kama" --shared >/dev/null 2>&1
if [ ! -f "$lib/mathlib.dylib" ] && [ ! -f "$lib/mathlib.so" ] && [ ! -f "$lib/mathlib.dll" ]; then
    echo "check-target: FAIL — --shared produced no shared library" >&2
    exit 1
fi
# and an EXE is still an EXE
"$KAMA" build "$lib/mathlib.kama" -o "$lib/exe" >/dev/null 2>&1
if "$lib/exe"; then rc=0; else rc=$?; fi
if [ "$rc" != 42 ]; then
    echo "check-target: FAIL — the default EXE build returned $rc, expected 42" >&2
    exit 1
fi

# ---- the out/ layout ---------------------------------------------------------------------------------
# A project's build output collects under one root instead of scattering through the source tree, scoped
# by TRIPLE and BUILD TYPE because both vary independently and a collision between them is SILENT — you
# get yesterday's binary and no diagnostic. Belongs in this guard because the scoping IS the target axis.
od="$tmp/outdir"; mkdir -p "$od/src"
printf 'fn uint8 main() { return 9; }\n' > "$od/src/app.kama"
printf '{ "name": "od", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }\n' > "$od/kama.json"

( cd "$od" && "$KAMA" build kama.json ) >/dev/null 2>"$tmp/od1.err" || {
    echo "check-target: FAIL — project build failed:" >&2; sed 's/^/  /' "$tmp/od1.err" >&2; exit 1; }
HOSTTRIPLE=$(ls "$od/out")
# ⚠️ The binary is `od` — the project's NAME — not `app`, the entry file's stem. This guard asserted
# `app` until 0.9.127, which was the bug rather than the contract: the default output used to take the
# stem of the alphabetically first SOURCE file, so adding a file that sorted earlier silently renamed
# the shipped executable. The subject here is the out/ layout (triple + build type), and the binary's
# name is incidental to it — but a guard that encodes the old name would re-assert the bug.
[ -x "$od/out/$HOSTTRIPLE/debug/od" ] || {
    echo "check-target: FAIL — no binary at out/$HOSTTRIPLE/debug/od; tree was:" >&2
    find "$od/out" -type f | sed 's/^/  /' >&2; exit 1; }

# The source tree must be untouched — no stray binary, no generated .c beside the source. This is the
# assertion that keeps a .gitignore three lines long instead of thirty.
stray=$(find "$od/src" -type f ! -name '*.kama' | head -5)
[ -z "$stray" ] || { echo "check-target: FAIL — build left artifacts in src/:" >&2
                     echo "$stray" | sed 's/^/  /' >&2; exit 1; }

# debug and release coexist rather than overwrite
( cd "$od" && "$KAMA" build kama.json --release ) >/dev/null 2>&1
[ -x "$od/out/$HOSTTRIPLE/release/od" ] && [ -x "$od/out/$HOSTTRIPLE/debug/od" ] || {
    echo "check-target: FAIL — a release build did not coexist with the debug one" >&2; exit 1; }

# the manifest's `out` key relocates the root
printf '{ "name": "od", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "out": "artifacts", "modules": { ".": { "visibility": "internal" } } }\n' > "$od/kama.json"
( cd "$od" && "$KAMA" build kama.json ) >/dev/null 2>&1
[ -x "$od/artifacts/$HOSTTRIPLE/debug/od" ] || {
    echo "check-target: FAIL — the manifest \"out\" key did not relocate the output root" >&2; exit 1; }

# -o still wins over both
( cd "$od" && "$KAMA" build kama.json -o chosen ) >/dev/null 2>&1
[ -x "$od/chosen" ] || { echo "check-target: FAIL — -o no longer wins over the out root" >&2; exit 1; }

# A LOOSE .kama with no manifest is NOT a project and keeps landing beside itself — `kama build hello.kama`
# -> ./hello is the documented first experience, and one file is not a project.
loose="$tmp/loose"; mkdir -p "$loose"
printf 'fn uint8 main() { return 9; }\n' > "$loose/hello.kama"
( cd "$loose" && "$KAMA" build hello.kama ) >/dev/null 2>&1
[ -x "$loose/hello" ] && [ ! -d "$loose/out" ] || {
    echo "check-target: FAIL — a manifest-less build changed behavior (expected ./hello, no out/)" >&2; exit 1; }
# ...and still leaves no generated .c behind it
[ ! -f "$loose/hello.c" ] || { echo "check-target: FAIL — a manifest-less build left hello.c behind" >&2; exit 1; }

# An API one OS lacks is ABSENT there, not a run-time error (KR-104, the maintainer's rule): `UnixDatagram` —
# Windows' AF_UNIX is stream-only — and `UnixAddr.fromAbstract` — only Linux has the abstract namespace — are
# refused by the build for a target that lacks them, and the same source builds for every target that has them.
# No host can check this for the others by running a fixture, which is why it is here: the stubbed `--cc echo`
# build needs no toolchain for the target.
absent="$tmp/absent"; mkdir -p "$absent"
printf 'import { std::net::UnixDatagram };\nfn uint8 main() { return match (UnixDatagram.unbound()) { case Ok(value: d): 0; case Err(error: e): 1; }; }\n' > "$absent/dgram.kama"
printf 'import { std::net::UnixAddr };\nfn uint8 main() { return match (UnixAddr.fromAbstract(name: "n")) { case Ok(value: a): 0; case Err(error: e): 1; }; }\n' > "$absent/abstract.kama"
absentBuild() {   # absentBuild <program> <target> — succeeds iff the program builds for that target
    "$KAMA" build --release --cc "echo" "$absent/$1.kama" --target "$2" -o "$tmp/absent_out" >"$tmp/absent.out" 2>&1
}
for t in LINUX MACOS; do
    absentBuild dgram "$t" || { echo "check-target: FAIL — UnixDatagram was refused for $t, which has it" >&2
                                sed 's/^/    /' "$tmp/absent.out" >&2; exit 1; }
done
if absentBuild dgram WINDOWS; then
    echo "check-target: FAIL — UnixDatagram built for WINDOWS, whose AF_UNIX has no datagrams" >&2; exit 1
fi
grep -q "not available in this build configuration" "$tmp/absent.out" || {
    echo "check-target: FAIL — UnixDatagram on WINDOWS was refused, but not by its @compileFor gate:" >&2
    sed 's/^/    /' "$tmp/absent.out" >&2; exit 1; }
absentBuild abstract LINUX || { echo "check-target: FAIL — UnixAddr.fromAbstract was refused for LINUX" >&2
                                sed 's/^/    /' "$tmp/absent.out" >&2; exit 1; }
for t in MACOS WINDOWS; do
    if absentBuild abstract "$t"; then
        echo "check-target: FAIL — UnixAddr.fromAbstract built for $t, which has no abstract namespace" >&2; exit 1
    fi
done

echo "check-target: PASS (link/compile flags follow the selected target, not the host: winsock, section GC,
  a Windows runtime linked statically so the .exe ships (with --dynamic-runtime / a target \"runtime\" key to opt out),
  shared-library extension, freestanding keyed on os=none rather than a target name; an API one OS lacks
  (UnixDatagram on Windows, abstract names off Linux) is refused for that target and builds for the others; cross builds refuse
  without a toolchain, transpile always works, zig cc gets -target, kama.json target specs apply;
  a declared default target applies and loses to --target;
  OUTPUT selects exe/shared/static/object, incl. static archives and hosted object output;
  a project's artifacts collect under out/<triple>/<type>/ leaving src/ clean, \"out\" relocates it, -o wins,
  and a manifest-less build still lands beside its source)"
