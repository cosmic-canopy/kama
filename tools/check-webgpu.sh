#!/bin/sh
# check-webgpu.sh — the WebGPU example and the `--webgpu` link gate stay buildable (KR-188).
#
# Nothing else reaches either. The example is an ordinary project (examples/webgpu/kama.json: its platform layer is
# its own `csources`, gated by fact, and nothing in the compiler knows about it) and the smoke is a loose file;
# neither is a fixture, because a real build needs the wgpu-native SDK (tools/fetch-webgpu.sh) and, for the
# window, GLFW. So this does what every host can — `kama check` both, natively and for wasm, which needs neither —
# and, where the SDK is present, builds and runs the smoke (a windowless instance create), and where GLFW is too,
# builds the example natively. It does not run the example: that opens a window.
#
# check-legs: native wasm
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"          # exports $KAMA (absolute; never the ./kama symlink — see AGENTS.md)

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-webgpu: FAIL — $1" >&2; sed -n '1,20p' "$tmp/log" >&2; exit 1; }

for t in host wasm; do
    if [ "$t" = wasm ]; then set -- --target wasm; else set --; fi
    "$KAMA" check "$ROOT/examples/webgpu/kama.json" "$@" > "$tmp/log" 2>&1 || fail "examples/webgpu does not check ($t)"
    "$KAMA" check "$ROOT/tests/webgpu/smoke.kama" "$@" > "$tmp/log" 2>&1 || fail "tests/webgpu/smoke.kama does not check ($t)"
done
said="example and smoke check for native and wasm"

# The SDK is looked for beside the COMPILER, never in the current directory (KR-518): a build typed in a folder that
# held a `third_party/wgpu/` read that folder's, and one typed anywhere but the checkout's root said the SDK was
# missing. The stand-in here is an #error, so reading it is loud. A checkout's compiler finds the checkout's SDK or
# names the checkout's fetch script; an installed one, which ships no tools/, names $KAMA_WGPU_DIR and no script.
leaf=$(sh "$ROOT/tools/platform.sh")
for d in "$leaf" "$leaf-msvc"; do
    mkdir -p "$tmp/cwd/third_party/wgpu/$d/include/webgpu"
    echo '#error kama read the stand-in SDK in the current directory' > "$tmp/cwd/third_party/wgpu/$d/include/webgpu/webgpu.h"
done
if ( cd "$tmp/cwd" && unset KAMA_WGPU_DIR && "$KAMA" build "$ROOT/tests/webgpu/smoke.kama" --webgpu -o "$tmp/cwd/smoke" ) \
    > "$tmp/log" 2>&1; then :
elif grep -q 'stand-in' "$tmp/log"; then fail "a --webgpu build read the current directory's third_party/wgpu"
else grep -q 'needs the wgpu-native SDK' "$tmp/log" && grep -q '/tools/fetch-webgpu.sh' "$tmp/log" \
    || fail "a checkout's compiler, outside the checkout, did not name the checkout's fetch script"
fi
mkdir -p "$tmp/inst/bin" "$tmp/inst/include"
cp "$KAMA" "$tmp/inst/bin/kama"
cp "$ROOT"/include/*.h "$tmp/inst/include/"
if ( cd "$tmp/cwd" && unset KAMA_WGPU_DIR && "$tmp/inst/bin/kama" build "$ROOT/tests/webgpu/smoke.kama" --webgpu -o "$tmp/cwd/smoke" ) \
    > "$tmp/log" 2>&1; then fail "an installed kama built --webgpu with no SDK"
elif grep -q 'stand-in' "$tmp/log"; then fail "an installed kama read the current directory's third_party/wgpu"
fi
grep -q 'KAMA_WGPU_DIR' "$tmp/log" && ! grep -q 'fetch-webgpu' "$tmp/log" \
    || fail "an installed kama's refusal names a script it does not ship, or not \$KAMA_WGPU_DIR"
said="$said; the SDK is found beside the compiler, not the current directory"

# The wasm LINK, where emscripten is installed (the wasm leg's image and CI's wasm job have it). `--webgpu` pulls
# emscripten's WebGPU port, and its releases since Dawn v20260423 are C++ inside and refuse a C link ("emdawnwebgpu
# requires C++"), so the driver links such a build with DEFAULT_TO_CXX. `kama check` never links, so only a build
# sees it; the port is fetched once into emscripten's cache.
if command -v "${EMCC:-emcc}" >/dev/null 2>&1; then
    mkdir -p "$tmp/wasm"
    "$KAMA" build "$ROOT/tests/webgpu/smoke.kama" --target wasm --webgpu -o "$tmp/wasm/smoke.html" > "$tmp/log" 2>&1 \
        || fail "the smoke does not link for wasm with --webgpu"
    said="$said; the wasm smoke linked"
fi

# The MSVC ABI's drop sits beside the host's as `<platform>-msvc` (KR-462 decision 9) and links through its DLL's import
# library. PE has no rpath, so the DLL goes beside the program, as a shipped one's does.
wm=$ROOT/third_party/wgpu/$leaf-msvc
if [ -z "${KAMA_WGPU_DIR:-}" ] && [ -f "$wm/include/webgpu/webgpu.h" ]; then
    mkdir -p "$tmp/msvc"
    "$KAMA" build "$ROOT/tests/webgpu/smoke.kama" --target "${leaf##*-}-windows-msvc" --webgpu -o "$tmp/msvc/smoke.exe" \
        > "$tmp/log" 2>&1 || fail "the smoke does not build against the MSVC drop"
    cp "$wm/lib/wgpu_native.dll" "$tmp/msvc/"
    "$tmp/msvc/smoke.exe" > "$tmp/log" 2>&1 || fail "the msvc smoke exited non-zero"
    grep -q 'kama webgpu smoke:' "$tmp/log" || fail "the msvc smoke printed nothing it promises"
    said="$said; the msvc smoke built and ran"
fi

wgpu=${KAMA_WGPU_DIR:-$ROOT/third_party/wgpu/$leaf}   # per platform, as the driver reads it
if [ ! -f "$wgpu/include/webgpu/webgpu.h" ]; then
    echo "check-webgpu: PASS ($said; no wgpu-native SDK — builds skipped, tools/fetch-webgpu.sh fetches it)"
    exit 0
fi
"$KAMA" build "$ROOT/tests/webgpu/smoke.kama" --webgpu -o "$tmp/smoke" > "$tmp/log" 2>&1 || fail "the smoke does not build against the SDK"
"$tmp/smoke" > "$tmp/log" 2>&1 || fail "the smoke exited non-zero"
grep -q 'kama webgpu smoke:' "$tmp/log" || fail "the smoke printed nothing it promises"
said="$said; smoke built and ran"

glfw=""
for d in /opt/homebrew/include /usr/local/include /usr/include /ucrt64/include; do
    [ -f "$d/GLFW/glfw3.h" ] && glfw=$d && break
done
if [ -z "$glfw" ]; then
    echo "check-webgpu: PASS ($said; no GLFW — the example's native build skipped)"
    exit 0
fi
"$KAMA" build "$ROOT/examples/webgpu/kama.json" -o "$tmp/triangle" > "$tmp/log" 2>&1 || fail "examples/webgpu does not build natively"
[ -x "$tmp/triangle" ] || [ -x "$tmp/triangle.exe" ] || fail "examples/webgpu built no executable"
echo "check-webgpu: PASS ($said; example built natively against $glfw)"
