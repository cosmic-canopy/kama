#!/bin/bash
# kama end-to-end test harness.
#
# Each fixture is a .kama file under tests/ with a matching .expect file whose
# single line is the expected process exit code. We transpile, compile, run, and
# compare the exit code.
#
# A multi-file fixture is a directory tests/<name>.d/ containing several .kama
# files plus one .expect; all its .kama are built together (the module system).
set -u

ROOT="."                        # run_tests.sh already assumes cwd == repo root
. tools/kama-bin.sh             # sets $KAMA — this platform's build, else the root ./kama symlink
case "$KAMA" in /*) ;; *) KAMA="$PWD/${KAMA#./}" ;; esac   # a browser fixture runs `kama run` in its own directory
# Overridable so THIS HARNESS can be pointed at a chosen fixture set.
TESTS_DIR="${KAMA_TESTS_DIR:-tests}"
TESTS_ABS="$(cd "$TESTS_DIR" && pwd)"   # every fixture RUNS in its own directory, so a path it is handed is absolute
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# `./run_tests.sh name…` runs only the fixtures named, through every phase and every check below — which is
# what `./dev fixture` IS (KR-98). It used to be a second, smaller harness in `dev`: no warning gate, no
# watchdog, no xfail positions, no `.d` fixtures, the worktree as every fixture's working directory — so the
# rung the repo tells everyone to iterate with passed fixtures this suite then failed. A name is spelled as
# the suite spells it (`comparable`, `generic_dtor_static.d`, `xfail/dup_fn`, `trap/neg_min`); `tests/…` and a
# trailing `.kama` or `/` are accepted, and a bare name takes both a `.kama` and a `.d` of that name.
ONLY=" "
for a in "$@"; do
    a="${a#./}"; a="${a#"$TESTS_DIR"/}"; a="${a%/}"; a="${a%.kama}"
    if [ -e "$TESTS_DIR/$a.kama" ] || [ -d "$TESTS_DIR/$a.d" ] || { [ "${a%.d}" != "$a" ] && [ -d "$TESTS_DIR/$a" ]; }; then
        ONLY="$ONLY$a "
    else
        echo "MISSING $a (no $TESTS_DIR/$a.kama and no $TESTS_DIR/${a%.d}.d)"; exit 1
    fi
done
selected() {   # selected <fixture path> — is it in this run?
    [ "$ONLY" = " " ] && return 0
    local id="${1#"$TESTS_DIR"/}"; id="${id%.kama}"
    case "$ONLY" in *" $id "*|*" ${id%.d} "*) return 0 ;; esac
    return 1
}

pass=0
fail=0

# Report-only timing (never gates pass/fail): each fixture records its build+run wall-clock in ms so we can
# watch the suite's cost trend as fixtures grow. `$EPOCHREALTIME` (bash 5, on the container + brew-bash) is
# microseconds, and absent on macOS's bash 3.2 — see HAVE_MS below. Per-fixture wall-clock is NOISY under the
# parallel fan-out (cores are saturated), so treat the slowest-N as a trend signal, not a per-fixture budget.
now_ms() { local e="${EPOCHREALTIME:-0.0}"; echo $(( ${e%.*} * 1000 + 10#${e#*.} / 1000 )); }
suite_start=$(now_ms)

# `$EPOCHREALTIME` is bash 5. macOS ships bash 3.2, where now_ms() returns 0 for everything — so
# `suite_ms` was 0, the whole timing summary was skipped, and the host leg reported no timings at all
# while the container leg reported them fine. That is the wrong way round: the host is where a developer
# actually watches the clock.
#
# Phase timing needs only whole seconds, and `date +%s` has those everywhere, so phases are always
# reported. Per-fixture slowest-N still needs sub-second resolution and stays bash-5-only, with a note
# saying so rather than silently printing nothing.
HAVE_MS=1; [ -z "${EPOCHREALTIME:-}" ] && HAVE_MS=0
phase_start() { PHASE_T0=$(date +%s); PHASE_NAME="$1"; }
phase_end() { printf 'phase: %-22s %4ds\n' "$PHASE_NAME" "$(( $(date +%s) - PHASE_T0 ))"; }
suite_start_s=$(date +%s)

# Parallelism: each single-file fixture builds+runs independently into its own $TMP/$name.* files, so the
# main loop fans out across cores (the dominant cost is one clang invocation per fixture). Override with
# KAMA_JOBS. Results are collected per fixture then tallied in fixture order for stable output.
NCPU="${KAMA_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

# ...and `kama build` must NOT also fan out. `-j` (KAMA_BUILD_JOBS) compiles a program's translation
# units concurrently, which is ~2x for a developer building one program on an idle machine — but this
# loop already saturates every core with one fixture per core, so per-TU splitting here only adds
# processes and costs CPU (a cold per-TU compile is ~30-40% more work than one invocation over the same
# sources). j=1 is also *today's exact command*, so the suite keeps covering the path everyone ships on.
# Overridable, deliberately: `KAMA_BUILD_JOBS=4 ./dev test` is the A/B that justifies this line.
export KAMA_BUILD_JOBS="${KAMA_BUILD_JOBS:-1}"

# Opt-in memory-safety pass: KAMA_SAN=1 builds every positive (and multi-file) fixture with
# ASan + UBSan and runs it, so a use-after-free / overflow / leak / UB fails the suite. Native
# only; xfail fixtures never link so they're unaffected. Requires the compiler-rt runtime in the
# image (Dockerfile: libclang-rt-*-dev). A halted sanitizer run exits nonzero -> reported as FAIL.
SAN_FLAGS=()
if [ "${KAMA_SAN:-0}" != "0" ]; then
    # -fno-sanitize=function: vtable / interface / BindableFunctionPtr dispatch stores each slot as
    # `Ret (*)(void* self, ...)` and calls the concrete `Ret C__m(C* self, ...)` through it. That
    # type-erased self is ABI-identical (how essentially all C OO dispatch works), but UBSan's
    # `function` sub-check enforces exact function-pointer type identity and would flag it. All other
    # UBSan checks (integer overflow, null, bounds, alignment, …) and ASan stay on.
    # -DKAMA_ALLOC_CHECK: the allocation funnel records each block's layout and panics when a release passes a
    # different one (kama_runtime.h) — so this leg also proves every free hands back its exact size and alignment.
    SAN_FLAGS=(--cc "clang -fsanitize=address,undefined -fno-sanitize=function -fno-omit-frame-pointer -g -DKAMA_ALLOC_CHECK")
    export ASAN_OPTIONS="detect_leaks=1:halt_on_error=1"
    export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1"
    echo "(sanitizer mode: ASan + UBSan on native positive fixtures)"
fi

# Opt-in data-race pass: KAMA_TSAN=1 builds every positive (and multi-file) fixture with ThreadSanitizer
# and runs it, so a data race across `isolate`s fails the suite — the shared-nothing check for the M2
# concurrency seam (a multi-isolate fixture must stay TSan-clean). Native only; mutually exclusive with
# KAMA_SAN (one -fsanitize set at a time) and KAMA_WASM (wasm has no pthreads). xfail fixtures never link.
#
# ⚠️ What it cannot see (KR-722): TSan reports a race only while the EARLIER access is still in its thread's trace,
# a ring of a few million events. A loop that never synchronizes traces a repeated access once, and every call it
# makes is traced each pass, so a race behind a call-heavy loop is dropped once the loop has run long enough, without
# a word. At -O0 every checked `+` and every `xs[i]` is a call, and through 0.9.1338 this leg built there: a race 2 ms
# into such a loop was reported 0 times in 10. Hence `--debug-optimize '*'`, every unit at the release level with
# kama's checks kept (they are emitted C, not -O), and history_size=7, TSan's longest trace, as Chromium's defaults
# set. A loop calling what the optimizer does not inline is still exposed; kama's own rules are the guarantee, this
# is the backstop. The leg proves itself armed before any fixture runs: tests/tsan/armed_race.kama is that race, and
# the leg fails unless TSan reports it.
if [ "${KAMA_TSAN:-0}" != "0" ]; then
    if [ "${KAMA_SAN:-0}" != "0" ] || [ "${KAMA_MSAN:-0}" != "0" ] || [ "${KAMA_WASM:-0}" != "0" ]; then
        echo "error: KAMA_TSAN is mutually exclusive with KAMA_SAN, KAMA_MSAN and KAMA_WASM" >&2; exit 2
    fi
    SAN_FLAGS=(--cc "clang -fsanitize=thread -fno-omit-frame-pointer -g" --debug-optimize '*')
    export TSAN_OPTIONS="halt_on_error=1 history_size=7"
    "$KAMA" build "$TESTS_DIR/tsan/armed_race.kama" "${SAN_FLAGS[@]}" -o "$TMP/tsan_armed" > "$TMP/tsan_armed.log" 2>&1 \
        || { echo "FAIL tsan: the arming probe did not build"; sed 's/^/  /' "$TMP/tsan_armed.log" | head -5; exit 1; }
    "$TMP/tsan_armed" > /dev/null 2> "$TMP/tsan_armed.err" || true
    grep -q 'WARNING: ThreadSanitizer: data race' "$TMP/tsan_armed.err" \
        || { echo "FAIL tsan: the leg is not armed — ThreadSanitizer reported no race in $TESTS_DIR/tsan/armed_race.kama"; exit 1; }
    echo "(thread-sanitizer mode: TSan on native positive fixtures, every unit optimized, armed: the probe's race was reported)"
fi

# Opt-in uninitialized-read pass: KAMA_MSAN=1 builds every positive (and multi-file) fixture with
# MemorySanitizer + origin tracking and runs it, so a read of uninitialized memory fails the suite.
# This is the regression floor for `slot` (uninitialized storage) — the one construct in the language
# whose whole purpose is memory the compiler has NOT initialized, and the one risk surface that both
# ASan and the wasm leg are blind to. Native only; mutually exclusive with the other -fsanitize sets
# and with KAMA_WASM. xfail fixtures never link, so they're unaffected.
#
# ⚠️ The usual MSan blocker — needing an instrumented libc++, or every reachable library rebuilt —
# does NOT apply here: an emitted kama program is C, and `kama build` compiles every one of its
# translation units (the runtime headers included) with exactly these flags. Probed 2026-08-29 in the
# container on clang 18.1.3: MSan verified armed, then 52 fixtures built and ran clean, including the
# slot/spawn/channel/isolate/parallel slice most likely to trip on uninstrumented pthread internals.
#
# So EXPECT THIS LEG GREEN. That is the point and also the hazard: a green run here proves the floor
# is in place, not that a bug was found, and only once the leg is shown to see such a read. It proves itself
# armed before any fixture runs: tests/msan/armed_slot.kama reads a `slot` nothing wrote, and the leg fails
# unless MSan reports it (KR-732). Through 0.9.1344 no probe existed, so a green run was evidence of nothing.
if [ "${KAMA_MSAN:-0}" != "0" ]; then
    if [ "${KAMA_SAN:-0}" != "0" ] || [ "${KAMA_TSAN:-0}" != "0" ] || [ "${KAMA_WASM:-0}" != "0" ]; then
        echo "error: KAMA_MSAN is mutually exclusive with KAMA_SAN, KAMA_TSAN and KAMA_WASM" >&2; exit 2
    fi
    SAN_FLAGS=(--cc "clang -fsanitize=memory -fsanitize-memory-track-origins=2 -fno-omit-frame-pointer -g")
    export MSAN_OPTIONS="halt_on_error=1"
    # A longer cap than the other legs' 120 s, unless the caller set one: MSan and its origins run the byte-at-a-time
    # fixtures 3 times as long as ASan does, and CI's runner 2 to 4 times as long again as WSL. On the leg's first run
    # there (CI #692) the cap killed archive_tar_flips and the three compress_*_write fixtures while they were still
    # running; WSL's 84 s for the slowest makes about 300 s there. Without origins it would still pass 120.
    : "${KAMA_FIXTURE_TIMEOUT:=600}"
    "$KAMA" build "$TESTS_DIR/msan/armed_slot.kama" "${SAN_FLAGS[@]}" -o "$TMP/msan_armed" > "$TMP/msan_armed.log" 2>&1 \
        || { echo "FAIL msan: the arming probe did not build"; sed 's/^/  /' "$TMP/msan_armed.log" | head -5; exit 1; }
    "$TMP/msan_armed" > /dev/null 2> "$TMP/msan_armed.err" || true
    grep -q 'WARNING: MemorySanitizer: use-of-uninitialized-value' "$TMP/msan_armed.err" \
        || { echo "FAIL msan: the leg is not armed — MemorySanitizer reported no read in $TESTS_DIR/msan/armed_slot.kama"; exit 1; }
    echo "(memory-sanitizer mode: MSan + origins on native positive fixtures, armed: the probe's read was reported)"
fi

# Opt-in wasm pass: KAMA_WASM=1 builds every positive (and multi-file) fixture to wasm via emcc and runs
# it under node, comparing the SAME .expect exit code — so a codegen/runtime divergence on the wasm target
# (or an emcc-integration regression like the source-map load break) fails the suite, not just the single
# CI smoke fixture. Mutually exclusive with KAMA_SAN. xfail fixtures never build, so they're unaffected.
WASM=0
if [ "${KAMA_WASM:-0}" != "0" ]; then
    WASM=1
    echo "(wasm mode: build every positive fixture to wasm + run under node)"
fi

# Opt-in Android pass (KR-280): KAMA_ANDROID=1 builds every positive (and multi-file) fixture for an Android triple,
# KAMA_ANDROID_TARGET (default: the device's own CPU at API 29, so aarch64 on a Quest and x86_64 on the SDK's emulator),
# with the NDK kama finds itself, and runs it on the device adb sees (ANDROID_SERIAL picks one), each in a directory
# of its own under /data/local/tmp, as a native run gets one here. The device's `timeout` bounds a run: the watchdog
# here would only kill adb. A fixture that makes a socket file or a FIFO runs as a debuggable app the leg installs,
# through `run-as` (KR-353), which packaging needs the SDK's build-tools, android-34 and a JDK for, as any app's does.
# Mutually exclusive with the sanitizers and with KAMA_WASM.
ANDROID=0; ADEV=""; ATARGET=(); ANDROID_ENV=""; AHOST=""
if [ "${KAMA_ANDROID:-0}" != "0" ]; then
    if [ ${#SAN_FLAGS[@]} -gt 0 ] || [ "$WASM" = 1 ]; then
        echo "error: KAMA_ANDROID is mutually exclusive with the sanitizers and KAMA_WASM" >&2; exit 2
    fi
    ANDROID=1
    # adb from the SDK kama finds the NDK in (docs/targets.md): $ANDROID_HOME, else Android Studio's default; else PATH.
    up=""; [ -n "${USERPROFILE:-}" ] && command -v cygpath >/dev/null 2>&1 && up="$(cygpath -u "$USERPROFILE")"
    ADB=""
    for sdk in "${ANDROID_HOME:-}" "${up:+$up/AppData/Local/Android/sdk}" "$HOME/Library/Android/sdk" "$HOME/Android/Sdk"; do
        [ -n "$sdk" ] || continue
        for a in "$sdk/platform-tools/adb" "$sdk/platform-tools/adb.exe"; do [ -x "$a" ] && { ADB="$a"; break 2; }; done
    done
    [ -n "$ADB" ] || ADB="$(command -v adb || true)"
    [ -n "$ADB" ] || { echo "error: KAMA_ANDROID needs adb (the SDK's platform-tools)" >&2; exit 2; }
    # msys2 would rewrite /data/local/tmp/… for a native adb.exe. And adb is handed a TMP of its own: a server it
    # starts lives on after this run, writing its log into $TMP, so this run's $TMP could never be removed.
    adb_() { MSYS2_ARG_CONV_EXCL='*' TMP="${TMPDIR:-/tmp}" TEMP="${TMPDIR:-/tmp}" "$ADB" "$@"; }
    adb_ start-server >/dev/null 2>&1
    for _ in 1 2 3 4 5; do [ "$(adb_ get-state 2>/dev/null)" = device ] && break; sleep 1; done   # a new server finds the emulator in a moment
    if [ "$(adb_ get-state 2>/dev/null)" != device ]; then
        echo "error: KAMA_ANDROID: adb sees no device — boot an emulator (emulator -avd <name> -no-window) or attach" \
             "one, and pick one of several with ANDROID_SERIAL" >&2; exit 2
    fi
    # The emulator runs aarch64 only through its ARM translator, under which proc_detach_dtor, proc_fiber_pipe and
    # proc_open_file_limit fail and pass as x86_64 (measured 2026-11-03), so a translated run is asked for by name.
    if [ -z "${KAMA_ANDROID_TARGET:-}" ]; then
        case "$(adb_ shell getprop ro.product.cpu.abi | tr -d '\r')" in
            arm64-v8a) KAMA_ANDROID_TARGET=aarch64-linux-android29 ;;
            x86_64)    KAMA_ANDROID_TARGET=x86_64-linux-android29 ;;
            *) echo "error: KAMA_ANDROID: the device is neither arm64-v8a nor x86_64; name a triple in KAMA_ANDROID_TARGET" >&2
               exit 2 ;;
        esac
    fi
    ATARGET=(--target "$KAMA_ANDROID_TARGET")
    ADEV="/data/local/tmp/kama-tests-$$"
    adb_ shell "rm -rf $ADEV && mkdir -p $ADEV" || exit 2
    echo "(android mode: build every positive fixture for ${ATARGET[1]} + run on $(adb_ get-serialno))"
fi

# Opt-in iOS pass (KR-281 decision 11): KAMA_IOS=1 builds every positive (and multi-file) fixture for the simulator,
# KAMA_IOS_TARGET (default: the Mac's own CPU, aarch64-ios17.0-simulator on Apple silicon), and runs it on a simulator
# the leg makes for the run and deletes after, so a developer's own simulators are never touched: an iPhone of the newest
# iOS runtime (of two of one version, the one for every device, not a runtime made for one new phone). A plain fixture
# runs under `simctl spawn`, through `cdexec`, a helper built for the simulator that enters the fixture's directory
# first: simctl starts every child in the simulator's data directory, and macOS's /bin/sh, a protected binary, cannot
# do it, since its exec drops the DYLD_ variables a simulator program needs (measured). The program sees only the
# environment passed as SIMCTL_CHILD_ variables. An app fixture (`"kind": "app"`) runs through `kama run` on that
# simulator, as Android's leg runs one. Mutually exclusive with the sanitizers, KAMA_WASM and KAMA_ANDROID.
IOS=0; IDEV=""
if [ "${KAMA_IOS:-0}" != "0" ]; then
    if [ ${#SAN_FLAGS[@]} -gt 0 ] || [ "$WASM" = 1 ] || [ "$ANDROID" = 1 ]; then
        echo "error: KAMA_IOS is mutually exclusive with the sanitizers, KAMA_WASM and KAMA_ANDROID" >&2; exit 2
    fi
    [ "$(uname -s)" = Darwin ] && xcrun simctl help >/dev/null 2>&1 \
        || { echo "error: KAMA_IOS needs a Mac with Xcode, whose simctl runs the simulator" >&2; exit 2; }
    IOS=1
    if [ -z "${KAMA_IOS_TARGET:-}" ]; then
        case "$(uname -m)" in arm64) KAMA_IOS_TARGET=aarch64-ios17.0-simulator ;; *) KAMA_IOS_TARGET=x86_64-ios17.0-simulator ;; esac
    fi
    ATARGET=(--target "$KAMA_IOS_TARGET")
    read -r IRT IDT < <(xcrun simctl list runtimes -j | /usr/bin/python3 -c '
import json, sys
rs = [r for r in json.load(sys.stdin)["runtimes"] if r.get("platform") == "iOS" and r.get("isAvailable")]
rs.sort(key=lambda r: (tuple(int(x) for x in r["version"].split(".")), len(r.get("supportedDeviceTypes", []))))
phones = [d["identifier"] for d in (rs[-1]["supportedDeviceTypes"] if rs else []) if d.get("productFamily") == "iPhone"]
print(rs[-1]["identifier"] if rs else "", phones[-1] if phones else "")')
    [ -n "$IRT" ] && [ -n "$IDT" ] || { echo "error: KAMA_IOS: Xcode has no iOS simulator runtime (Xcode > Settings > Components)" >&2; exit 2; }
    IDEV=$(xcrun simctl create "kama-tests-$$" "$IDT" "$IRT") || { echo "error: KAMA_IOS: simctl could not create a simulator" >&2; exit 2; }
    xcrun simctl bootstatus "$IDEV" -b >/dev/null 2>&1 || { echo "error: KAMA_IOS: the simulator $IDEV did not boot" >&2; xcrun simctl delete "$IDEV"; exit 2; }
    printf '#include <stdio.h>\n#include <unistd.h>\nint main(int argc, char** argv) {\n    if (argc < 3 || chdir(argv[1]) != 0) { perror("cdexec"); return 125; }\n    execv(argv[2], argv + 2);\n    perror("cdexec");\n    return 125;\n}\n' >"$TMP/cdexec.c"
    case "$KAMA_IOS_TARGET" in x86_64-*) iarch=x86_64 ;; *) iarch=arm64 ;; esac
    xcrun --sdk iphonesimulator clang -target "$iarch-apple-ios17.0-simulator" -o "$TMP/cdexec" "$TMP/cdexec.c" \
        || { echo "error: KAMA_IOS: the simulator's clang could not build the leg's helper" >&2; xcrun simctl delete "$IDEV"; exit 2; }
    echo "(ios mode: build every positive fixture for ${ATARGET[1]} + run on the simulator kama-tests-$$, $IDEV)"
fi

# Opt-in MSVC-ABI pass (KR-462 decision 10): KAMA_MSVC=1 builds every positive (and multi-file) fixture, the trap
# fixtures and the procutil helper for KAMA_MSVC_TARGET (default: the host's arch on `windows-msvc`), with the Visual
# Studio toolset kama finds itself, and runs each here, as the native leg runs its own: the host runs both Windows ABIs.
# Windows hosts only. Mutually exclusive with the sanitizers, KAMA_WASM, KAMA_ANDROID and KAMA_IOS.
MSVC=0
if [ "${KAMA_MSVC:-0}" != "0" ]; then
    if [ ${#SAN_FLAGS[@]} -gt 0 ] || [ "$WASM" = 1 ] || [ "$ANDROID" = 1 ] || [ "$IOS" = 1 ]; then
        echo "error: KAMA_MSVC is mutually exclusive with the sanitizers, KAMA_WASM, KAMA_ANDROID and KAMA_IOS" >&2; exit 2
    fi
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) ;;
        *) echo "error: KAMA_MSVC needs a Windows host with Visual Studio's Build Tools, which build the MSVC ABI" >&2; exit 2 ;;
    esac
    MSVC=1
    ATARGET=(--target "${KAMA_MSVC_TARGET:-$(uname -m)-windows-msvc}")
    echo "(msvc mode: build every positive fixture for ${ATARGET[1]} + run it here)"
fi

# (There used to be a `wait -n` capability probe here, for a gate that polled. The gate is a fifo token
# semaphore now — see `spawn` below — which blocks on a `read` and needs no probe. Worth remembering why
# the probe had to sit exactly here if one is ever reintroduced: `wait -n` waits for the NEXT job to
# finish, so with any live background job it BLOCKS, and the wasm leg starts helper servers below that
# never exit. Probed after them, it hung the whole leg forever — `./dev test wasm` printed its banner and
# sat there, between 69c1123 and its fix.)

# Servers for the wasm net::web E2E fixtures, started once for the wasm leg and torn down on exit.
# net_ws_loopback -> a Node WebSocket echo server (Node built-ins only). net_rtc_signaling -> a Node WebRTC signaling
# relay. net_wt_loopback -> an aioquic HTTP/3 WebTransport echo server, where python3 has aioquic; its self-signed
# certificate's hash is captured and handed to the fixture as its argument, so the browser accepts the certificate.
WS_ECHO_PID=""; WT_ECHO_PID=""; SIG_RELAY_PID=""; WT_CERT_HASH=""
if [ "$WASM" = 1 ] && [ -f "$TESTS_DIR/support/ws_echo.js" ]; then
    node "$TESTS_DIR/support/ws_echo.js" 47670 >/dev/null 2>&1 &
    WS_ECHO_PID=$!
fi
if [ "$WASM" = 1 ] && [ -f "$TESTS_DIR/support/sig_relay.js" ]; then
    node "$TESTS_DIR/support/sig_relay.js" 47690 >/dev/null 2>&1 &   # WebRTC signaling relay (net_rtc_signaling)
    SIG_RELAY_PID=$!
fi
if [ "$WASM" = 1 ] && [ -f "$TESTS_DIR/support/wt_echo.py" ] && python3 -c 'import aioquic' >/dev/null 2>&1; then
    python3 "$TESTS_DIR/support/wt_echo.py" 47680 >"$TMP/wt_echo.out" 2>/dev/null &
    WT_ECHO_PID=$!
    for _ in $(seq 1 50); do
        WT_CERT_HASH="$(awk '/CERTHASH/{print $2; exit}' "$TMP/wt_echo.out" 2>/dev/null)"
        [ -n "$WT_CERT_HASH" ] && break
        sleep 0.1
    done
fi
[ "$WASM" = 1 ] && sleep 0.3
trap '[ -n "$WS_ECHO_PID" ] && kill "$WS_ECHO_PID" 2>/dev/null; [ -n "$WT_ECHO_PID" ] && kill "$WT_ECHO_PID" 2>/dev/null; [ -n "$SIG_RELAY_PID" ] && kill "$SIG_RELAY_PID" 2>/dev/null; [ -n "$ADEV" ] && adb_ shell "rm -rf $ADEV" >/dev/null 2>&1; [ -n "$AHOST" ] && adb_ uninstall "$AHOST" >/dev/null 2>&1; [ -n "$IDEV" ] && { xcrun simctl shutdown "$IDEV"; xcrun simctl delete "$IDEV"; } >/dev/null 2>&1; rm -rf "$TMP"' EXIT

# The concurrency gate: a TOKEN SEMAPHORE over a fifo. `spawn` takes a token before forking and the job
# hands it back as its last act, so the pool is exactly $NCPU wide.
#
# It reads as more machinery than the `while [ $(jobs -rp | wc -l) -ge CAP ]` count it replaced, and it
# is strictly less work. That loop ran in the PARENT, on the serial path that launches every fixture, and
# each turn of it cost a subshell + a `wc` — and on macOS (bash 3.2, no `wait -n`) it then slept 20 ms, so
# a phase of 597 fixtures could spend ~12 s doing nothing but waiting to notice a free slot. `read` on a
# fifo blocks until a token is actually there, waking immediately, forking nothing.
#
# History worth keeping, because both of these FAILED OPEN — the suite still passed, it just stopped
# throttling, and neither is possible in this shape:
#
#   1. `wait -n` is bash 4.3+; on macOS's bash 3.2 it exits 2 immediately, so the original
#      `wait -n || break` let every job through. Measured: 8 jobs against a cap of 2 left 8 running, i.e.
#      the host leg forked ~1800 concurrent jobs onto 10 cores and thrashed instead of compiling.
#   2. Even on bash 5, `wait -n` returns the FINISHED JOB'S status, so one failing fixture tripped
#      `|| break` and punched a hole in the cap for the rest of the phase.
#
# The long-lived helper servers (ws/wt echo, signal relay) no longer need budgeting for: they are not
# spawned through `spawn`, so they hold no token, and the fan-out gets its full $NCPU on every leg. That
# is what the old JOB_CAP fudge existed to patch up.
#
# A job killed outright would never return its token and the pool would narrow by one. Nothing kills
# these (the trap fixtures are a separate serial leg, and a crashing fixture BINARY is captured by the
# subshell, which still returns its token), and the failure mode is "slower", never "wrong".
#
# Tokens are taken from fd 9 and handed back on fd 8. On Linux and macOS both are one kernel fifo. Under
# msys2 a fifo is Cygwin's emulation of one (a reader count in shared memory, and a thread in every
# process that holds it), and every process the suite starts held this one. On CI's Windows leg the
# suite printed its summary and then never exited, three runs in a row (KR-382): its bash had no
# children left, a KILL did not end it, and /proc could not read it, which is Cygwin's exit holding its
# process lock while it closes every fd. Cygwin's fifo close has two waits with no end: the owner waits
# for another reader to take over while the shared count says one is left, which a holder that died
# without closing leaves forever; and the owner's listening thread waits on a connection it has to make
# itself before it can stop. So there the channel is a pipe, relayed by a `cat` coprocess: a pipe closes
# without waiting on anything. (`coproc cmd`, the simple form, because macOS's bash 3.2 has no coproc
# and must still parse the line it never runs.)
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
        coproc cat 2>/dev/null
        exec 9<&"${COPROC[0]}" 8>&"${COPROC[1]}" ;;
    *)  SEM="$TMP/sem.fifo"
        mkfifo "$SEM"
        exec 9<>"$SEM" 8>&9 ;;                   # read-write, so it never sees EOF and never blocks on open
esac
_i=0; while [ "$_i" -lt "$NCPU" ]; do printf '\n' >&8; _i=$((_i+1)); done

# spawn <fn> [args…] — block for a slot, run the job in the background, release the slot when it ends.
# $! is shell-global, so a caller can still collect the pid straight after calling this.
spawn() {
    read -r -u 9 _tok
    { "$@"; printf '\n' >&8; } &
}

# Build one fixture: $1 = output base path, $2… = source .kama file(s). Honors the active mode.
# A clean build means NO WARNINGS, from kama or from the C compiler. An exit-code suite is blind to them,
# which is how a `static inline` that was declared in the shared header but defined only in one translation
# unit, a `void**` passed where `uint8_t**` was declared, and 72 spurious shift-count warnings all sat in the
# corpus unnoticed. Warnings are the C compiler telling us the emitter is generating something it does not
# believe; treat that as a failure while the tree is clean. It holds for every build this harness makes, a
# single file, a `.d` project, a trap fixture or the procutil helper (the `.d` and trap legs had no gate,
# so a project's C warnings, the emitter generating something the C compiler does not believe, passed —
# KR-98). `warned <errfile> <label>` prints the FAIL and up to five warning lines, and succeeds, if it warned.
warned() {
    grep -qi 'warning' "$1" 2>/dev/null || return 1
    echo "FAIL $2 (built, but with warnings)"; grep -i 'warning' "$1" | head -5
}

build_one() {
    local out="$1"; shift
    if [ "$WASM" = 1 ]; then
        "$KAMA" build "$@" --target wasm --cc "${EMCC:-emcc}" -o "$out.js"
    else
        "$KAMA" build "$@" ${SAN_FLAGS[@]+"${SAN_FLAGS[@]}"} ${ATARGET[@]+"${ATARGET[@]}"} -o "$out"
    fi
}
# Run a built fixture on the Android device, in a directory of its own there named as its build dir is here. $1 =
# the executable, $2 = the stderr capture; sets `actual`. A run the device's `timeout` ended touches the watchdog's
# marker, so it reports as a hang does. That is a 124 its `-v` announced: 124 is a fixture's own status too
# (new_enum_variant's sum), which read as a hang until the announcement was asked for.
device_run() {
    local here="${1%/*}" d b="${1##*/}"; d="$ADEV/${here##*/}"
    if ! adb_ push "$(kama_native_path "$1")" "$d/$b" >/dev/null 2>"$2"; then actual=125; return; fi
    # A program's std::asset files sit beside it as `assets/`, where `kama build` copied them (KR-283 step 3).
    if [ -d "$here/assets" ] && ! adb_ push "$(kama_native_path "$here/assets")" "$d/assets" >/dev/null 2>"$2"; then actual=125; return; fi
    # chmod: a file pushed from Windows arrives with no execute bit. umask: adb shell's is 000, which makes every new
    # file world-writable; 022 is the one the native leg runs under.
    if [ "${APP_RUN:-0}" = 1 ]; then
        # A fixture that makes a socket file or a FIFO runs as the host app, through `run-as`, in a copy of its
        # directory in the app's storage, where the app's SELinux domain may make both (KR-353). run-as starts in that
        # storage, with adb shell's umask, and hands back the program's status.
        local t="t/${here##*/}"
        adb_ shell "run-as $AHOST sh -c 'umask 022 && mkdir -p t && rm -rf $t && cp -R $d $t && cd $t && chmod 755 $b && $ANDROID_ENV timeout -v $KAMA_FIXTURE_TIMEOUT ./$b'" 2>"$2"; actual=$?
        adb_ shell "run-as $AHOST rm -rf $t" >/dev/null 2>&1
    else
        adb_ shell "cd $d && chmod 755 $b && umask 022 && $ANDROID_ENV timeout -v $KAMA_FIXTURE_TIMEOUT ./$b" 2>"$2"; actual=$?
    fi
    [ "$actual" = 124 ] && grep -q '^timeout: sending signal' "$2" && : >"$here/timed_out"
    adb_ shell "rm -rf $d" >/dev/null 2>&1
}
# Run a fixture under a WATCHDOG, because a fixture that hangs used to wedge the whole suite forever.
#
# ✅ SOLVED 2026-08-23, after `tests/fs_raii.kama` hung the wasm leg four times (08-13, 08-15, 08-17,
# 08-23). Kept in full because the watchdog below is what solved it, and because the two readings this
# comment carried BEFORE the answer were both wrong in instructive ways.
#
# The cause was not kama and not this fixture. Without `-sEXIT_RUNTIME=1` an emscripten program returns
# from `main` and leaves node to wind the runtime down on its own, which calls
# node::NodePlatform::DrainTasks — and that deadlocks against V8's own background threads:
#
#     main thread   DrainTasks                -> waiting for background tasks to finish
#     background    AwaitCollectionBackground -> waiting for the main thread to run a GC
#
# A closed cycle, no kama frame in it, and it happens AFTER the fixture's work is done. Reproduced at
# ~11-13% under 16-way parallel load on a 6-CPU container; `--no-concurrent-recompilation` takes it to
# 0/200 while `--no-concurrent-marking` changes nothing, which names the background thread as a
# concurrent TurboFan compile job. fs_raii is the most exposed fixture because its 5,000-iteration loop
# is exactly what triggers optimization, immediately before it exits. The fix is in the driver: every
# wasm build now sets EXIT_RUNTIME, so the main thread calls process.exit() and never enters that
# teardown path — 0/300 against 40/300 for the same program without it.
#
# ⚠️ Two wrong turns worth keeping, because both are shapes of reasoning to distrust:
#
#   1. "0% CPU is blocked, not slow" was RIGHT, and was then talked out of. The first two catches had no
#      evidence at all — no time bound, so the log's mtime just froze — and each re-run passed, so it was
#      written off as a flake. A flake does not pick the same fixture four times.
#   2. The third catch was read as "parked in a synchronous syscall … the corpus's heaviest syscall user
#      … container I/O contention", and concluded "NOT deadlocked: 123,908 ms against a 1,909 ms normal
#      time — 65x slow, killed at the cap, not stopped." That inference does not hold: being killed AT
#      THE CAP is exactly what a deadlock looks like, so elapsed-time-at-the-timeout can never
#      distinguish slow from stopped. (It was also measured against the wrong baseline — 1,909 ms is
#      build+run; the program itself runs in 35 ms.) And when the fourth catch finally produced stacks,
#      no thread was in a filesystem syscall at all.
#
# The lesson the watchdog encodes: a hang is only diagnosable if something captures state WHILE it is
# hung. Three catches produced narrative; the one that produced an eu-stack produced the answer.
#
# So: bound it, and make the timeout produce the evidence the hang never did. On expiry the child gets
# SIGUSR2 first — for `node` that writes a diagnostic report naming every live libuv handle (`timer`,
# `fs_event`, `tcp`, …), i.e. exactly what the loop is waiting on — and only then SIGKILL.
#
# Hand-rolled rather than `timeout(1)`: macOS ships neither `timeout` nor `gtimeout`, and the native leg
# is the host leg. Two extra idle processes per fixture is the price; the suite already forks per fixture.
# $1 is a marker path: the watchdog TOUCHES it when it fires, and that — not the exit code — is how the
# caller knows. Inferring "was it killed?" from `128 + signo` does not survive the platform: SIGUSR2 is 12
# on Linux and 31 on macOS, and the native leg is the host leg, so an exit-code test would silently stop
# recognising a hang on exactly one platform. A file is unambiguous everywhere.
KAMA_FIXTURE_TIMEOUT="${KAMA_FIXTURE_TIMEOUT:-120}"   # seconds; 0 disables. Slowest real fixture: ~1.2s.
# Every signal the watchdog sends goes through here (KR-485). CI's Windows legs set KAMA_KILL_LOG: twice their step's
# own shell died of a SIGTERM partway through the suite, with no sender found, so each kill is written down, sender
# and target, for the step's TERM trap to match against its own pid. $1 names what is killed (dog, child); the rest
# is kill's arguments, the target pid last, as the line ends. Builtins only (no fork per fixture), and reached only when
# the variable is set, which keeps the bash-4 `%(…)T` and `$BASHPID` away from macOS's bash 3.2.
watchdog_kill() {
    local what="$1"; shift
    [ -n "${KAMA_KILL_LOG:-}" ] && printf '%(%T)T sender %s %s: kill %s\n' -1 "$BASHPID" "$what" "$*" >>"$KAMA_KILL_LOG"
    kill "$@"
}
# The dog's wait: up to $KAMA_FIXTURE_TIMEOUT seconds in a `read` that nothing answers, so the harness's TERM ends the
# dog where it stands and leaves nothing behind (KR-485). The dog used to nap in a `sleep`, its own child, taken down
# by a TERM trap that read the nap's pid from `nap=$!`. A fixture faster than a fork ends before that assignment runs:
# bash runs the trap between `sleep … &` and `nap=$!`, the pid is still empty, and the sleep lives on, orphaned, for the
# whole timeout. Measured on msys2, 28 of 300 dogs killed at once left their sleep behind, and CI's Windows legs showed
# 50 to 63 of them alive at any moment. A wait with no child cannot lose one.
#
# What the `read` waits on is the semaphore's choice again (see `spawn`). Off Windows it is a fifo the dog opens
# read-write, so it holds its own writer and never sees EOF. Under msys2 a fifo's close can wait forever on a holder
# that died without closing, which a killed dog is, so there the dog reads the pipe of a `cat` coprocess of its own:
# a child, but one whose life needs no signal, since its stdin closes when the dog dies and `cat` ends on that EOF
# (300 dogs killed at once left none). `coproc cat`, the simple form, for bash 3.2 to parse and never run.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) WATCHDOG_FIFO= ;;
    *) WATCHDOG_FIFO="$TMP/watchdog.fifo"; mkfifo "$WATCHDOG_FIFO" ;;
