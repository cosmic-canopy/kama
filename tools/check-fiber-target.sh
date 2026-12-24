#!/bin/sh
# check-fiber-target.sh — `spawn fiber` where kama has no fiber switch is refused with a sentence, never left to the C
# compiler (KR-3). The switch (include/kama_fiber.h) is written for x86-64, arm64, x86 and riscv64, and Windows has
# its own fibers; wasm runs fibers over JSPI, a later step (docs/design/fibers.md decision 4), and bare metal is
# KR-233. No fixture leg sees this: the wasm leg skips every fiber fixture, and none builds for bare metal or for an
# arch without a switch — so the refusals, and the targets that must NOT be refused, are held down here.
#
# The same switch makes a job's or a chunk's stated stack (`stack:`, KR-3 decision 8), and where there is none that stack is a
# thread the caller starts instead (include/kama_pool.h). Both lowerings run every stack fixture alike, so only the C tells
# which a target got: a switched target hands the pool `kama_job_stack_run`, and wasm and an unswitched arch start threads.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-fiber-target: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-fiber-target: FAIL — $1" >&2; [ $# -lt 2 ] || sed 's/^/  /' "$2" >&2; exit 1; }

cat > "$tmp/f.kama" <<'KAMA'
import { std::concurrent::Fiber };
fn void tick(int32 n) { }
fn uint8 main() { scope { spawn fiber tick(n: 1); } return 0; }
KAMA

for t in x86_64-unknown-linux-gnu aarch64-unknown-linux-gnu riscv64gc-unknown-linux-gnu i686-unknown-linux-gnu \
         x86_64-pc-windows-gnu; do
    "$KAMA" check "$tmp/f.kama" --target "$t" >/dev/null 2>"$tmp/ok.err" || fail "--target $t refused a fiber spawn:" "$tmp/ok.err"
done

refused() {   # <target> <the sentence it must say>
    if "$KAMA" check "$tmp/f.kama" --target "$1" >/dev/null 2>"$tmp/t.err"; then fail "--target $1 accepted a fiber spawn"; fi
    grep -qF "$2" "$tmp/t.err" || fail "--target $1 refused it without saying why:" "$tmp/t.err"
}
refused WASM "fibers on wasm run over JSPI"
refused thumbv7em-none-eabihf "fibers on bare metal are not built yet (KR-233)"
refused powerpc64le-unknown-linux-gnu "kama has no fiber switch for \`powerpc64le\`"

cat > "$tmp/s.kama" <<'KAMA'
import { std::collections::View };
fn void bump(ref int32 n) { n = n + 1; }
fn uint8 main() {
    InlineArray<int32>#(2) xs = [1, 2];
    parallel_for (ref int32 x in xs, chunks: 2, stack: 1048576) { x = x + 1; }
    int32 n = 0;
    scope { spawn job(stack: 1048576) bump(n: ref n); }
    return cast<uint8>(n);
}
KAMA
stated() {   # <target> <switch|thread>
    "$KAMA" transpile "$tmp/s.kama" --target "$1" -o "$tmp/s.c" >/dev/null 2>"$tmp/s.err" || fail "--target $1 refused a stated stack:" "$tmp/s.err"
    n=$(grep -c "kama_job_stack_run" "$tmp/s.c" || true); t=$(grep -cE "kama_job_threads_run|kama_job_thread_start" "$tmp/s.c" || true)
    if [ "$2" = switch ]; then [ "$n" = 2 ] && [ "$t" = 0 ] || fail "--target $1 did not run its stated stacks through the switch ($n switched, $t threaded)"
    else [ "$n" = 0 ] && [ "$t" = 2 ] || fail "--target $1 did not run its stated stacks on threads ($n switched, $t threaded)"; fi
}
for t in x86_64-unknown-linux-gnu aarch64-unknown-linux-gnu riscv64gc-unknown-linux-gnu i686-unknown-linux-gnu \
         x86_64-pc-windows-gnu; do stated "$t" switch; done
stated WASM thread
stated powerpc64le-unknown-linux-gnu thread

echo "check-fiber-target: PASS (five switched targets build a fiber spawn and switch to a stated stack; wasm, bare metal and an"
echo "  unswitched arch refuse the spawn, and the two with threads start one for a stated stack)"
