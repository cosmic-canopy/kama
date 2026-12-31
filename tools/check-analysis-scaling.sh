#!/bin/sh
# check-analysis-scaling.sh — analysis of an operator chain stays proportional to the same work as statements.
#
# What it guards (KR-78). `f(x: x) + f(x: x) + …` in ONE expression grew as roughly n^3.5 in `kama check`:
# 0.43 s at 40 terms, 1.9 s at 60, 3.2 s at 70 (0.9.423, single file), while the SAME calls written as that
# many statements stayed at 0.02 s. The three expression classifiers — `typeOfExpr`, `exprClass`,
# `exprIsString` — each ask about an operator's operands, every level of the chain asked about its whole
# subtree, and every answer below it was recomputed per ask. The LSP re-analyzes on each keystroke, so a
# long arithmetic expression (engine math) felt it first. The fix is a memo per OUTERMOST classifier query
# (`ClassifierMemo` in kama.cemit.h); the corpus transpiled byte-identical with and without it.
#
# How it measures, and why a RATIO. The pool runs guards in parallel on a machine that drifts, so an
# absolute bound would be a flake generator. Instead it times the chain against its own linear reference —
# the same 60 calls as 60 statements, the same parse size — best of three each, back to back, so load moves
# both numbers together. Measured on 0.9.424: ~1.8×. Before the fix: ~80×. The bound is 10×, far from both.
# Each run is capped, so a regression fails in seconds instead of stalling the pool.
#
# The long chains (KR-304), held to the same ratio at 4,000 terms: a chain of names, of literals, and one as a compound
# store's value. Each lowers flat, and each went quadratic again when a predicate asked at every link walked everything
# under it: the literal fold's width since 0.9.893 (22 s at 8,000 terms), and operand order in 0.9.1056 (13 s at 4,000
# names; 31 s at 8,000 as `x += …`). Measured fixed, each is ~1x its statements; broken, 28x to 65x.
#
# Nested handles (KR-532): what a type is through `const` is made from what each of its arguments is, and until 0.9.1504 each
# level asked for the level below several times over, so `DynamicArray<Shared<DynamicArray<Shared<…>>>>` cost 3.5x more per
# level: 66 s at six. Five levels are timed against three. Measured fixed, 1.8x to 2.5x; broken, 10x to 13x. The bound is 6x.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-analysis-scaling: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d); trap 'kama_rm_tree "$tmp"' EXIT
N=60
BOUND=10
CAP=20   # seconds per run; the old shape took ~1.9 s here, so only a far worse regression reaches it

{ echo 'fn int32 f(int32 x) { return x; }'
  printf 'fn uint8 main() { int32 x = 1; int32 s = f(x: x)'
  i=1; while [ $i -lt $N ]; do printf ' + f(x: x)'; i=$((i+1)); done
  echo "; return cast<uint8>(s - $N); }"; } > "$tmp/chain.kama"
{ echo 'fn int32 f(int32 x) { return x; }'
  printf 'fn uint8 main() { int32 x = 1; int32 s = f(x: x);'
  i=1; while [ $i -lt $N ]; do printf ' s = s + f(x: x);'; i=$((i+1)); done
  echo " return cast<uint8>(s - $N); }"; } > "$tmp/stmts.kama"

# best <file>: the fastest of three `kama check` runs, in seconds; "cap" if one hit the cap or failed.
best() {
    perl -MTime::HiRes=time -e '
        my ($kama, $file, $cap) = @ARGV; my $best;
        for (1..3) {
            my $t0 = time;
            my $pid = fork // die "fork: $!";
            if (!$pid) { open STDOUT, ">", "/dev/null"; open STDERR, ">", "/dev/null"; exec $kama, "check", $file; exit 127 }
            local $SIG{ALRM} = sub { kill "KILL", $pid; waitpid $pid, 0; print "cap\n"; exit 0 };
            alarm $cap; waitpid $pid, 0; alarm 0;
            if ($? != 0) { print "cap\n"; exit 0 }
            my $dt = time - $t0; $best = $dt if !defined $best || $dt < $best;
        }
        printf "%.4f\n", $best;' "$KAMA" "$1" "$CAP"
}

ts=$(best "$tmp/stmts.kama")
tc=$(best "$tmp/chain.kama")
if [ "$ts" = cap ]; then echo "check-analysis-scaling: FAIL — the $N-statement reference did not check cleanly" >&2; exit 1; fi
if [ "$tc" = cap ]; then
    echo "check-analysis-scaling: FAIL — a $N-term operator chain did not finish \`kama check\` in ${CAP}s (KR-78)" >&2
    exit 1