esac
watchdog_wait() {
    local t0=$SECONDS _none
    if [ -n "$WATCHDOG_FIFO" ]; then
        exec 7<>"$WATCHDOG_FIFO"
        read -r -t "$KAMA_FIXTURE_TIMEOUT" -u 7 _none
    else
        coproc cat 2>/dev/null
        read -r -t "$KAMA_FIXTURE_TIMEOUT" -u "${COPROC[0]}" _none
    fi
    # A `read` that came back early waited on nothing (the coprocess did not start, or was killed): sleep the rest
    # out, since a dog that barks early kills a fixture that is not hung.
    [ $((SECONDS - t0)) -ge "$KAMA_FIXTURE_TIMEOUT" ] || sleep $((KAMA_FIXTURE_TIMEOUT - (SECONDS - t0)))
}
watchdog_run() {
    local mark="$1"; shift
    if [ "$KAMA_FIXTURE_TIMEOUT" = 0 ]; then "$@"; return $?; fi
    "$@" &
    local child=$!
    # The dog sets no trap: a TERM ends it inside `watchdog_wait`, and it has nothing to take down with it. It writes
    # nothing to stderr either, which is the fixture's stderr file, where a stray line reads as a sanitizer report
    # (`generic_site_contract_vtable` failed the san leg on a trap's "nap: unbound variable", 2026-11-16).
    ( watchdog_wait
      kill -0 "$child" 2>/dev/null || exit 0          # finished in time — nothing to do
      : >"$mark"
      # Native-level evidence FIRST, while the process is still alive and before any signal. It is the
      # only kind that survives every hang shape. `--report-on-signal` below covers exactly one of the
      # three: node writes its report on the MAIN THREAD, so a loop that is idle-waiting on a handle
      # produces one, while a thread that is spinning or parked in a synchronous syscall produces
      # nothing at all. Probed on node v26 (2026-08-17): idle `setInterval` -> report written;
      # `while(true){}` -> no report; `fs.readFileSync(<fifo>)` -> no report. Two of the three shapes
      # were invisible, and both are what a filesystem fixture under emscripten NODEFS actually does.
      { if [ -r "/proc/$child/status" ]; then                    # Linux (the container legs)
            echo "  state:   $(awk '/^State:/{ $1=""; print }' "/proc/$child/status" 2>/dev/null)"
            echo "  wchan:   $(cat "/proc/$child/wchan" 2>/dev/null)"
            echo "  syscall: $(cut -d' ' -f1 "/proc/$child/syscall" 2>/dev/null)"
            echo "  open fds: $(ls "/proc/$child/fd" 2>/dev/null | wc -l)"
            # EVERY thread, not just the main one. A `futex_do_wait` on the main thread says a lock is
            # held; it cannot say by whom, and that is the only question worth asking about a deadlock.
            # node under emscripten NODEFS runs a libuv threadpool, so the shape that matters is whether
            # the workers are idle (main thread waiting on work that never arrives) or themselves parked
            # (a real cycle). Free to collect, readable without privileges — unlike a native backtrace,
            # which needs elfutils/gdb in the image AND ptrace, neither of which the container has.
            for t in "/proc/$child/task"/*; do
                [ -d "$t" ] || continue
                echo "  thread ${t##*/}: state=$(awk '/^State:/{ print $2 }' "$t/status" 2>/dev/null)" \
                     "wchan=$(cat "$t/wchan" 2>/dev/null)" \
                     "syscall=$(cut -d' ' -f1 "$t/syscall" 2>/dev/null)"
            done
            # ...and the frames, which is the only thing that NAMES the lock. `eu-stack` (elfutils) is in
            # the image for this; the container can already ptrace a sibling (`ptrace_scope` 0, uid 0), so
            # no capability change was needed. Rehearsed against a futex-parked node before being wired in
            # — it resolves `FutexEmulation::WaitJs32`, `uv_run`, `uv_cond_wait` and friends per thread.
            # Taken BEFORE the USR2 below because this is the shape node's own report cannot cover: a main
            # thread parked in a syscall never reaches the handler that would write one.
            if command -v eu-stack >/dev/null 2>&1; then
                echo "  --- eu-stack (first 80 frames) ---"
                timeout 20 eu-stack -p "$child" 2>&1 | head -80 | sed 's/^/  /'
            else
                echo "  (no eu-stack — install elfutils in the image to name the blocking frame)"
            fi
        else                                                     # macOS host leg
            ps -o state=,wchan=,time= -p "$child" 2>/dev/null | sed 's/^/  ps: /'
            # `sample` ships with the Xcode command line tools; absent, this is simply skipped. NOT
            # wrapped in `timeout`: macOS has neither `timeout` nor `gtimeout`, so the wrapper silently
            # swallowed the whole thing (found by rehearsing this path, not by reading it). `sample`
            # self-terminates after its duration argument, so it needs no wrapper anyway.
            if command -v sample >/dev/null 2>&1; then
                echo "  --- sample (1s) ---"
                # Just the call graph. `sample` frames it with ~25 lines of process header and then a
                # `Binary Images:` dump of every loaded dylib, which is longer than the graph and says
                # nothing about the hang — left in, it pushed the frames out of the budget entirely.
                sample "$child" 1 -mayDie 2>/dev/null \
                    | sed -n '/^Call graph:/,/^Binary Images:/p' | grep -v '^Binary Images:' \
                    | head -60 | sed 's/^/  /'
            fi
        fi
      } >"${mark%/*}/hang_native.txt" 2>/dev/null
      watchdog_kill child -s USR2 "$child" 2>/dev/null   # ask node to dump WHY it is still alive
      sleep 3
      # TERM before KILL: a browser fixture's runner (KR-377) started a browser, and ends it on TERM. KILL leaves the
      # runner no turn, so its browser would outlive the suite.
      watchdog_kill child -s TERM "$child" 2>/dev/null
      sleep 2
      watchdog_kill child -s KILL "$child" 2>/dev/null ) &
    local dog=$!
    wait "$child"; local rc=$?
    watchdog_kill dog "$dog" 2>/dev/null; wait "$dog" 2>/dev/null
    return $rc
}

