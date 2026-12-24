#!/bin/sh
# check-wipe.sh — `kama_wipe`'s zeros survive the optimizer (KR-271).
#
# What it guards. `std::memory::wipe` and the `Wiping` allocator rest on one promise: the stores that zero a secret
# are not removed. A store to memory nobody reads again is dead, and clang -O2 removes it: a `memset` just before
# `free` compiled to a bare `jmp free` on x86-64, `b free` on aarch64 and `call free` on wasm32 (measured, 0.9.1143),
# and a stack key's zeroing loop vanished whole. `kama_wipe` (include/kama_runtime.h) follows its `memset` with an
# empty asm statement that takes the pointer and clobbers memory, and that keeps the stores. No fixture can see this:
# a program cannot read memory after it is freed without undefined behaviour. So this reads the compiled code.
#
# Two functions, the same but for the wipe, compiled at -O2 to LLVM IR for the host:
#   wiped  `kama_wipe(p, 64); free(p);`  — its memset must still be there;
#   plain  `memset(p, 0, 64); free(p);`  — the control: its memset must be gone, or this probe no longer shows the
#          elision it exists to catch (a compiler change, to look at before trusting the guard again).
# RED with the barrier taken out of kama_wipe (measured when the guard was written).
#
# SKIPS, visibly, where there is no clang: the IR is clang's. The C compiler kama uses on every target it builds is
# clang (or gcc, whose asm barrier is the same statement).
#
# check-legs: native
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"          # kama_rm_tree
CLANG=${CLANG:-clang}
if ! command -v "$CLANG" >/dev/null 2>&1; then
    echo "SKIP check-wipe (no clang on PATH — the guard reads clang's IR)"
    exit 0
fi

TMP=$(mktemp -d)
trap 'kama_rm_tree "$TMP"' EXIT INT TERM

cat > "$TMP/wipe.c" <<'EOF'
#include "kama_runtime.h"
extern void free(void*);
extern void* memset(void*, int, size_t);
void wiped(unsigned char* p) { p[0] = 1; kama_wipe(p, 64); free(p); }
void plain(unsigned char* p) { p[0] = 1; memset(p, 0, 64); free(p); }
EOF

if ! "$CLANG" -O2 -S -emit-llvm -w -I "$ROOT/include" "$TMP/wipe.c" -o "$TMP/wipe.ll" 2> "$TMP/err"; then
    echo "check-wipe: FAILED — the probe did not compile:" >&2
    cat "$TMP/err" >&2
    exit 1
fi

# The body of one function in the IR: from its `define` line to the closing brace.
body() { awk -v f="@$1(" 'index($0, "define") == 1 && index($0, f) { on = 1 } on { print } on && /^}/ { exit }' "$TMP/wipe.ll"; }
zeroes() { body "$1" | grep -cE 'llvm\.memset|store .* 0, ptr|store <[0-9]+ x i[0-9]+> zeroinitializer' || true; }

fail=0
if [ "$(zeroes wiped)" -eq 0 ]; then
    echo "check-wipe: FAILED — kama_wipe's zeros were removed before free at -O2: the barrier no longer holds them" >&2
    body wiped >&2
    fail=1
fi
if [ "$(zeroes plain)" -ne 0 ]; then
    echo "check-wipe: FAILED — a plain memset before free survived -O2, so this probe no longer shows the elision it" \
         "guards against: look at what the compiler does now before trusting the guard" >&2
    body plain >&2
    fail=1
fi
[ "$fail" -eq 0 ] || exit 1
echo "check-wipe: PASS (kama_wipe's zeros stay before free at -O2; a plain memset there is removed)"