fi
ratio=$(awk -v c="$tc" -v s="$ts" 'BEGIN { printf "%.1f", c / s }')
if awk -v r="$ratio" -v b="$BOUND" 'BEGIN { exit !(r >= b) }'; then
    echo "check-analysis-scaling: FAIL — a $N-term operator chain took ${tc}s against ${ts}s for the same" >&2
    echo "  calls as statements (${ratio}x, bound ${BOUND}x). Analysis is re-walking an operator's subtree at" >&2
    echo "  every level again — see ClassifierMemo in src/kama.cemit.h and KR-78 in the git log." >&2
    exit 1
fi

# long <name> <declarations> <first> <link> <statement-prefix>: a LONG-term chain `<first> + <link> + …` against the
# same terms as statements, under the same bound.
LONG=4000
long() {
    { printf 'fn uint8 main() { %s %s' "$2" "$3"
      i=1; while [ $i -lt $LONG ]; do printf ' + %s' "$4"; i=$((i+1)); done
      echo '; return cast<uint8>(s & 1); }'; } > "$tmp/$1.chain.kama"
    { printf 'fn uint8 main() { %s %s;' "$2" "$5"
      i=1; while [ $i -lt $LONG ]; do printf ' s = s + %s;' "$4"; i=$((i+1)); done
      echo ' return cast<uint8>(s & 1); }'; } > "$tmp/$1.stmts.kama"
    ls=$(best "$tmp/$1.stmts.kama"); lc=$(best "$tmp/$1.chain.kama")
    if [ "$ls" = cap ] || [ "$lc" = cap ]; then
        echo "check-analysis-scaling: FAIL — a $LONG-term chain of $1 (or its statements) did not check in ${CAP}s (KR-304)" >&2
        exit 1
    fi
    r=$(awk -v c="$lc" -v s="$ls" 'BEGIN { printf "%.1f", c / s }')
    if awk -v r="$r" -v b="$BOUND" 'BEGIN { exit !(r >= b) }'; then
        echo "check-analysis-scaling: FAIL — a $LONG-term chain of $1 took ${lc}s against ${ls}s as statements (${r}x," >&2
        echo "  bound ${BOUND}x). Something asked at every link walks everything under it (KR-304, emitLongChain)." >&2
        exit 1
    fi
    long_ratios="$long_ratios $1 ${r}x"
}
long_ratios=""
long names    'int32 a = 1;'            'int32 s = a' a 'int32 s = a'
long literals ''                        'int32 s = 1' 1 'int32 s = 1'
long compound 'int32 a = 1; int32 s = 0;' 's += a'    a 's = s + a'

# nest <levels>: a function over a list of handles to lists of handles to …, that many levels deep.
nest() {
    t=Leaf; i=0; while [ $i -lt "$1" ]; do e="Shared<$t>"; t="DynamicArray<$e>"; i=$((i+1)); done
    { echo 'import { std::collections::DynamicArray };'
      echo 'type resource Leaf { int32 n; public ctor make() { this.n = 0; } public const fn int32 get() { return this.n; } }'
      echo "fn int32 go(const ref $t xs) { int32 n = 0; foreach (const ref $e x in xs) { n += 1; } return n; }"
      echo "fn uint8 main() { $t xs = DynamicArray.empty(); return cast<uint8>(go(xs: xs)); }"; } > "$tmp/nest$1.kama"
    best "$tmp/nest$1.kama"
}
n3=$(nest 3); n5=$(nest 5)
if [ "$n3" = cap ] || [ "$n5" = cap ]; then
    echo "check-analysis-scaling: FAIL — a type of nested handles did not check in ${CAP}s, or not cleanly (three levels: $n3, five: $n5)" >&2
    exit 1
fi
nested=$(awk -v c="$n5" -v s="$n3" 'BEGIN { printf "%.1f", c / s }')
if awk -v r="$nested" 'BEGIN { exit !(r >= 6) }'; then
    echo "check-analysis-scaling: FAIL — five levels of nested handles took ${n5}s against ${n3}s for three (${nested}x, bound 6x)." >&2
    echo "  A type's read-only form is being made again at every level that asks for it: see FormMemo in src/kama.cemit.h." >&2
    exit 1
fi

echo "check-analysis-scaling: PASS (a $N-term chain checks in ${ratio}x the time of the same calls as statements;" \
     "$LONG-term chains:$long_ratios; five levels of nested handles ${nested}x three)"