# Run one built fixture: $1 = output base path, $2 = stderr capture file, $3 = its source. Sets global `actual`. A
# browser transport (BROWSER=1: WebTransport, WebRTC) runs through `kama run --target WASM --headless` (KR-377); other
# wasm fixtures run under node; native runs the binary directly.
run_one() {
    # --report-on-signal costs nothing until the signal arrives, and both the report and the watchdog's
    # marker land in the fixture's own build dir, which is already per-fixture and already swept.
    #
    # ...and that directory is also where the fixture RUNS (KR-98). It used to run in the harness's working
    # directory — the worktree — so a fixture that writes relative paths (fs_permissions, fs_dirs, …) wrote
    # into the repo, and one that failed midway left its files there. Its own directory holds its executable
    # (fs_readdir needs a non-empty one) and never the procutil helper (proc_cwd needs its absence). Every
    # path handed to it is absolute. A subshell, because callers read `$TESTS_DIR/…` relative afterwards.
    local rdir; rdir="$(dirname -- "$1")"
    if [ "$WASM" = 1 ]; then
        if [ "${BROWSER:-0}" = 1 ]; then
            # `kama run` builds the fixture again, into a directory of its own with the runner's pre-js (the build
            # above stays the warning gate), and the browser is whichever kama finds. The runner is node: its report on
            # the watchdog's SIGUSR2 says what it waits on, and the TERM after it ends the browser it started. The
            # WebTransport echo server's certificate hash is the one argument any of them takes. At `--release`, so the
            # page runs under Closure as a shipped one does, which keeps std's glue and the runner's pre-js Closure-safe
            # (KR-289: an unquoted report key once hung every one of these).
            (cd "$rdir" && NODE_OPTIONS="--report-on-signal --report-directory=$rdir --report-filename=hang.json" \
             watchdog_run "$rdir/timed_out" "$KAMA" run "$TESTS_ABS/${3##*/}" --release --target wasm --headless \
                 ${WT_CERT_HASH:+-- "$WT_CERT_HASH"}) 2>"$2"
        else
            # ⚠️ `--no-concurrent-recompilation` is not a performance knob — it is the fs_raii hang.
            # node's shutdown deadlocks against V8's own background threads:
            #
            #     main thread   node::NodePlatform::DrainTasks            -> waits for background tasks
            #     background    CollectionBarrier::AwaitCollectionBackground -> waits for main to run a GC
            #
            # A closed cycle with no kama frame and no wasm frame in it, entered after the fixture's work
            # is done and its assertion has passed. The background thread is a concurrent TurboFan compile
            # job — bisected: this flag took it to 0/200 while `--no-concurrent-marking` changed nothing.
            # fs_raii is the most exposed fixture because its 5,000-iteration loop is exactly what triggers
            # optimization, right before exit.
            #
            # `-sEXIT_RUNTIME=1` (kama.driver.cpp) was believed to close this path. It does NOT, and a live
            # stack from a 2026-08-25 matrix run proves it: emscripten's node `quit_` sets `process.exitCode`
            # and THROWS, so node still winds down gracefully and still reaches DrainTasks. EXIT_RUNTIME
            # only narrows the window, which is why the hang went from ~11-13% to roughly 1 in 12,000 and
            # then came back.
            #
            # Costs nothing here (8 vs 9 ms/run, measured): a 32 ms fixture never profits from concurrent
            # recompilation anyway. Deliberately NOT pushed into what kama EMITS — forcing `process.exit()`
            # into every user's wasm output truncates piped stdout (300,000 lines -> 309 against a slow
            # reader, measured), which is a far worse bug than a rare teardown deadlock.
            (cd "$rdir" && NODE_OPTIONS="--report-on-signal --report-directory=$rdir --report-filename=hang.json" \
             watchdog_run "$rdir/timed_out" node --no-concurrent-recompilation "$1.js") 2>"$2"
        fi
    elif [ "$ANDROID" = 1 ]; then
        device_run "$1" "$2"; return
    elif [ "$IOS" = 1 ]; then
        (watchdog_run "$rdir/timed_out" xcrun simctl spawn "$IDEV" "$TMP/cdexec" "$rdir" "$1") 2>"$2"
    else
        (cd "$rdir" && watchdog_run "$rdir/timed_out" "$1") 2>"$2"
    fi
    actual=$?
}

timed_out() { [ -f "$1/timed_out" ]; }
# What the program said before it ended with the wrong code — a panic's `kama: …` line names its message and location.
# On Windows that is the only discriminator: `abort()` exits 127, which a program can also return (docs/platforms/
# windows.md), and a CI-only failure that printed just "got 127" had to be reproduced before it could be read.
stderr_tail() { [ -s "$1" ] && tail -n 5 "$1" | sed 's/^/  stderr: /'; return 0; }
# ...and on Windows, what the process itself ended with. bash sees 127 for `abort()` and for a crash alike; the
# NTSTATUS tells them apart — 0xC0000005 access violation, 0xC0000374 heap corruption, 0xC00000FD stack overflow,
# 0xC0000409 a fail-fast — so the program is run once more under PowerShell, which reports the whole status.
windows_status() {   # $1 = the native executable
    # The OS is read here, not TRAP_STYLE: that is assigned below the fixture phases, and under `set -u` reading it
    # here killed the worker before it wrote a verdict — a failing fixture went uncounted (the tally below now
    # refuses that too).
    case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) return 0 ;; esac
    command -v powershell.exe >/dev/null 2>&1 || return 0
    local w st; w=$(cygpath -w "$1" 2>/dev/null) || return 0
    st=$(cd "$(dirname -- "$1")" && powershell.exe -NoProfile -NonInteractive -Command "& '$w' *> \$null; \$LASTEXITCODE" 2>/dev/null | tr -d '\r')
    case "$st" in ''|*[!0-9-]*) return 0;; esac
    printf '  windows exit status: %s (0x%08X)\n' "$st" $(( st & 0xFFFFFFFF ))
}
hang_evidence() {   # $1 = the fixture's build dir
    [ -f "$1/hang_native.txt" ] && cat "$1/hang_native.txt"
    local r="$1/hang.json"
    # The report's ABSENCE is evidence, not a gap in the instrumentation — say so, because reading it as
    # "the hook did not fire" is what let the first two catches be written off. On the wasm leg node is
    # always the child and `--report-on-signal` is always armed, so no report means the main thread was
    # not idle-waiting on a handle: it was spinning or parked in a synchronous syscall. Combined with the
    # `state:` line above (R = spinning, D/S = parked) that narrows it to one.
    if [ ! -f "$r" ]; then
        if [ "$WASM" = 1 ]; then
            echo "  (no node report — its ABSENCE means the main thread was spinning or blocked in a"
            echo "   syscall; an idle-but-alive event loop DOES write one. See \`state:\` above.)"
        else
            echo "  (no node report — a native fixture; the node report is a wasm-leg instrument)"
        fi
        return
    fi
    node -e '
      const r = require(process.argv[1]);
      const h = [...new Set((r.libuv || []).filter(x => x.is_active).map(x => x.type))];
      console.log("  live libuv handles:", h.length ? h.join(", ") : "(none — loop was idle)");
      const s = (r.javascriptStack && r.javascriptStack.stack) || [];
      if (s.length) console.log("  js stack:", s.slice(0, 4).join(" | "));
    ' "$r" 2>/dev/null || echo "  (report present but unreadable: $r)"
}

# The tools/check-*.sh guards. ONE runner (tools/run-checks.sh) drives them here AND in `./dev check`,
# glob-enrolled and in parallel, so the two can never drift again — which they already had: this file
# listed 22 guards by hand while `./dev check` globbed 24, and nobody noticed check-agents.sh was in one
# and not the other. Per-guard leg eligibility now lives in each guard's own `# check-legs:` header
# (default: native), so a new tools/check-*.sh joins with nothing to edit here.
#
# They used to run SERIALLY, right here, before the fan-out — 61s on a 10-core host with nine cores idle.
# In the pool the block is bounded by its slowest member instead of their sum.
#
# KAMA_TSAN and KAMA_MSAN are deliberately not guard legs of their own: the old predicate was
# (SAN=0 && WASM=0), so a TSan run has always executed the native guard set. Keep that. The guards test
# the COMPILER and its tooling, and SAN_FLAGS never reach them — so there is nothing a sanitizer set
# would change about which of them apply, and `native` is the honest answer for all three.
#
# `./dev matrix` sets KAMA_SKIP_CHECKS=1 for this leg, because `./dev check` is about to run the same set
# on the same host. A bare ./run_tests.sh — CI, the container — never sets it and stays complete.
if [ "${KAMA_SKIP_CHECKS:-0}" = 0 ]; then
    leg=native
    [ "${KAMA_SAN:-0}"  != 0 ] && leg=san
    [ "${KAMA_WASM:-0}" != 0 ] && leg=wasm
    [ "$ANDROID" = 1 ] && leg=android   # a guard asks for it with `# check-legs:`; none does yet
    [ "$IOS" = 1 ] && leg=ios           # likewise
    [ "$MSVC" = 1 ] && leg=msvc         # likewise: the guards' msvc cases run on the native leg, where Visual Studio is
    phase_start "check-*.sh guards"
    # $KAMA is NOT passed through: ROOT is "." here, so it is relative, and guards `cd`. The runner
    # resolves an absolute one itself.
    sh tools/run-checks.sh --leg "$leg" --jobs "$NCPU" --tally "$TMP/checks.tally"
    phase_end
    if [ -f "$TMP/checks.tally" ]; then
        read -r cpass cfail <"$TMP/checks.tally"
        pass=$((pass+cpass)); fail=$((fail+cfail))
    else
        echo "FAIL check-*.sh guards (the runner produced no tally)"; fail=$((fail+1))
    fi
else
    echo "(guards skipped: KAMA_SKIP_CHECKS=1 — ./dev check runs them)"
fi

# std::process cross-platform child helper: ONE native binary the proc_* fixtures drive instead of POSIX-only
# utilities (sh/echo/cat/printenv/sleep/…), so they run identically on POSIX + Windows. Built once, plain
# native — it's a child process, so the parent fixture's sanitizers still cover std::process; skipped on the
# wasm leg (proc_* are skipped there). Fixtures locate it (and, for the cwd test, its dir + basename) via
# these exported vars. The dir is passed OS-native (CreateProcess's lpCurrentDirectory wants a Windows path).
case "$ONLY" in " "|*" proc_"*) need_procutil=1 ;; *) need_procutil=0 ;; esac   # a filtered run builds it only if used
if [ "$WASM" = 0 ] && [ "$need_procutil" = 1 ] && [ -f "$TESTS_DIR/support/procutil.kama" ]; then
    procutil_bin="$TMP/procutil"
    [ "$ANDROID" = 0 ] && case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) procutil_bin="$TMP/procutil.exe" ;; esac
    if "$KAMA" build "$TESTS_DIR/support/procutil.kama" ${ATARGET[@]+"${ATARGET[@]}"} -o "$procutil_bin" >/dev/null 2>"$TMP/procutil.err"; then
        warned "$TMP/procutil.err" procutil && fail=$((fail+1))   # see warned()
        procutil_dir="$(dirname "$procutil_bin")"
        export KAMA_PROCUTIL_BASE="$(basename "$procutil_bin")"
        # On Android the helper lives on the device, in a directory no fixture runs in, and the three names go on
        # each run's command line: the host's environment never reaches `adb shell`.
        if [ "$ANDROID" = 1 ]; then
            { adb_ push "$(kama_native_path "$procutil_bin")" "$ADEV/procutil/procutil" \
                && adb_ shell "chmod 755 $ADEV/procutil/procutil"; } >/dev/null 2>&1 \
                || { echo "FAIL procutil (could not push the helper)"; fail=$((fail+1)); }
            ANDROID_ENV="KAMA_PROCUTIL=$ADEV/procutil/procutil KAMA_PROCUTIL_DIR=$ADEV/procutil KAMA_PROCUTIL_BASE=procutil"
        elif [ "$IOS" = 1 ]; then
            export SIMCTL_CHILD_KAMA_PROCUTIL="$procutil_bin" SIMCTL_CHILD_KAMA_PROCUTIL_DIR="$procutil_dir" \
                   SIMCTL_CHILD_KAMA_PROCUTIL_BASE="$KAMA_PROCUTIL_BASE"
        else case "$(uname -s)" in
            MINGW*|MSYS*|CYGWIN*)
                export KAMA_PROCUTIL="$(cygpath -w "$procutil_bin")"
                export KAMA_PROCUTIL_DIR="$(cygpath -w "$procutil_dir")" ;;
            *)
                export KAMA_PROCUTIL="$procutil_bin"
                export KAMA_PROCUTIL_DIR="$procutil_dir" ;;
        esac; fi
    else
        echo "FAIL procutil (helper build failed)"; cat "$TMP/procutil.err"; fail=$((fail+1))
    fi
fi

# A leg cannot run what its target cannot, and five such refusals are by name: a target that does not derive
# `CHILD_PROCESSES` (wasm; iOS) refuses `std::process`'s `Command` (KR-281 decision 3), one that does not derive
# `FILE_WATCH` refuses `std::fs`'s `Watcher` (KR-330), a target with no clock that counts a suspend (wasm) refuses
# `bootNow()`, with the chain (KR-373), one that does not derive `LOCKED_MEMORY` (wasm) refuses `std::memory`'s
# `SecureHeap` (KR-522), and one that does not derive `CPU_TIME` (wasm) refuses `std::process`'s `processCpuTime`
# (KR-272). On the wasm leg each is a SKIP. Each is read from the compiler's own sentence
# rather than from the import text, so a fixture importing only `homeDirectory` from `std::process`, or `std::time`
# without reaching `bootNow()`, still runs there. On any other leg the same refusal is a failure like any other, with one
# exception: `FILE_WATCH` is not derived on every native target yet. A native leg on macOS (until its FSEvents backend,
# KR-393) or FreeBSD skips the watcher too. On Linux, Android, Windows and iOS, which have one, its refusal stays a
# failure, so a lost backend there cannot pass as a SKIP. Prints the reason for the SKIP line.
target_refused() {
    # iOS (KR-281 decision 11b): no child process (decision 3).
    if [ "$IOS" = 1 ]; then
        LC_ALL=C grep -q 'needs a child process, and' "$1" || return 1
        echo "std::process: an iOS build cannot start a child process"
        return 0
    fi
    if LC_ALL=C grep -q 'needs a file watcher, and' "$1" && [ "$WASM" != 1 ] && [ "$ANDROID" != 1 ]; then
        case "$(uname -s)" in Darwin|FreeBSD) echo "std::fs: no file watcher on this OS yet"; return 0 ;; *) return 1 ;; esac
    fi
    [ "$WASM" = 1 ] || return 1
    if LC_ALL=C grep -q 'needs a child process, and' "$1"; then echo "std::process: a wasm build cannot start a child process"
    elif LC_ALL=C grep -q 'needs a file watcher, and' "$1"; then echo "std::fs: a wasm build has no file watcher"
    elif LC_ALL=C grep -q 'has no clock that counts a suspend' "$1"; then echo "std::time: a wasm build has no clock that counts a suspend"
    elif LC_ALL=C grep -q 'needs memory kept out of swap and core dumps, and' "$1"; then echo "std::memory: a wasm build cannot lock memory"
    elif LC_ALL=C grep -q "needs the operating system's account of CPU time, and" "$1"; then echo "std::process: a wasm build has no CPU time"
    else return 1; fi
}

# One fixture's build+run+compare, run in a background subshell. Buffers its status line(s) into
# $TMP/$name.out and records PASS/FAIL/SKIP into $TMP/$name.res (tallied in fixture order afterward).
test_one() {
    local src="$1" name expect_file expected exe out res why
    name="${src##*/}"; name="${name%.kama}"      # parameter expansion, not a `basename` fork
    out="$TMP/$name.out"; res="$TMP/$name.res"
    expect_file="$TESTS_DIR/$name.expect"
    if [ ! -f "$expect_file" ]; then echo "SKIP $name (no .expect)" >"$out"; echo SKIP >"$res"; return; fi
    expected="$(<"$expect_file")"                # `$(<file)` is a bash builtin; `$(cat file)` is a fork

    # Net transports split by target (see below); skip the half that doesn't apply to the active target.
    # These are static properties of the corpus, swept ONCE into $SET_* before the fan-out (see there) —
    # they used to be five `grep`s per fixture, i.e. ~3000 processes per leg to recompute a constant.
    local uses_net_web=0 uses_net=0 BROWSER=0 APP_RUN=0
    case "$SET_NET_WEB" in *"|$name|"*) uses_net_web=1;; esac
    case "$SET_NET"     in *"|$name|"*) uses_net=1;;     esac
    if [ "$WASM" = 1 ]; then
        if [ "$uses_net" = 1 ] && [ "$uses_net_web" = 0 ]; then
            echo "SKIP $name (native net: no raw sockets on wasm)" >"$out"; echo SKIP >"$res"; return
        fi
        # Inline asm (MCU 6a) is native/embedded-only — target-specific machine instructions have no wasm
        # form. Skip any fixture that uses `asm(` on the wasm leg (mnemonics like `nop`/`wfi` aren't wasm).
        case "$SET_ASM" in *"|$name|"*)
            echo "SKIP $name (inline asm: native/embedded only)" >"$out"; echo SKIP >"$res"; return;;
        esac
        # Fibers on wasm are JSPI, a later step of KR-3 (docs/design/fibers.md decision 4); `spawn fiber` is refused
        # there with a sentence (tools/check-fiber-target.sh), so the fixtures that use it run native only.
        case "$SET_FIBER" in *"|$name|"*)
            echo "SKIP $name (fibers: no wasm switch yet)" >"$out"; echo SKIP >"$res"; return;;
        esac
        # Emscripten's directory descriptor holds a name, so a rename racing a Root's walk is not held there (SPEC,
        # *A directory as a root*; Go says the same of js/wasm). The race fixtures would pass or fail by timing.
        case "$name" in fs_root_race|archive_tar_extract_race)
            echo "SKIP $name (wasm: a directory's descriptor is its name, so a racing rename is not held)" >"$out"; echo SKIP >"$res"; return;;
        esac
    else
        if [ "$uses_net_web" = 1 ]; then
            echo "SKIP $name (web net: browser-only transport)" >"$out"; echo SKIP >"$res"; return
        fi
        if [ "$ANDROID" = 1 ]; then case "$SET_FILE_NODE" in *"|$name|"*)
            [ -n "$AHOST" ] || { echo "SKIP $name (Android: no run-as host app, so no socket or FIFO file)" >"$out"; echo SKIP >"$res"; return; }
            APP_RUN=1;;
        esac; fi
        # The simulator's own (KR-281 decision 3d), each of which a device answers: its user database has no entry for
        # the Mac's uid, and it looks names up case-sensitively over the Mac's case-insensitive volume.
        if [ "$IOS" = 1 ]; then case "$name" in
            process_home|net_unix_peer)
                echo "SKIP $name (iOS simulator: no user database entry for the Mac's uid)" >"$out"; echo SKIP >"$res"; return;;
            archive_tar_extract)
                echo "SKIP $name (iOS simulator: case-sensitive lookups over a case-insensitive volume)" >"$out"; echo SKIP >"$res"; return;;
        esac; fi
    fi
    case "$SET_BROWSER" in *"|$name|"*) BROWSER=1;; esac
    if [ "$name" = net_wt_loopback ] && [ "$WASM" = 1 ] && [ -z "$WT_CERT_HASH" ]; then
        echo "SKIP $name (no WebTransport echo server: python3 lacks aioquic)" >"$out"; echo SKIP >"$res"; return
    fi

    # Isolate each build in its own dir: the driver writes multi-unit intermediates to dirname(-o), and
    # imported-module `.c` names key off the MODULE (e.g. dynamic_array_1.c), so two fixtures importing the
    # same stdlib module would collide in a shared dir under parallelism.
    local wd="$TMP/w_$name"; mkdir -p "$wd"; exe="$wd/$name"
    # Report-only timing, and bash-5-only (see HAVE_MS). Skipped entirely on bash 3.2 rather than forking
    # two subshells per fixture to compute 0 - 0.
    local t0=0; [ "$HAVE_MS" = 1 ] && t0=$(now_ms)
    if ! build_one "$exe" "$src" >/dev/null 2>"$TMP/$name.err"; then
        if why=$(target_refused "$TMP/$name.err"); then echo "SKIP $name ($why)" >"$out"; echo SKIP >"$res"; return; fi
        { echo "FAIL $name (build failed)"; cat "$TMP/$name.err"; } >"$out"; echo FAIL >"$res"; return
    fi
    if warned "$TMP/$name.err" "$name" >"$out"; then echo FAIL >"$res"; return; fi   # see warned()
    run_one "$exe" "$TMP/$name.san" "$src"
    # A browser fixture where kama finds no browser: the leg cannot run what it does not have (`kama run` refuses
    # before it builds, naming where it looked).
    if [ "$BROWSER" = 1 ] && [ "$actual" = 2 ] && grep -q 'none was found' "$TMP/$name.san" 2>/dev/null; then
        echo "SKIP $name (browser E2E: no browser found)" >"$out"; echo SKIP >"$res"; return
    fi
    [ "$HAVE_MS" = 1 ] && echo $(( $(now_ms) - t0 )) >"$TMP/$name.ms"   # report-only build+run wall-clock
    if timed_out "$wd"; then
        { echo "FAIL $name (HUNG — killed after ${KAMA_FIXTURE_TIMEOUT}s)"; hang_evidence "$wd"; } >"$out"
        echo FAIL >"$res"; return
    fi
    # Any sanitizer output fails — but a RECOVERED panic inside an `@onPanic` region writes its `kama: …`
    # line and carries on by design (tests/onpanic_bounds), and a recovered `assert` its `assertion failed: …`
    # line, which has no prefix (SPEC; tests/onpanic_message_owned). A sanitizer line starts with neither
    # (`==…`, `SUMMARY:`, `file:line: runtime error:`), so the test is "any line the runtime did not write".
    if [ ${#SAN_FLAGS[@]} -gt 0 ] && grep -qvE '^(kama: |assertion failed)' "$TMP/$name.san" 2>/dev/null; then
        { echo "FAIL $name (sanitizer)"; head -20 "$TMP/$name.san"; } >"$out"; echo FAIL >"$res"; return
    fi
    if [ "$actual" = "$expected" ]; then
        echo "PASS $name (exit $actual)" >"$out"; echo PASS >"$res"
    else
        echo FAIL >"$res"   # the verdict first: nothing below may keep it from being written
        { echo "FAIL $name (got $actual, expected $expected)"; stderr_tail "$TMP/$name.san"
          if [ "$actual" = 127 ] && [ "$WASM" != 1 ] && [ "$ANDROID" != 1 ]; then windows_status "$exe"; fi; } >"$out"
    fi
}

# Fan out across NCPU cores, `spawn` holding the pool to that width. Collect ONLY the fixture job PIDs and
# wait on those explicitly: a bare `wait` also blocks on the long-lived echo servers (ws_echo/wt_echo/
# sig_relay, started with `&` for the wasm net::web tests), which never exit — that hung the whole wasm leg
# after the single-file phase.
# Which fixtures use which seam — swept ONCE over the whole corpus rather than re-derived per fixture.
# These are properties of the source tree, constant for the run, and test_one used to spend five `grep`
# processes rediscovering them for each of 597 fixtures. Five processes now, ~3000 before.
#
# Membership is tested with `case "$SET" in *"|$name|"*)`, so the delimiters on both ends are load-bearing:
# without them `net_ws` would match `net_ws_smoke`.
sweep() {
    local out="|" f
    for f in $(grep -lE "$1" "$TESTS_DIR"/*.kama 2>/dev/null); do
        f="${f##*/}"; out="$out${f%.kama}|"
    done
    printf '%s' "$out"
}
# `std::net` deliberately also matches `std::net::web` — as the per-fixture greps it replaces did. A fixture whose
# every `std::net` name is transport-free — the in-memory pair, the stream contract, `Shutdown` — opens no socket, so
# it is not native-net and runs on wasm too (KR-208: wasm is the in-memory pair's reason to exist). Four processes for
# the corpus, as `sweep` is. `sed`, not `cut -d:`, takes the path: a Windows one may carry a drive colon.
SET_NET_WEB=$(sweep 'std::net::web|kama_net_web\.h')
SET_NET="|"
for f in $(grep -oHE 'std::net(::[A-Za-z_]+)?' $(grep -lE 'std::net' "$TESTS_DIR"/*.kama 2>/dev/null) /dev/null 2>/dev/null \
           | grep -vE ':std::net::(MemoryStreamPair|MemoryStream|ReliableStream|Shutdown)$' | sed 's/:std::net.*$//' | sort -u); do
    f="${f##*/}"; SET_NET="$SET_NET${f%.kama}|"
done
SET_ASM=$(sweep 'asm\(')
SET_FIBER=$(sweep 'spawn fiber')
SET_APP=$(sweep 'std::app::run([^A-Za-z0-9_]|$)')   # a single-file app fixture, which the iOS leg also runs as an app
# The fixtures that need a page: WebTransport and WebRTC exist in a browser and not under node. Named, not swept, since
# no spelling in a fixture says it (net_wt_smoke uses WebTransport too, and passes under node by accepting the Err).
SET_BROWSER="|net_wt_loopback|net_rtc_loopback|net_rtc_signaling|"
# A socket or FIFO FILE: adb shell's SELinux domain may create neither in /data/local/tmp (EACCES, measured on the
# SDK's emulator), though an app may in its own directory, so on Android these run as an app (below, and device_run).
# The pattern names what makes one (a listener, a datagram socket, an address, a FIFO), so a fixture on a socketpair, or
# one that only fails to connect, runs in the plain leg (KR-353, as Rust's std ignores only its path-binding tests there).
FILE_NODE='UnixListener|UnixDatagram|UnixAddr|"mkfifo"'
SET_FILE_NODE=$(sweep "$FILE_NODE")
# Those run as a debuggable app the leg installs once, through `run-as` (see device_run), when the run selects any. It
# holds INTERNET, which an app's IP sockets need and adb shell has: four of them open one beside the Unix socket.
need_host=0
if [ "$ANDROID" = 1 ]; then
    [ "$ONLY" = " " ] && need_host=1
    for id in $ONLY; do
        case "$SET_FILE_NODE" in *"|$id|"*) need_host=1 ;; esac
        [ -d "$TESTS_DIR/${id%.d}.d" ] && grep -rqE "$FILE_NODE" --include='*.kama' "$TESTS_DIR/${id%.d}.d" && need_host=1
    done
fi
if [ "$need_host" = 1 ]; then
    mkdir -p "$TMP/apphost/src"
    printf '{ "name": "kamahost", "version": "1.0.0", "kind": "app", "entry": "src/main.kama", "source": "src",\n  "app": { "id": "com.example.kamahost", "android": { "targetSdk": 34, "permissions": ["android.permission.INTERNET"] } },\n  "modules": { ".": { "visibility": "internal" } } }\n' \
        > "$TMP/apphost/kama.json"
    printf 'fn uint8 main() { return 0; }\n' > "$TMP/apphost/src/main.kama"
    if "$KAMA" build "$TMP/apphost/kama.json" "${ATARGET[@]}" >"$TMP/apphost.err" 2>&1 \
        && adb_ install -r "$(kama_native_path "$TMP/apphost/out/$KAMA_ANDROID_TARGET/debug/kamahost.apk")" >>"$TMP/apphost.err" 2>&1; then
        AHOST=com.example.kamahost
    else
        echo "FAIL apphost (the run-as host app did not build or install; the socket and FIFO fixtures skip)"
        sed -n '1,5p' "$TMP/apphost.err"; fail=$((fail+1))
    fi
fi

phase_start "single-file fixtures"
fixture_pids=()
for src in "$TESTS_DIR"/*.kama; do
    [ -e "$src" ] && selected "$src" || continue
    spawn test_one "$src"
    fixture_pids+=($!)
done
if [ ${#fixture_pids[@]} -gt 0 ]; then wait "${fixture_pids[@]}" 2>/dev/null; fi
phase_end
# Tally in fixture order (stable output regardless of completion order). Parameter expansion and `$(<f)`
# rather than `basename`/`cat`: this loop is serial and runs once per fixture, so each fork here is paid
# in full rather than spread across the pool.
for src in "$TESTS_DIR"/*.kama; do
    [ -e "$src" ] || continue
    name="${src##*/}"; name="${name%.kama}"
    [ -f "$TMP/$name.out" ] && cat "$TMP/$name.out"
    if [ -f "$TMP/$name.res" ]; then
        case "$(<"$TMP/$name.res")" in
            PASS) pass=$((pass+1));;
            FAIL) fail=$((fail+1));;
        esac
    elif selected "$src"; then
        # A fixture that was run and left no verdict is a failure, never a silence: a worker that dies (an unbound
        # variable under `set -u`, a killed subshell) used to drop its fixture from the count, so a run could read
        # "0 failed" with one failing.
        echo "FAIL $name (no verdict — the harness worker running it ended without writing one)"; fail=$((fail+1))
    fi
done

# Multi-file fixtures: tests/<name>.d/ with several .kama built together. Same shape as test_one — buffer
# each fixture's lines into $TMP/md_$name.out and its verdict into .res, then tally in directory order —
# because this leg used to be the one fan-out that was not one: 15 multi-unit programs built and run
# strictly one after another while nine cores idled.
multi_one() {
    local dir="$1" name expect_file expected exe out res why
    name="${dir##*/}"; name="${name%.d}"
    out="$TMP/md_$name.out"; res="$TMP/md_$name.res"
    expect_file="$dir/expect"
    if [ ! -f "$expect_file" ]; then echo "SKIP $name (no expect)" >"$out"; echo SKIP >"$res"; return; fi
    expected="$(<"$expect_file")"

    local BROWSER=0 APP_RUN=0   # multi-file fixtures never use a browser transport
    # The same target split test_one applies, read off EVERY file of the fixture: a multi-file program can use
    # native sockets or std::process from any unit, and `net_unix_datagram.d` does from a file main never
    # names. Before it, no multi-file fixture touched either, so this leg had no skip and ran it under node,
    # where the bind fails (exit 11).
    if [ "$WASM" = 1 ]; then
        if grep -rqE 'std::net' --include='*.kama' "$dir" && ! grep -rqE 'std::net::web|kama_net_web\.h' --include='*.kama' "$dir"; then
            echo "SKIP $name (native net: no raw sockets on wasm)" >"$out"; echo SKIP >"$res"; return
        fi
        # The fiber seam has no wasm switch yet: fibers there are JSPI, a later step of KR-3 (docs/design/fibers.md).
        if grep -rqE 'kama_(fiber|sched)\.h|spawn fiber' --include='*.kama' "$dir"; then
            echo "SKIP $name (fibers: no wasm switch yet)" >"$out"; echo SKIP >"$res"; return
        fi
    fi
    if [ "$ANDROID" = 1 ] && grep -rqE "$FILE_NODE" --include='*.kama' "$dir"; then   # see SET_FILE_NODE
        [ -n "$AHOST" ] || { echo "SKIP $name (Android: no run-as host app, so no socket or FIFO file)" >"$out"; echo SKIP >"$res"; return; }
        APP_RUN=1
    fi
    # Its own build dir, for the reason test_one has one: the driver writes multi-unit intermediates to
    # dirname(-o) and names an imported module's .c after the MODULE, so two fixtures importing the same
    # stdlib module collide. Serial, `$TMP/$name` was safe; the moment this leg fans out it is not, which
    # is exactly how 13 of these failed the first time they ran concurrently.
    local wd="$TMP/wm_$name"; mkdir -p "$wd"; exe="$wd/$name"
    # A fixture with `dependencies` needs its `.kama/deps` view MATERIALIZED, and materializing writes into
    # the project — so build a copy under $TMP instead of the worktree (tools/check-clean-tree.sh holds
    # that line, and it is the same rule the rest of this harness follows).
    #
    # The view used to be COMMITTED, as a git symlink into the fixture's own vendor/ directory. Three of
    # them. Git only creates real symlinks on Windows when core.symlinks is on, which needs Developer Mode
    # or elevation and is off on the CI runners — everywhere else git writes a PLAIN FILE whose contents
    # are the target path. The module resolver then found a 16-byte text file where a package directory
    # was meant to be and said "cannot resolve module 'geo'". Running the real `pkg install` is also the
    # more honest test: it exercises the code that builds the view rather than a hand-made stand-in.
    local src="$dir"
    if [ -f "$dir/kama.json" ] && grep -q '"dependencies"' "$dir/kama.json"; then
        src="$wd/src"
        cp -R "$dir" "$src"
        if ! "$KAMA" pkg install "$src/kama.json" >/dev/null 2>"$TMP/$name.err"; then
            { echo "FAIL $name (pkg install failed)"; cat "$TMP/$name.err"; } >"$out"; echo FAIL >"$res"; return
        fi
    fi
    # A fixture WITH a manifest is named BY ITS MANIFEST, because the operand is the mode: naming the
    # .kama files instead is a LOOSE build, which by design applies no manifest at all — no `flags`
    # universe, no dependency view, no `out` root. That is what these fixtures are testing, so they have
    # to be spelled as projects. One without a manifest is a bare pile of .kama files — but "bare pile"
    # means EVERY .kama under it, found recursively and sorted, exactly as the xfail leg has always done.
    #
    # ⚠️ This used to glob `"$src"/*.kama`, top level only, so a subfolder was SILENTLY NOT COMPILED. No
    # manifest-less fixture has one today, which is what made it invisible: the defect was latent, and the
    # first fixture to add a subfolder would have had it half-built with the suite green. Same class as the
    # four-glob reach defect `tools/check-fixture-reach.sh` exists for. `sort` for the same reason the
    # xfail leg gives: unit ORDER is observable, so a fixture must not depend on what the filesystem
    # happens to hand back.
    if [ -f "$src/kama.json" ]; then
        set -- "$src/kama.json"
    else
        # shellcheck disable=SC2046
        set -- $(find "$src" -name '*.kama' | sort)
    fi
    if ! build_one "$exe" "$@" >/dev/null 2>"$TMP/$name.err"; then
        if why=$(target_refused "$TMP/$name.err"); then echo "SKIP $name ($why)" >"$out"; echo SKIP >"$res"; return; fi
        { echo "FAIL $name (build failed)"; cat "$TMP/$name.err"; } >"$out"; echo FAIL >"$res"; return
    fi
    if warned "$TMP/$name.err" "$name" >"$out"; then echo FAIL >"$res"; return; fi   # see warned()
    run_one "$exe" "$TMP/$name.san"
    if timed_out "$wd"; then
        { echo "FAIL $name (HUNG — killed after ${KAMA_FIXTURE_TIMEOUT}s)"; hang_evidence "$wd"; } >"$out"
        echo FAIL >"$res"; return
    fi
    # Any sanitizer output fails — but a RECOVERED panic inside an `@onPanic` region writes its `kama: …`
    # line and carries on by design (tests/onpanic_bounds), and a recovered `assert` its `assertion failed: …`
    # line, which has no prefix (SPEC; tests/onpanic_message_owned). A sanitizer line starts with neither
    # (`==…`, `SUMMARY:`, `file:line: runtime error:`), so the test is "any line the runtime did not write".
    if [ ${#SAN_FLAGS[@]} -gt 0 ] && grep -qvE '^(kama: |assertion failed)' "$TMP/$name.san" 2>/dev/null; then
        { echo "FAIL $name (sanitizer)"; head -20 "$TMP/$name.san"; } >"$out"; echo FAIL >"$res"; return
    fi

    if [ "$actual" = "$expected" ]; then
        echo "PASS $name (multi-file, exit $actual)" >"$out"; echo PASS >"$res"
    else
        echo FAIL >"$res"   # the verdict first, as in test_one
        { echo "FAIL $name (got $actual, expected $expected)"; stderr_tail "$TMP/$name.san"; } >"$out"
    fi
}

# An app fixture (`"kind": "app"`) builds as a program everywhere but on a device leg, where it runs as the app it is,
# through `kama run`: installed, started, served what it asks of std::app::runner (KR-397), its status the app's (on iOS
# the one the runtime leaves in the app's tmp/, KR-281 decision 10). On the iOS leg each single-file fixture that calls
# `std::app::run` runs as an app too, from a manifest the leg writes, so the loop's iOS arm (UIKit's run loop and a
# display link, decision 4) passes what every other host's does, beside the plain program the leg runs it as first.
# From a copy, so the run's `out/` stays out of the worktree. ONE AT A TIME, after the fan-out: a device shows one app in
# the foreground, and a second app's start sends the first to the background, which it hears as `Suspended`.
#
# On iOS an app may ask to be sent to the background and brought back, as a user leaves it and returns: it prints
# `kama-leg: background`, the leg opens Settings, and once the app prints `kama-leg: suspended` (it heard `Suspended`)
# the leg opens the app again, which brings the same process back (probe P23, 2026-11-26).
app_names=(); app_dirs=(); app_expected=()
app_one() {   # app_one <name> <project dir> <expected>: its line in $TMP/ap_<name>.out, its verdict in .res
    local name="$1" dir="$2" expected="$3" out="$TMP/ap_$1.out" res="$TMP/ap_$1.res" wd="$TMP/wa_$1" log="$TMP/$1.app"
    local actual id watch=""
    rm -rf "$wd"; mkdir -p "$wd"; cp -R "$dir" "$wd/app"; : >"$log"
    local on=(); [ "$IOS" = 1 ] && on=(--device "$IDEV")
    if [ "$IOS" = 1 ] && grep -rqF 'kama-leg: background' --include='*.kama' "$dir"; then
        id=$(sed -nE 's/.*"id": *"([^"]+)".*/\1/p' "$dir/kama.json" | head -1)
        ( until grep -qF 'kama-leg: background' "$log" 2>/dev/null; do sleep 0.2; done
          xcrun simctl launch "$IDEV" com.apple.Preferences >/dev/null 2>&1
          until grep -qF 'kama-leg: suspended' "$log" 2>/dev/null; do sleep 0.2; done
          xcrun simctl launch "$IDEV" "$id" >/dev/null 2>&1 ) &
        watch=$!
    fi
    watchdog_run "$wd/timed_out" "$KAMA" run "$wd/app/kama.json" "${ATARGET[@]}" ${on[@]+"${on[@]}"} >"$log" 2>&1; actual=$?
    [ -n "$watch" ] && { kill "$watch" 2>/dev/null; wait "$watch" 2>/dev/null; }
    if timed_out "$wd"; then { echo "FAIL $name (app: HUNG — killed after ${KAMA_FIXTURE_TIMEOUT}s)"; tail -20 "$log"; } >"$out"; echo FAIL >"$res"; return; fi
    # Each extension the app's manifest names (KR-281 decision 16) is registered with the simulator once it is installed.
    local missing="" x
    if [ "$IOS" = 1 ] && grep -qF '"extensions"' "$dir/kama.json"; then
        for x in $(/usr/bin/python3 -c 'import json, sys
a = json.load(open(sys.argv[1]))["app"]
print(" ".join(a["id"] + "." + e["name"] for e in a.get("ios", {}).get("extensions", [])))' "$dir/kama.json"); do
            xcrun simctl spawn "$IDEV" pluginkit -m -i "$x" 2>/dev/null | grep -qF "$x" || missing="$missing $x"
        done
    fi
    if [ -n "$missing" ]; then echo FAIL >"$res"; echo "FAIL $name (app: no extension registered as$missing)" >"$out"
    elif [ "$actual" = "$expected" ]; then echo "PASS $name (app, exit $actual)" >"$out"; echo PASS >"$res"
    else echo FAIL >"$res"; { echo "FAIL $name (app: got $actual, expected $expected)"; tail -20 "$log"; } >"$out"; fi
}
if [ "$IOS" = 1 ]; then
    for src in "$TESTS_DIR"/*.kama; do
        [ -e "$src" ] && selected "$src" || continue
        name="${src##*/}"; name="${name%.kama}"
        case "$SET_APP" in *"|$name|"*) ;; *) continue ;; esac
        [ "$(cat "$TMP/$name.res" 2>/dev/null)" = PASS ] || continue   # a skip, or a plain run that failed already
        mkdir -p "$TMP/as_$name/src"; cp "$src" "$TMP/as_$name/src/main.kama"
        printf '{ "name": "%s", "version": "1.0.0", "kind": "app", "entry": "src/main.kama", "source": "src",\n  "app": { "id": "dev.kama.test.%s", "label": "%s" },\n  "modules": { ".": { "visibility": "internal" } } }\n' \
            "${name//_/}" "${name//_/}" "$name" >"$TMP/as_$name/kama.json"
        app_names+=("$name"); app_dirs+=("$TMP/as_$name"); app_expected+=("$(<"$TESTS_DIR/$name.expect")")
    done
fi

phase_start "multi-file fixtures"
multi_pids=()
for dir in "$TESTS_DIR"/*.d; do
    [ -d "$dir" ] && selected "$dir" || continue
    if { [ "$ANDROID" = 1 ] || [ "$IOS" = 1 ]; } && [ -f "$dir/kama.json" ] && grep -qE '"kind": *"app"' "$dir/kama.json"; then
        name="${dir##*/}"; name="${name%.d}"
        if [ -f "$dir/expect" ]; then app_names+=("$name.d"); app_dirs+=("$dir"); app_expected+=("$(<"$dir/expect")")
        else echo "SKIP $name (no expect)" >"$TMP/md_$name.out"; echo SKIP >"$TMP/md_$name.res"; fi
        continue
    fi
    spawn multi_one "$dir"
    multi_pids+=($!)
done
if [ ${#multi_pids[@]} -gt 0 ]; then wait "${multi_pids[@]}" 2>/dev/null; fi
for dir in "$TESTS_DIR"/*.d; do
    [ -d "$dir" ] || continue
    name="${dir##*/}"; name="${name%.d}"
    [ -f "$TMP/md_$name.out" ] && cat "$TMP/md_$name.out"
    if [ -f "$TMP/md_$name.res" ]; then
        case "$(<"$TMP/md_$name.res")" in
            PASS) pass=$((pass+1));;
            FAIL) fail=$((fail+1));;
        esac
    elif selected "$dir" && ! printf '%s\n' ${app_names[@]+"${app_names[@]}"} | grep -qxF "$name.d"; then
        # see the single-file tally: no verdict is a failure (an app fixture's is the app phase's, below)
        echo "FAIL $name (no verdict — the harness worker running it ended without writing one)"; fail=$((fail+1))
    fi
done
phase_end

if [ ${#app_names[@]} -gt 0 ]; then
    phase_start "apps, one at a time"
    for i in "${!app_names[@]}"; do
        app_one "${app_names[$i]%.d}" "${app_dirs[$i]}" "${app_expected[$i]}"
        cat "$TMP/ap_${app_names[$i]%.d}.out"
        case "$(cat "$TMP/ap_${app_names[$i]%.d}.res" 2>/dev/null)" in
            PASS) pass=$((pass+1));;
            *) fail=$((fail+1));;
        esac
    done
    phase_end
fi

# Negative fixtures: tests/xfail/<name>.kama MUST FAIL to build (a clear compile-time
# rejection — this is how we guard "reject bad code" guarantees like const-correctness,
# access control, and use-after-move). Optional tests/xfail/<name>.msg holds a substring
# the compiler's error output must contain, so we assert the RIGHT error, not any failure.
#
# A fixture may also be a DIRECTORY, tests/xfail/<name>.d/, whose every .kama is passed to one build and
# whose message lives in `msg` beside them — the same shape tests/<name>.d/ uses for the positive leg.
# Some rejections need more than one file to be reachable at all: an import collision needs two modules
# to collide, and "does not export" needs a module that exists and declines to export the name. Those
# used to be spelled as one loose file importing sibling DIRECTORIES, which worked only because a loose
# build searched the filesystem — the behavior SPEC.md §Modules removes. Passing every source
# is the rule now, so the fixture has to be able to say what its sources are.
#
# Fanned out across NCPU like the single-file leg, and for the same reason: each fixture is an independent
# `kama build` into its own $TMP files. Serial, this leg was ~325 compiler processes run one at a time.
# Every POSITION a diagnostic names must be real: a file, and a line that file actually has. This is the
# cheap half of "nothing in the repo checks a diagnostic's line number" — it cannot tell a right line from
# a wrong-but-plausible one (DIAGNOSTIC_LINES below does that), but it is free here, because the build has
# already run and its stderr is already captured, and it applies to EVERY diagnostic of EVERY fixture
# rather than to the one each `.msg` happens to assert.
#
# It is not hypothetical. On the corpus it stood up on, it found 18 fixtures: 15 emitting a diagnostic with
# NO FILE NAME AT ALL (`:3:0: error: …` — `diagFile()` returned empty and nobody looked), 2 reporting line
# 0, which no file has, and one pointing at line 31 of a 19-line file. A reader sent to line 31 of a 19-line
# file learns that the compiler does not know where the mistake is; a wrong line inside the file merely
# misleads them quietly, which is worse but needs the golden record to catch.
#
# LC_ALL=C throughout: diagnostic text carries em-dashes and backticks, and a UTF-8 locale makes BSD sed
# and grep fail outright ("illegal byte sequence") on the very messages we are trying to read.
diag_position_faults() {   # diag_position_faults <errfile> <fixture.kama>...
    local err="$1" s sb slen; shift
    if LC_ALL=C grep -qE '^:[0-9]+:[0-9]+: ' "$err"; then echo "names NO FILE at all"; fi
    for s in "$@"; do
        # awk's NR, not `wc -l`: a last line with no newline is still a line a diagnostic can name, and
        # `wc -l` counts newlines — so a file ENDING mid-character (source_utf8_truncated) looked unreal.
        sb="${s##*/}"; slen=$(LC_ALL=C awk 'END { print NR }' "$s")
        LC_ALL=C awk -v sb="$sb" -v max="$slen" '
            { i = index($0, sb ":"); if (i == 0) next
              rest = substr($0, i + length(sb) + 1)
              if (rest !~ /^[0-9]+:/) next
              n = rest + 0
              if (n < 1 || n > max) seen[n] = 1 }
            END { for (n in seen) print sb ":" n " (the file has " max " lines)" }' "$err"
    done
}

# ...and the other half: the EXACT lines, which is the only way to catch a wrong line that happens to be
# inside the file. Measured on this corpus by rendering every diagnostic one line off: the range check
# above catches 77 of 557 fixtures, so 86% of an off-by-one walks straight through it.
#
# `tests/xfail/DIAGNOSTIC_LINES` records, per fixture, every `<file>:<line>:<col>` its diagnostics name. Only the
# fixture's OWN sources — a cascade into lib/std must not make this file churn when the stdlib is edited.
# Regenerate with `KAMA_UPDATE_DIAG_LINES=1 ./dev test` — or `… ./dev fixture xfail/<name>` for just that row —
# which writes it from this same extractor, so the record and the check cannot drift into two different ideas
# of what a position is.
#
# ⚠️ REGENERATING IS NOT A FIX. A row moves for exactly two reasons: the fixture was edited, or a
# diagnostic changed where it points. The second is the one this file exists to show you — READ THE DIFF
# and satisfy yourself each moved line is now MORE right, then commit it as part of that change.
#
# The COLUMN is recorded too (KR-196): a diagnostic that lost its column printed `file:line:0` for three refusals
# through 0.9.691, and only a line was held, so nothing noticed. A `:0` still in this file is a diagnostic that
# knows no column — visible, countable, and a row that moves when one is given.
diag_lines() {   # diag_lines <errfile> <fixture.kama>...  -> "a.kama:3:5 a.kama:7:0"
    local err="$1" s sb; shift
    for s in "$@"; do
        sb="${s##*/}"
        LC_ALL=C awk -v sb="$sb" '
            { i = index($0, sb ":"); if (i == 0) next
              rest = substr($0, i + length(sb) + 1)
              if (rest !~ /^[0-9]+:/) next
              ln = rest + 0; rest = substr(rest, index(rest, ":") + 1)
              # A diagnostic that prints no column at all (`file:7: error`) is recorded as its line alone.
              seen[sb ":" ln (rest ~ /^[0-9]+:/ ? ":" (rest + 0) : "")] = 1 }
            END { for (k in seen) print k }' "$err"
    done | sort -u | tr '\n' ' ' | sed 's/ *$//'
}

# The command that must refuse it: `kama build`, or `kama check` for a fixture with a `@test` function, since a build
# leaves those out before anything reads their types. Sets rc; reads xfail_one's own fsrcs, xwd, name and err.
xfail_judge() {
    # shellcheck disable=SC2086
    if LC_ALL=C grep -qE '^ *@test' $fsrcs; then "$KAMA" check "$@" >/dev/null 2>"$err"; rc=$?
    else "$KAMA" build "$@" -o "$xwd/$name" >/dev/null 2>"$err"; rc=$?; fi
}
xfail_one() {
    local src="$1" name out res err rc msg_file fsrcs faults got want dup
    name="${src##*/}"; name="${name%.kama}"; name="${name%.d}"
    out="$TMP/xf_$name.out"; res="$TMP/xf_$name.res"; err="$TMP/xf_$name.err"
    # ⚠️ Isolate each build in its own dir, for the SAME reason the positive leg does (see its comment):
    # the driver writes multi-unit intermediates to dirname(-o), and an imported module's `.c` is named
    # after the MODULE, so two fixtures importing the same stdlib module collide in a shared dir under
    # parallelism. This leg was pointing every build at `$TMP` itself, so every xfail fixture in flight
    # shared one directory. It bit as a FLAKE that looked like a compiler bug:
    #
    #   FAIL xfail/borrow_frozen_spawn (rejected, but error missing "is frozen by the enclosing `borrow`")
    #   kama: error: cannot write 'C:/msys64/tmp/tmp.…/std__ptr__ptr.c'
    #
    # The build DID fail, so `rc != 0` read as "rejected", and the message check then failed against an
    # I/O error instead of the diagnostic — reporting a borrow-checker miss that never happened. An xfail
    # still emits the stdlib modules' `.c` before its own unit is refused, which is why a leg where
    # nothing links is not exempt from this.
    #
    # ⚠️ HONEST LIMIT ON THE ATTRIBUTION: the race was NOT reproduced on demand. Building 78 xfail
    # fixtures that all import the same stdlib modules concurrently into one shared dir produced zero
    # I/O failures and zero missing `.msg` phrases. So the cause is INFERRED, from the failing path
    # (`$TMP/std__ptr__ptr.c` — a MODULE-named generated file sitting in exactly the directory this leg
    # shared) plus the structural argument the positive leg already makes, not demonstrated. The
    # isolation is correct either way and matches the positive leg; if this flake is ever seen again,
    # that is the evidence it was something else.
    local xwd="$TMP/xw_$name"; mkdir -p "$xwd"
    # One file, or every file of a .d directory. `sort` because the ORDER the operands are written in used
    # to be observable in the output, so a fixture must not depend on whatever order the filesystem hands
    # back. Less of that is true since §2e.26 — a build now sorts its units canonically and derives every
    # generated name from identity — but a diagnostic naming "the first declaration" still picks by unit
    # order, and `kama check` does not sort. Sorting here costs nothing and keeps the input stable too.
    if [ -d "$src" ]; then
        msg_file="$src/msg"
        fsrcs=$(find "$src" -name '*.kama' | sort)
        if [ -f "$src/kama.json" ]; then
            # A fixture WITH a manifest is named BY ITS MANIFEST — the same rule the POSITIVE .d leg
            # already follows, because the operand is the mode. Naming the .kama files instead is a LOOSE
            # build, which by design applies no manifest at all, so a rejection that needs one could never
            # fire: `visibility` would be read by nothing and the fixture would compile clean. This arm was
            # simply never added when 1c gave it to the positive leg.
            local proj="$src"
            if grep -q '"dependencies"' "$src/kama.json"; then
                # A path dependency needs its view built first, exactly as the positive leg builds it — in a
                # copy, so the worktree stays clean — or the rejection under test never gets the chance to fire
                # ("… declares dependencies but … .kama/deps is missing"). The positions are then the copy's.
                proj="$xwd/src"; cp -R "$src" "$proj"
                fsrcs=$(find "$proj" -name '*.kama' -not -path '*/.kama/*' | sort)
                if ! "$KAMA" pkg install "$proj/kama.json" >/dev/null 2>"$err"; then
                    { echo "FAIL xfail/$name (pkg install failed)"; cat "$err"; } >"$out"; echo FAIL >"$res"; return
                fi
            fi
            xfail_judge "$proj/kama.json"
        else
            # shellcheck disable=SC2086
            xfail_judge $fsrcs
        fi
    else
        msg_file="$TESTS_DIR/xfail/$name.msg"
        fsrcs="$src"
        xfail_judge "$src"
    fi
    if [ "$rc" -eq 0 ]; then
        echo "FAIL xfail/$name (compiled, but must be REJECTED)" >"$out"; echo FAIL >"$res"; return
    fi
    # A rejection must be CLEAN. Death by signal (>=128) is a compiler crash, and without this arm it
    # scored a PASS here — "did not build" was indistinguishable from "segfaulted", which is exactly how
    # three diagnose-then-dereference bugs sat green in this suite.
    if [ "$rc" -ge 128 ]; then
        { echo "FAIL xfail/$name (compiler CRASHED, signal $((rc-128)) — a rejection must be clean, not a crash)"
          head -2 "$err"; } >"$out"; echo FAIL >"$res"; return
    fi
    if [ -f "$msg_file" ] && ! grep -qF -e "$(cat "$msg_file")" "$err"; then
        { echo "FAIL xfail/$name (rejected, but error missing \"$(cat "$msg_file")\")"; head -2 "$err"; } >"$out"
        echo FAIL >"$res"; return
    fi
    # A rejection is an ERROR, and says so. The emitter used to stream `kama: warning: unsupported <msg>`
    # while filing the same defect as severity Error, so a build called a hard error a "warning" and a
    # single `kama check` printed both spellings on consecutive lines. Nothing in the suite noticed,
    # because every `.msg` matches the message BODY — the prefix was free to say anything at all. It is
    # asserted here rather than in a guard so that all 557 fixtures hold it down, not one hand-written case.
    if ! grep -q 'error:' "$err"; then
        { echo "FAIL xfail/$name (rejected, but no line says \`error:\` — a rejection must name itself one)"
          head -2 "$err"; } >"$out"; echo FAIL >"$res"; return
    fi
    if grep -qi 'warning' "$err"; then
        { echo "FAIL xfail/$name (rejected, but reported as a WARNING — a compiler that calls an error a"
          echo "  warning cannot be trusted about the errors it does report)"; grep -i warning "$err" | head -2; } >"$out"
        echo FAIL >"$res"; return
    fi
    # A rejection says each of kama's lines once. Up to 0.9.1027 a syntax error in a dependency's file printed twice
    # when the program imported a name from a sibling file, and nothing here could see it: a `.msg` is a substring,
    # and DIAGNOSTIC_LINES records each position once. Held to kama's own lines, those that start `kama:` or name a
    # `.kama` position: the C compiler's are not, since clang prints a source line again under each note about it.
    # `const ` is left out: a type and its read-only form are two instances of one declaration, and one mistake in it.
    dup=$(LC_ALL=C grep -E '^kama:|\.kama:[0-9]+:' "$err" | LC_ALL=C sed 's/const //g' | LC_ALL=C sort | LC_ALL=C uniq -d | head -1)
    if [ -n "$dup" ]; then
        { echo "FAIL xfail/$name (rejected, but prints the same line twice)"; echo "    $dup"; } >"$out"
        echo FAIL >"$res"; return
    fi
    # shellcheck disable=SC2086
    faults=$(diag_position_faults "$err" $fsrcs)
    if [ -n "$faults" ]; then
        { echo "FAIL xfail/$name (rejected, but a diagnostic points nowhere real)"
          printf '%s\n' "$faults" | sed 's/^/    /'
          head -3 "$err"; } >"$out"; echo FAIL >"$res"; return
    fi
    # shellcheck disable=SC2086
    got=$(diag_lines "$err" $fsrcs); [ -n "$got" ] || got="-"
    if [ "${KAMA_UPDATE_DIAG_LINES:-0}" = 1 ]; then
        printf '%s\t%s\n' "$name" "$got" >"$TMP/dl_$name"
    else
        want=$(LC_ALL=C awk -F'\t' -v n="$name" '$1 == n { print $2; found=1 } END { if (!found) print "\001" }' \
                   "$TESTS_DIR/xfail/DIAGNOSTIC_LINES")
        if [ "$want" = $'\001' ]; then
            { echo "FAIL xfail/$name (no row in tests/xfail/DIAGNOSTIC_LINES — a new fixture records its"
              echo "  diagnostic positions too; run: KAMA_UPDATE_DIAG_LINES=1 ./dev fixture xfail/$name)"
              echo "  this run saw: $got"; } >"$out"; echo FAIL >"$res"; return
        fi
        if [ "$want" != "$got" ]; then
            { echo "FAIL xfail/$name (a diagnostic MOVED)"
              echo "  recorded: $want"
              echo "  now:      $got"
              echo "  If the fixture was edited, regenerate. If it was not, a diagnostic changed where it"
              echo "  points — read the new line before accepting it. KAMA_UPDATE_DIAG_LINES=1 ./dev test"; } >"$out"
            echo FAIL >"$res"; return
        fi
    fi
    echo "PASS xfail/$name (rejected)" >"$out"; echo PASS >"$res"
}
phase_start "xfail fixtures"
xfail_pids=()
for src in "$TESTS_DIR"/xfail/*.kama "$TESTS_DIR"/xfail/*.d; do
    [ -e "$src" ] && selected "$src" || continue
    spawn xfail_one "$src"
    xfail_pids+=($!)
done
if [ ${#xfail_pids[@]} -gt 0 ]; then wait "${xfail_pids[@]}" 2>/dev/null; fi
phase_end
# Assemble the golden record from the per-fixture pieces the workers wrote. Sorted, so the file is stable
# regardless of which worker finished when, and a real diff is a real move.
if [ "${KAMA_UPDATE_DIAG_LINES:-0}" = 1 ]; then
    dl="$TESTS_DIR/xfail/DIAGNOSTIC_LINES"
    # A run narrowed to some fixtures rewrites THEIR rows and keeps every other one — so a new fixture's row
    # is `KAMA_UPDATE_DIAG_LINES=1 ./dev fixture xfail/<name>`, not a whole-suite run. Without this, a
    # filtered regenerate wrote a file holding only the rows it ran.
    : >"$TMP/dl_kept"
    if [ "$ONLY" != " " ] && [ -f "$dl" ]; then
        tab=$(printf '\t')
        grep -v '^#' "$dl" | while IFS= read -r row; do
            [ -n "$row" ] && [ ! -e "$TMP/dl_${row%%"$tab"*}" ] && printf '%s\n' "$row"
        done >"$TMP/dl_kept"
    fi
    { cat <<'HDR'
# Every <file>:<line>:<col> each tests/xfail fixture's diagnostics name — one row per fixture, "-" for none.
# GENERATED by `KAMA_UPDATE_DIAG_LINES=1 ./dev test`; the check that reads it lives in run_tests.sh.
#
# Why it exists: `.msg` asserts a MESSAGE, and nothing asserted a POSITION, so every fixture in this
# directory would have passed with every line wrong. The range check beside it catches only a line outside
# the file — measured at 77 of 557 fixtures for an off-by-one. This catches the other 86%.
#
# ⚠️ REGENERATING IS NOT A FIX. A row moves for two reasons: the fixture was edited, or a diagnostic
# changed where it points. The second is what this file is for — read the diff, satisfy yourself the new
# line is MORE right than the old one, and commit it with the change that moved it.
HDR
      LC_ALL=C sort "$TMP"/dl_* 2>/dev/null | grep -v '^$'; } > "$dl"
    echo "wrote $dl ($(grep -cv '^#' "$dl") rows) — READ THE DIFF; a moved line is a changed diagnostic."
fi
# Tally in fixture order, so output is identical to the serial version regardless of completion order.
for src in "$TESTS_DIR"/xfail/*.kama "$TESTS_DIR"/xfail/*.d; do
    [ -e "$src" ] && selected "$src" || continue
    name="${src##*/}"; name="${name%.kama}"; name="${name%.d}"
    [ -f "$TMP/xf_$name.out" ] && cat "$TMP/xf_$name.out"
    if [ "$(cat "$TMP/xf_$name.res" 2>/dev/null)" = "PASS" ]; then pass=$((pass+1)); else fail=$((fail+1)); fi
done

# Trap fixtures: tests/trap/<name>.kama MUST build, then ABORT at runtime — a clean trap that guards the
# "no undefined behavior" guarantee (integer divide-by-zero, INT_MIN/-1, shift-past-width, float->int
# overflow, signed overflow in a debug build, out-of-bounds index, panic/assert). Optional
# tests/trap/<name>.msg is a substring the stderr must contain (bounds/panic print "… out of bounds" /
# "kama: panic: …"; a bare __builtin_trap prints nothing — 12 of the 18 carry a .msg).
#
# ⚠️ These binaries are built WITHOUT $SAN_FLAGS, on every leg, on purpose. What is under test is a
# runtime TRAP, not memory safety; UBSan would intercept the very fault the fixture exists to cause, and
# ASan/TSan/MSan have nothing to say about it. That is a reason not to sanitize THESE binaries — it was
# read for a long time as a reason to skip the leg entirely, which is different and cost the san leg 18
# assertions it could have been making all along. Same for the exported *SAN_OPTIONS: inert here.
#
# THREE targets, three exit conventions, all three now asserted (they were `SKIP` until 2026-08-29):
#
#   posix    killed by a signal — exit >= 128 (__builtin_trap -> SIGTRAP/SIGILL, abort -> SIGABRT).
#   windows  NOT that: MSYS2's __builtin_trap does surface as 128+SIGILL, but abort() exits 127. So the
#            exit-code assertion weakens to "nonzero" and the .msg carries the weight — which is why it
#            is still worth running rather than skipping.
#   wasm     MEASURED 2026-08-29 in the container (emcc + node): all 18 fixtures exit rc=1, in two
#            classes, each identifiable on stderr — abort() prints its message and then
#            "Aborted(native code called abort())", while a bare trap raises "RuntimeError: unreachable".
#            ⚠️ rc=1 ALONE proves nothing: a kama program that simply `return 1`s from main also exits 1
#            under node, with empty stderr (probed). The RuntimeError is the whole discriminator — assert
#            both, never just the code. All 12 .msg substrings survive the emscripten stderr path.
#
# `ulimit -c 0` is best-effort core suppression (a pipe core_pattern ignores it, but those cores go
# unwritten to systemd-coredump anyway).
if [ "$WASM" = 1 ]; then TRAP_STYLE=wasm
elif [ "$ANDROID" = 1 ]; then TRAP_STYLE=posix   # the device's shell reports a signal as 128 + its number
elif [ "$IOS" = 1 ]; then TRAP_STYLE=posix       # simctl spawn reports a signal as 128 + its number (measured)
else case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) TRAP_STYLE=windows ;; *) TRAP_STYLE=posix ;; esac
fi
ulimit -c 0
for src in "$TESTS_DIR"/trap/*.kama; do
    [ -e "$src" ] && selected "$src" || continue
    name="${src##*/}"; name="${name%.kama}"
    # A stack-overflow diagnostic is the native runtime's (kama_fiber.h); a wasm stack is emscripten's to report.
    if [ "$TRAP_STYLE" = wasm ] && grep -qF 'stack overflow (' "$TESTS_DIR/trap/$name.msg" 2>/dev/null; then
        echo "SKIP trap/$name (stack overflow: native only)"; continue
    fi
    # The fiber seam has no wasm switch yet (as the positive and multi-file legs say): `spawn fiber` is refused there.
    if [ "$TRAP_STYLE" = wasm ] && grep -qE 'kama_(fiber|sched)\.h|spawn fiber' "$src"; then
        echo "SKIP trap/$name (fibers: no wasm switch yet)"; continue
    fi
    err="$TMP/trap_$name.err"
    tdir="$TMP/t_$name"; mkdir -p "$tdir"   # its own directory, to build into and to run in (see run_one)
    if [ "$TRAP_STYLE" = wasm ]; then
        if ! "$KAMA" build "$src" --target wasm --cc "${EMCC:-emcc}" -o "$tdir/$name.js" \
                >/dev/null 2>"$TMP/trap_$name.builderr"; then
            echo "FAIL trap/$name (wasm build failed)"; head -5 "$TMP/trap_$name.builderr"; fail=$((fail+1)); continue
        fi
        if warned "$TMP/trap_$name.builderr" "trap/$name"; then fail=$((fail+1)); continue; fi
        (cd "$tdir" && node --no-concurrent-recompilation "$tdir/$name.js") >/dev/null 2>"$err"; actual=$?
    else
        if ! "$KAMA" build "$src" ${ATARGET[@]+"${ATARGET[@]}"} -o "$tdir/$name" >/dev/null 2>"$TMP/trap_$name.builderr"; then
            echo "FAIL trap/$name (build failed)"; head -5 "$TMP/trap_$name.builderr"; fail=$((fail+1)); continue
        fi
        if warned "$TMP/trap_$name.builderr" "trap/$name"; then fail=$((fail+1)); continue; fi
        if [ "$ANDROID" = 1 ]; then device_run "$tdir/$name" "$err"
        elif [ "$IOS" = 1 ]; then xcrun simctl spawn "$IDEV" "$TMP/cdexec" "$tdir" "$tdir/$name" 2>"$err"; actual=$?
        else (cd "$tdir" && exec "$tdir/$name") 2>"$err"; actual=$?
        fi
    fi
    # The exit-code predicate is the ONLY thing that differs between targets; keep it that way.
    case "$TRAP_STYLE" in
        posix)
            [ "$actual" -ge 128 ] || {
                echo "FAIL trap/$name (exited $actual, expected a runtime trap)"; fail=$((fail+1)); continue; } ;;
        windows)
            [ "$actual" -ne 0 ] || {
                echo "FAIL trap/$name (exited 0, expected a runtime trap)"; fail=$((fail+1)); continue; } ;;
        wasm)
            if [ "$actual" -ne 1 ] || ! grep -qE 'Aborted\(native code called abort\(\)\)|RuntimeError: unreachable' "$err"; then
                echo "FAIL trap/$name (exited $actual with no wasm trap on stderr, expected a runtime trap)"
                head -2 "$err"; fail=$((fail+1)); continue
            fi ;;
    esac
    msg_file="$TESTS_DIR/trap/$name.msg"
    if [ -f "$msg_file" ] && ! grep -qF -e "$(cat "$msg_file")" "$err"; then
        echo "FAIL trap/$name (trapped, but stderr missing \"$(cat "$msg_file")\")"; head -2 "$err"; fail=$((fail+1)); continue
    fi
    echo "PASS trap/$name (trapped, exit $actual)"; pass=$((pass+1))
done

# Analysis-path agreement: `kama check` must reach the SAME accept/reject verdict as `kama build`.
#
# Why this leg exists. Everything above drives `kama build`; `kama check` runs a different entry point
# (`analyze()`) that the LANGUAGE SERVER also runs, and until this leg was added NOTHING in the suite
# executed it. Two whole classes of defect lived in that blind spot:
#   - a use-after-free in the reference index crashed `kama check` (and so the editor) on any file that
#     reached an emitter-synthesized type node — 45 fixtures, while the build leg stayed green; and
#   - a diagnostic recorded on only ONE of the two paths makes the editor call a file clean that the
#     compiler rejects (comptime evaluation errors did exactly that), which is the single worst thing a
#     language server can do.
# So: every positive fixture must pass `check`, and every negative fixture must fail it. `check` does no C
# compilation, so this is cheap and target-independent — it runs on every leg.
analysis_skip() {   # fixtures where `check` legitimately cannot match `build`
    # M7: a `comptime assert` over a layout kama has no model of — a `type extern value`'s, which is its C
    # header's (KR-94 models every other type) — lowers to a C11 `_Static_assert`. So the rejection comes from
    # the C compiler, which `check` never runs. This is not the hazard the leg guards against (a diagnostic kama
    # COULD give and drops on the check path); it is the documented cost of letting the target answer a target
    # question, and the docs say so at the surface. Adding an entry here is a deliberate act — read the note above.
    case "$1" in
        comptime_assert_extern_layout) return 0 ;;
        # The same cost for a `type extern value` field checked against its C header: the header's layout is
        # the C compiler's to read, so the mismatch is a `_Static_assert` only `kama build` reaches.
        extern_value_layout) return 0 ;;
        # And for a `type extern enum` held to its header (KR-55): the width is a `_Static_assert`, and a constant
        # the header does not define is refused by the C compiler naming it — both are the header's to answer.
        extern_enum_width|extern_enum_missing_constant) return 0 ;;
        # ...and for an `extern const` held to its header's size and kind (KR-56): the same `_Static_assert`.
        extern_const_width|extern_const_missing) return 0 ;;
        # ...and for a package's C calling its own `expose fn` against the header kama writes for it (KR-440): the
        # call is C's, so the C compiler refuses it, where `check` compiles no C.
        expose_dep_header_drift) return 0 ;;
    esac
    return 1
}
# This leg is ONE assertion, not one per fixture. It re-checks every fixture the suite already built, so
# counting each as a separate pass would double the headline number without doubling what is covered —
# the corpus is the same, only the entry point differs. A mismatch names the fixture; the tally is a
# single PASS/FAIL plus the sample size.
#
# BATCHED, then fanned out across NCPU. `kama check --each` runs N programs in ONE process, reusing the
# parsed prelude and the shared `std::` import closure across all of them — measured over this corpus:
# 909 programs re-parse the prelude 909 times and the ~106 distinct closure units 4,736 times. At NCPU=10
# this phase went 22 s -> 10 s, measured A/B on one binary via KAMA_NO_BATCH=1 below. (Standalone, with
# nothing else competing, the same corpus is 18.4 s -> 8.1 s wall and 157.6 s -> 55.7 s CPU.)
#
# The batch is only a fast PRE-FILTER. Anything that does not come back with the expected verdict — a
# disagreement, or no verdict at all because the process died partway — is re-run SOLO through the two
# one-file functions below, which stay the single source of truth for every message this leg prints. So:
#   * a crash still names its fixture and its signal (the batch loses the verdict, the solo re-run
#     reproduces it), which is the whole reason the xfail leg checks for signals at all;
#   * a MISMATCH message and its `head -3` diagnostics are byte-for-byte what they were unbatched, with
#     no need to demultiplex one process's stderr back into per-file slices.
# In the green case nothing is re-run, so the fidelity is free.
#
# Proof of equivalence, and the escape hatch: KAMA_NO_BATCH=1 restores the per-file path. Both were run
# over all 923 fixtures — identical exit codes, and each chunk's `--each` stderr byte-identical to the
# concatenation of its files' solo stderr:
#   ls tests/*.kama tests/xfail/*.kama > /tmp/f; split -l 32 /tmp/f /tmp/chunk.
#   for c in /tmp/chunk.*; do "$KAMA" check --each $(cat "$c"); done
# `kama check` judges a fixture for the target its leg built it for. A positive fixture is built for the leg's target:
# a declaration gated on the host is not the wasm or Android build's, and a wasm-leg run on a Windows host refused
# `net_ws_loopback`, which the wasm build had just run, because `std::app::quit` takes the Windows host's `uint32` code
# there and wasm's `uint8`. An xfail fixture is built for the host on every leg (it never links), so it is checked for
# the host: `comptime_sizeof_unknown_arch.d` picks `i386` through its manifest's `select`, which `--target wasm`
# overrides, so checked for wasm it was accepted while the host build refused it.
CK_TARGET=(${ATARGET[@]+"${ATARGET[@]}"})
if [ "$WASM" = 1 ]; then CK_TARGET=(--target wasm); fi
check_pos_one() {
    local src="$1" name
    name="${src##*/}"; name="${name%.kama}"
    if ! "$KAMA" check ${CK_TARGET[@]+"${CK_TARGET[@]}"} "$src" >/dev/null 2>"$TMP/ck_$name.err"; then
        { echo "  MISMATCH $name: builds, but \`kama check\` rejects it (the editor would show a clean file as broken)"
          head -3 "$TMP/ck_$name.err"; } >"$TMP/ck_$name.bad"
    fi
}
# A multi-file fixture is ONE program, so it is checked as one: its manifest when it has one, else every .kama
# under it, sorted — the operands both build legs use. A dependency fixture is checked in the copy
# `multi_one` ran `pkg install` in, since its `.kama/deps` view exists only there.
dir_operands() { if [ -f "$1/kama.json" ]; then echo "$1/kama.json"; else find "$1" -name '*.kama' | sort; fi; }
check_dir_pos_one() {
    local dir="$1" name src
    name="${dir##*/}"; name="${name%.d}"
    src="$dir"; [ -d "$TMP/wm_$name/src" ] && src="$TMP/wm_$name/src"
    # shellcheck disable=SC2046
    if ! "$KAMA" check ${CK_TARGET[@]+"${CK_TARGET[@]}"} $(dir_operands "$src") >/dev/null 2>"$TMP/ckdir_$name.err"; then
        { echo "  MISMATCH $name.d: builds, but \`kama check\` rejects it (the editor would show a clean program as broken)"
          head -3 "$TMP/ckdir_$name.err"; } >"$TMP/ckdir_$name.bad"
    fi
}
check_dir_neg_one() {
    local dir="$1" name ck_rc
    name="${dir##*/}"; name="${name%.d}"
    # shellcheck disable=SC2046
    "$KAMA" check $(dir_operands "$dir") >/dev/null 2>&1; ck_rc=$?
    if [ "$ck_rc" -eq 0 ]; then
        echo "  MISMATCH xfail/$name.d: \`kama build\` rejects it but \`kama check\` accepts it (the editor would show a broken program as clean)" >"$TMP/ckdir_x_$name.bad"
    elif [ "$ck_rc" -ge 128 ]; then
        echo "  MISMATCH xfail/$name.d: \`kama check\` CRASHED (signal $((ck_rc-128))) — the language server would die on this input" >"$TMP/ckdir_x_$name.bad"
    fi
}
check_neg_one() {
    local src="$1" name ck_rc
    name="${src##*/}"; name="${name%.kama}"
    "$KAMA" check "$src" >/dev/null 2>&1; ck_rc=$?
    if [ "$ck_rc" -eq 0 ]; then
        echo "  MISMATCH xfail/$name: \`kama build\` rejects it but \`kama check\` accepts it (the editor would show a broken file as clean)" >"$TMP/ckx_$name.bad"
    elif [ "$ck_rc" -ge 128 ]; then
        # `kama lsp` runs this analysis in-process on every keystroke, so a crash here kills the editor's
        # language server. Rejecting-by-crashing agreed with `build` and therefore used to pass silently.
        echo "  MISMATCH xfail/$name: \`kama check\` CRASHED (signal $((ck_rc-128))) — the language server would die on this input" >"$TMP/ckx_$name.bad"
    fi
}
# Split a fixture list into chunks and LAUNCH one `kama check --each` per chunk into the shared pool.
# Chunked at 32: big enough that the shared `std::` closure is parsed ~29 times instead of ~909, small
# enough that `gate` still load-balances and one crash costs one chunk.
#
# Launch and collect are separate so the POSITIVE and NEGATIVE lists occupy ONE pool with one barrier.
# Draining them in sequence leaves a straggler in each of the two waves: 11 s that way, 10 s pooled.
CKB_PIDS=()
# One chunk, as its own job — a function so it can go through `spawn`, which takes a command and not a
# redirection. Unquoted `$(cat …)` on purpose: one argument per path. No fixture path contains whitespace,
# and the collect step re-runs anything that does not come back with a verdict, so a pathological name
# degrades to the unbatched path rather than to a wrong answer.
# `check_batch_one <chunk> <tag>`: the positive chunks for the leg's target, the negative ones for the host (above).
check_batch_one() {
    if [ "$2" = pos ]; then "$KAMA" check ${CK_TARGET[@]+"${CK_TARGET[@]}"} --each $(cat "$1") >"$1.v" 2>/dev/null
    else "$KAMA" check --each $(cat "$1") >"$1.v" 2>/dev/null; fi
}
check_batch_launch() {
    local list="$1" tag="$2" c
    split -l 32 "$list" "$TMP/ckb_${tag}." 2>/dev/null || true
    for c in "$TMP/ckb_${tag}."*; do
        [ -e "$c" ] || continue
        case "$c" in *.v) continue;; esac
        spawn check_batch_one "$c" "$tag"
        CKB_PIDS+=($!)
    done
}
# Echo back the fixtures whose verdict is not $2 (the expected per-file exit code), including any the
# batch never reported. The caller re-runs exactly that set solo.
check_batch_redo() {
    local list="$1" want="$2" tag="$3"
    : >"$TMP/ckb_${tag}.verdicts"
    cat "$TMP/ckb_${tag}."*.v 2>/dev/null >>"$TMP/ckb_${tag}.verdicts"
    # One awk pass rather than a lookup per fixture: `<rc> <path>` verdicts in, the paths that did not
    # answer `want` out, in list order. Keyed on FILENAME rather than the usual NR==FNR, which silently
    # reads the LIST's first line as a verdict when the verdicts file is empty — i.e. exactly when every
    # chunk died, which is the one case this leg must not under-report.
    awk -v want="$want" -v vf="$TMP/ckb_${tag}.verdicts" \
        'FILENAME == vf { v[$2] = $1; next } { if (!($0 in v) || v[$0] != want) print }' \
        "$TMP/ckb_${tag}.verdicts" "$list"
}

ck_pos=0; ck_neg=0; ck_bad=0
phase_start "analysis agreement"
: >"$TMP/ck_pos.list"; : >"$TMP/ck_neg.list"
for src in "$TESTS_DIR"/*.kama; do
    [ -e "$src" ] || continue
    name="${src##*/}"; name="${name%.kama}"
    [ -f "$TMP/$name.res" ] && [ "$(cat "$TMP/$name.res")" = "PASS" ] || continue   # only fixtures that built
    ck_pos=$((ck_pos+1))
    echo "$src" >>"$TMP/ck_pos.list"
done
# Single-file fixtures in the batch. A .d fixture is one program over SEVERAL files, and the batch checks
# each operand as its own program — the rejection a .d asserts (a collision between two modules, a module
# declining to export) exists only in the combined program, so batching its files would assert nothing and
# report a confident pass. The .d fixtures are checked whole, below. (They used to be skipped outright, on
# the belief that `kama check` takes one file; it takes a program, and KR-46 needed a generic body's
# `check`/`build` disagreement asserted over the multi-file fixtures that exhibit it.)
for src in "$TESTS_DIR"/xfail/*.kama; do
    [ -e "$src" ] && selected "$src" || continue
    name="${src##*/}"; name="${name%.kama}"
    if analysis_skip "$name"; then echo "  SKIP xfail/$name (rejected by the C compiler, not by kama)"; continue; fi
    ck_neg=$((ck_neg+1))
    echo "$src" >>"$TMP/ck_neg.list"
done

if [ -n "${KAMA_NO_BATCH:-}" ]; then      # the escape hatch: every fixture its own process, as before
    cp "$TMP/ck_pos.list" "$TMP/ck_pos.redo"; cp "$TMP/ck_neg.list" "$TMP/ck_neg.redo"
else
    check_batch_launch "$TMP/ck_pos.list" pos
    check_batch_launch "$TMP/ck_neg.list" neg
    # `"${arr[@]}"` on an EMPTY array is an unbound-variable error under `set -u` on bash 3.2 (macOS), and
    # a bare `wait` would block on the never-exiting echo helpers — so gate on the count, as line 293 does.
    if [ ${#CKB_PIDS[@]} -gt 0 ]; then wait "${CKB_PIDS[@]}" 2>/dev/null; fi
    check_batch_redo "$TMP/ck_pos.list" 0 pos >"$TMP/ck_pos.redo"   # a positive must exit 0
    check_batch_redo "$TMP/ck_neg.list" 1 neg >"$TMP/ck_neg.redo"   # a negative must exit nonzero
fi

# Solo re-runs: normally empty. These produce every message this leg prints, batched or not.
ck_pids=()
for dir in "$TESTS_DIR"/*.d; do
    [ -d "$dir" ] || continue
    name="${dir##*/}"; name="${name%.d}"
    [ -f "$TMP/md_$name.res" ] && [ "$(cat "$TMP/md_$name.res")" = "PASS" ] || continue   # only programs that built
    ck_pos=$((ck_pos+1)); spawn check_dir_pos_one "$dir"; ck_pids+=($!)
done
for dir in "$TESTS_DIR"/xfail/*.d; do
    [ -d "$dir" ] && selected "$dir" || continue
    name="${dir##*/}"; name="${name%.d}"
    if analysis_skip "$name"; then echo "  SKIP xfail/$name.d (rejected by the C compiler, not by kama)"; continue; fi
    ck_neg=$((ck_neg+1)); spawn check_dir_neg_one "$dir"; ck_pids+=($!)
done
while read -r src; do [ -n "$src" ] || continue; spawn check_pos_one "$src"; ck_pids+=($!); done <"$TMP/ck_pos.redo"
while read -r src; do [ -n "$src" ] || continue; spawn check_neg_one "$src"; ck_pids+=($!); done <"$TMP/ck_neg.redo"
if [ ${#ck_pids[@]} -gt 0 ]; then wait "${ck_pids[@]}" 2>/dev/null; fi   # normally EMPTY — see above
phase_end
# Report mismatches in fixture order — a MISMATCH names the fixture, so stable ordering keeps a diff of two
# runs meaningful.
for f in "$TMP"/ck_*.bad "$TMP"/ckx_*.bad "$TMP"/ckdir_*.bad; do
    [ -e "$f" ] || continue
    cat "$f"; ck_bad=$((ck_bad+1))
done
if [ "$ck_bad" -eq 0 ]; then
    echo "PASS analysis agreement ($ck_pos accepted + $ck_neg rejected, kama check matches kama build)"
    pass=$((pass+1))
else
    echo "FAIL analysis agreement ($ck_bad mismatch(es) across $((ck_pos+ck_neg)) fixtures)"
    fail=$((fail+1))
fi

# Report-only timing summary (never affects pass/fail). Total suite wall-clock + the slowest fixtures, so a
# creeping compile cost is visible as the suite grows. Skipped if EPOCHREALTIME was unavailable (all 0 ms).
suite_ms=$(( $(now_ms) - suite_start ))
timed=$(ls "$TMP"/*.ms 2>/dev/null | wc -l | tr -d ' ')
if [ "$timed" -gt 0 ] && [ "$suite_ms" -gt 0 ]; then
    echo "----"
    printf 'timing: suite %d.%03ds wall, %d fixtures timed (build+run). slowest:\n' \
        $((suite_ms/1000)) $((suite_ms%1000)) "$timed"
    # Builtins alone: a `cat` and a `basename` for each fixture took minutes on Windows, after the last test.
    for f in "$TMP"/*.ms; do read -r ms <"$f"; nm="${f##*/}"; printf '%s %s\n' "$ms" "${nm%.ms}"; done \
        | sort -rn | head -15 | while read -r ms nm; do printf '  %6d ms  %s\n' "$ms" "$nm"; done
fi

echo "----"
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
