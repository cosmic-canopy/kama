# kama benchmark results

_Generated: 2026-12-27 02:31 · arch: aarch64 (Linux) · in the `kama-bench` container_

Toolchains: clang `Ubuntu clang version 18.1.3 (1ubuntu1)` · rustc 1.97.1 (8bab26f4f 2026-07-14) · blood 0.0.24 (#65b46083, store vintage #e480e909) · go version go1.27.3 linux/arm64 · dotnet 8.0.428 · openjdk version "21.0.13.1" 2026-11-17 · node v24.19.0 · Lua 5.4.6  Copyright (C) 1994-2023 Lua.org, PUC-Rio · Python 3.12.3
Timing: `hyperfine --warmup 2 --runs 8 --shell=none` (median; the lowest one where several passes were run); the `(N×)` after each time is relative to kama for that workload (native → kama, wasm → kama→wasm). Peak RSS: `/usr/bin/time -v`.

## How to read this (please read before drawing conclusions)

kama transpiles to C and is compiled by the **same clang** as the C baseline, so on native compute
workloads kama is expected to be **within measurement noise of C/C++** — that is the design, not a
finding. All five LLVM-AOT languages (C, C++, Rust, Blood, kama) are compiled at **`-O3`** for an apples-to-apples
comparison — otherwise the optimization level, not the language, dominates a tiny kernel (e.g. `fib` at
C-`-O2` vs Rust-`-O3` differs ~20%, but at equal `-O3` C and Rust are identical). The signals worth trusting here are:
1. kama (native) vs **managed/interpreted** languages (C#, Java, Go, Lua, Python),
2. **peak RSS**, **compile time**, and **package size** (the low-footprint / self-contained goal),
3. on the WASM track, **kama→wasm vs hand-written JS/TS** under the same node.

**Blood checks integer overflow in a release build; the other four do not.** (`+ - *`, signed and unsigned; the others
wrap.) Its column keeps the checks, since that is what a Blood program ships. With `@overflow(wrap)` on every function
(2026-12-26, against kama's time): `collatz` 1.44 → 1.00, `fnptr` 1.35 → 1.03, `alloc` 1.5 → 1.15, `map` 0.87 → 0.81,
`fib` slower, 1.09 → 1.25, and the other five the same. kama's own checked build is `debug.optimize`
([targets.md](../targets.md)), which these tables do not measure.

**Methodology — pre-sizing:** in `map`, every language whose standard map has a capacity API pre-sizes
it for the keys it will insert (kama `Map.withCapacity`, C++ `reserve`, Rust and Blood `with_capacity`, Go
`make(m, n)`, C# and Java constructor capacity). Lua, Python and JS have no such API for their built-in
table/dict/`Map`, so they grow from small — the one asymmetry left in that row.

**Methodology — run isolated:** these are short workloads, so **parallel load badly skews them** — run the
bench with nothing else competing for CPU/IO. (The `/work` bind mount, virtiofs/9p on macOS/Windows, adds
only ~0.3–1.7 ms for native *and* wasm under a controlled idle measurement — negligible — so artifacts are
measured in place.)

**WASM is run under `node --no-liftoff`.** V8 compiles wasm in two tiers — **Liftoff** (baseline: fast to
compile, slow to run) then **TurboFan** (optimizing). For these tiny single-shot processes V8 often never
tiers up before exit (worse under load), so default `node` measured *Liftoff* wasm — ~4× slower and wildly
variable (σ up to 9.8 ms), while JS always got its optimizing JIT. `--no-liftoff` forces TurboFan, giving
**optimized, stable** wasm (σ ~0.3 ms) — what a real long-running app gets (its hot loops tier up on their
own) and a fair compare vs V8's auto-JIT'd JS. Strict IEEE throughout (no `-ffast-math`).

The compute workloads (fib/pi/collatz) are tuned so the slow interpreters finish quickly; the fast
compiled languages run in a few ms, so small absolute differences between them are noise — **except
`dispatch`**, which measures *true* dynamic dispatch (see Workloads): the AOT cluster
(kama/C/C++/Rust) converges there, while **Go**'s interface dispatch trails ~2×.

**Two of these rows measure different things and are named accordingly.** `map_kernel` pins the
algorithm, hash, and capacity across every language — a pure **codegen** number, where the AOT cluster
should converge. `map` lets each language use its **idiomatic** map — a **library-design** number, where
they legitimately should not. Read the first for "is kama as fast as C?", the second for "how good is the
shipped container?". C appears only in `map_kernel`: it has no stdlib hashmap to enter in `map`.

The **`alloc`** workload is the one to watch for the no-GC story: it
churns ~2M growable-list appends and 2000 collection lifetimes, so it contrasts kama's deterministic
**RAII** free against the **garbage collectors** (Go, C#, Java, Lua, Python, JS) and against the RAII
peers (C++ `vector`, Rust `Vec`). Watch its **peak RSS** in particular — GC runtimes keep dead
allocations resident until a collection runs.

## Fairness gate (checksum equality)

Every language must produce the same exit-code checksum as kama per workload, or the algorithms have
diverged:

- `fib`: checksum = 225 (exit code) — ✓ all match
- `pi`: checksum = 27 (exit code) — ✓ all match
- `collatz`: checksum = 2 (exit code) — ✓ all match
- `dispatch`: checksum = 0 (exit code) — ✓ all match
- `alloc`: checksum = 64 (exit code) — ✓ all match
- `fnptr`: checksum = 0 (exit code) — ✓ all match
- `map`: checksum = 192 (exit code) — ✓ all match
- `map_kernel`: checksum = 192 (exit code) — ✓ all match
- `math`: checksum = 0 (exit code) — ✓ all match
- `bulk`: checksum = 173 (exit code) — ✓ all match

## Workloads
- **fib** — naive recursive Fibonacci summed over 0..31 (function-call / stack-frame cost).
- **pi** — Leibniz series, 2×10⁷ terms, float64 (FP throughput; cleanest cross-language compare).
- **collatz** — sum of Collatz stopping times for 1..699 999 (integer ALU + unpredictable branches).
- **dispatch** — 8×10⁶ virtual calls over a **heterogeneous, heap-owned collection** of mixed
  concrete types built at runtime, so the concrete type is *not* knowable at the call site and the
  call **cannot be devirtualized** — a true dynamic-dispatch measurement. Each language uses its
  idiomatic owning collection (kama `DynamicArray<Owned<Shape>>`, C++ `vector<unique_ptr>`, Rust
  `Vec<Box<dyn>>`, C array of heap `Shape*`, Go `[]interface`, C#/Java `Shape[]`). Blood has no `dyn` (0.0.24), so it runs
  C's shape: heap objects that each carry the `fn` they answer with.
- **alloc** — 2000× (build a growable list, append 1..1000, sum, drop) ≈ 2M appends + 2000 lifetimes
  (allocator / GC pressure vs RAII; each language uses its idiomatic growable list — kama `DynamicArray<int32>`,
  C++ `vector`, Rust `Vec`, Blood `Vec`, Go slice, C# `List`, Java `ArrayList`, Lua table, Python/JS array, C manual realloc).
- **fnptr** — 8×10⁶ indirect calls through a function pointer, routed through a function boundary
  (`apply(op, x)`) so the call stays genuinely indirect (the fnptr analog of `dispatch`'s virtual calls).
  Each language uses its idiomatic callable — kama `fnptr` (a bare C function pointer, zero-cost), C/C++
  function pointers, Rust `fn` pointers, Go func values, **C# `Func<>` delegates**, **Java
  `LongUnaryOperator` method refs**, Lua/Python/JS functions.
- **map_kernel** — the hash-map **codegen** row: every language runs the *same* hand-rolled
  open-addressing (linear-probe) `int32 -> int64` map — one shared hash (a single 32-bit Fibonacci
  multiply), the same fixed 262 144-slot preallocation, no stdlib map anywhere. Insert 100 000 keys, then
  look every key up 10× in a scrambled (bijective LCG) order. Because the algorithm, hash, and capacity
  are pinned, **this is the row that answers "is kama on par with C?"** — the AOT cluster
  (kama/C/C++/Rust) should converge, exactly as it does on the compute kernels. (TS is absent here and in
  `map`/`math`: its `tsconfig.json` compiles only fib/pi/collatz/dispatch/alloc/fnptr/bulk.)
- **map** — the hash-map **library-design** row: the same workload, but each language uses its *idiomatic*
  map — kama `Map<int32, int64>`, C++ `unordered_map`, Rust `HashMap`, Blood `Map` (insertion-ordered, unseeded hash), Go `map`, C# `Dictionary`, Java
  `HashMap` (boxed), Lua table, Python `dict`, JS `Map`. **⚠️ This measures map DESIGN, not codegen** —
  hash strength, growth policy, and layout all differ, so the languages legitimately do not cluster.
  **C is absent by design, not by omission: C has no stdlib hashmap.** Its hand-rolled map is what
  `map_kernel` runs, in every language at once; entering that bespoke, preallocated structure here and
  ranking it against everyone else's general-purpose library maps would read as a codegen win when the
  actual finding is the trivial "a purpose-built preallocated map beats a general-purpose one".
  Every map that can be pre-sized is (see *Methodology — pre-sizing*), so what remains is hash and
  layout: kama 4.46 ms, C++ `unordered_map` 4.87 ms, Rust `HashMap` 6.91 ms,
  Blood `Map` 4.08 ms.
  kama runs its **default hash** here, as every language does: one multiply between two folds, over tags read eight
  slots at a time. The pluggable `H: Hasher` slot's `FastHasher` is `map_kernel`'s bare Fibonacci multiply, which
  suits these keys (0, 1, 2, …) and few others, so it is deliberately NOT used: tuning one language's hash while the
  others stay idiomatic would tilt the row. That is what `map_kernel` is for.
  kama fills a table to 75%, so room for 200,000 is 524,288 slots here, 19% full (KR-752 asks about filling it further).
- **math** — 2×10⁶ iterations of the `std::math` hot ops an engine leans on: `F32Vec4` add/sub/scale, `dot`,
  `F32Mat4*F32Vec4`, `F32Mat4*F32Mat4`, and the `F32Quat` Hamilton product. Every input is a small integer-valued
  float32 so all intermediates are **exactly representable** (`|v| < 2^24`) — the checksum is therefore
  bit-identical across the float32 (kama/C/C++/Rust/Go) and float64 (JS/Lua/Python) backends. This is a
  **codegen/SIMD-vectorization** number: kama's math types carry a SIMD-ready layout, so this row tracks
  whether the field-by-field ops lower to packed SIMD as the backend evolves. (There is no SIMD *campaign*
  and no explicit vector surface — vectorization is the C backend's, earned by the layout plus release
  inlining; see [SPEC.md](../SPEC.md) *Math*.)

- **bulk** — bulk byte movement, the shape a protocol reader has: 64× (assemble a 4 MiB buffer from chunks of
  a 64 KiB source, 7 B to 64 KiB each, then copy it whole into a fixed buffer and sample it). Each language uses
  its idiomatic bulk append and slice copy — kama `DynamicArray.addAll` + `View.copyFrom`, Rust
  `extend_from_slice` + `copy_from_slice`, C++ `vector::insert` + `std::copy`, Go `append(s, xs...)` + `copy`,
  C `realloc` + `memcpy`, C# `List<byte>.AddRange(span)` + `CopyTo`, Java `System.arraycopy` into a doubled
  `byte[]` (its standard library's only growable byte buffer, `ByteArrayOutputStream`, cannot hand its bytes
  over without a second copy), Python `bytearray +=`, JS/TS `Uint8Array.set` into a doubled buffer, Lua
  `table.move`. So this row measures what each standard library makes of `memcpy`; the AOT cluster should
  converge on the machine's copy bandwidth.

## NATIVE — execution time (median, ms)

| workload | kama | C | C++ | Rust | Blood | Go | C# (JIT) | Java (JIT) | Lua | Python |
|---|---|---|---|---|---|---|---|---|---|---|
| fib | 5.67 (1.0×) | 5.79 (1.0×) | 5.95 (1.0×) | 5.94 (1.0×) | 6.21 (1.1×) | 9.31 (1.6×) | 28.5 (5.0×) | 24.1 (4.3×) | 87.37 (15.4×) | 212.77 (37.5×) |
| pi | 11.38 (1.0×) | 11.4 (1.0×) | 11.64 (1.0×) | 11.57 (1.0×) | 11.42 (1.0×) | 13.14 (1.2×) | 30.96 (2.7×) | 34.77 (3.1×) | 117.84 (10.4×) | 1559.01 (137.0×) |
| collatz | 63.94 (1.0×) | 63.9 (1.0×) | 64.11 (1.0×) | 64.13 (1.0×) | 92.18 (1.4×) | 89.7 (1.4×) | 119.2 (1.9×) | 130.49 (2.0×) | 941.09 (14.7×) | 2890.78 (45.2×) |
| dispatch | 5.96 (1.0×) | 5.91 (1.0×) | 6.17 (1.0×) | 6.16 (1.0×) | 6.1 (1.0×) | 10.11 (1.7×) | 26.33 (4.4×) | 28.49 (4.8×) | 100.4 (16.8×) | 607.26 (101.9×) |
| alloc | 1.06 (1.0×) | 1.0 (0.9×) | 1.51 (1.4×) | 2.15 (2.0×) | 1.59 (1.5×) | 5.72 (5.4×) | 25.23 (23.8×) | 40.61 (38.3×) | 24.22 (22.8×) | 108.2 (102.1×) |
| fnptr | 2.34 (1.0×) | 2.3 (1.0×) | 2.56 (1.1×) | 2.52 (1.1×) | 3.18 (1.4×) | 4.52 (1.9×) | 31.0 (13.2×) | 28.35 (12.1×) | 136.36 (58.3×) | 691.35 (295.4×) |
| map | 4.46 (1.0×) | — | 4.87 (1.1×) | 6.91 (1.5×) | 4.08 (0.9×) | 9.22 (2.1×) | 53.75 (12.1×) | 42.65 (9.6×) | 7.23 (1.6×) | 140.66 (31.5×) |
| map_kernel | 2.52 (1.0×) | 2.37 (0.9×) | 2.74 (1.1×) | 2.76 (1.1×) | 2.47 (1.0×) | 4.26 (1.7×) | 27.32 (10.8×) | 27.09 (10.8×) | 50.22 (19.9×) | 217.73 (86.4×) |
| math | 2.94 (1.0×) | 2.9 (1.0×) | 3.18 (1.1×) | 3.7 (1.3×) | 3.25 (1.1×) | 53.05 (18.0×) | 109.2 (37.1×) | 109.83 (37.4×) | 3773.74 (1283.6×) | 4223.24 (1436.5×) |
| bulk | 10.49 (1.0×) | 10.35 (1.0×) | 78.61 (7.5×) | 10.82 (1.0×) | 9.9 (0.9×) | 274.02 (26.1×) | 111.86 (10.7×) | 68.14 (6.5×) | 3400.1 (324.1×) | 23.56 (2.2×) |

## NATIVE — peak resident memory (MB)

| workload | kama | C | C++ | Rust | Blood | Go | C# (JIT) | Java (JIT) | Lua | Python |
|---|---|---|---|---|---|---|---|---|---|---|
| fib | 2 | 2 | 3 | 2 | 2 | 2 | 20 | 39 | 2 | 8 |
| pi | 2 | 2 | 3 | 2 | 2 | 2 | 21 | 40 | 2 | 8 |
| collatz | 2 | 2 | 3 | 2 | 2 | 2 | 21 | 40 | 2 | 8 |
| dispatch | 2 | 2 | 3 | 2 | 2 | 2 | 21 | 40 | 2 | 8 |
| alloc | 2 | 2 | 3 | 2 | 2 | 6 | 25 | 78 | 2 | 8 |
| fnptr | 2 | 2 | 3 | 2 | 2 | 2 | 21 | 40 | 2 | 8 |
| map | 7 | n/a | 7 | 5 | 4 | 6 | 24 | 70 | 4 | 21 |
| map_kernel | 4 | 4 | 5 | 4 | 4 | 4 | 24 | 44 | 13 | 18 |
| math | 2 | 2 | 3 | 2 | 2 | 2 | 21 | 143 | 2 | 8 |
| bulk | 9 | 8 | 15 | 9 | 9 | 41 | 73 | 158 | 195 | 16 |

## NATIVE — package size

_What you ship: a **self-contained** binary needs no runtime; managed/interpreted rows are the
assembly/source only and additionally require the noted runtime (.NET / JVM / interpreter). The size
column is each language's `fib` artifact; the range spans every workload it built. C# and
Java ship one multi-workload assembly, so their size is the same everywhere._

| lang | package size (`fib`) | range across workloads | kind |
|---|---|---|---|
| kama | 66.1 KB | 66.1 KB – 66.3 KB | self-contained |
| C | 66.1 KB | 66.1 KB | self-contained |
| C++ | 66.1 KB | 66.1 KB – 66.3 KB | self-contained |
| Rust | 324.7 KB | 324.7 KB | self-contained |
| Blood | 130.1 KB | 130.1 KB | self-contained |
| Go | 1943.8 KB | 1943.5 KB – 1944.6 KB | self-contained |
| C# (JIT) | 9.5 KB | 9.5 KB | + .NET runtime |
| Java (JIT) | 5.5 KB | 5.5 KB | + JVM |
| Lua | 0.1 KB | 0.1 KB – 1.9 KB | source (+ Lua) |
| Python | 0.1 KB | 0.1 KB – 1.8 KB | source (+ Python) |

## NATIVE — compile time

_Wall-clock to compile that language's bench artifacts (single build, not averaged). The compiled
languages build **one binary per workload** (`binaries built` — 10 workloads; C skips `map`); C# and Java build **one**
multi-workload binary that dispatches on `args[0]`. kama's figure is transpile-to-C **plus** clang.
Interpreted languages (Lua, Python, JS) have no compile step and are omitted._

| lang | compile time | binaries built |
|---|---|---|
| kama | 3566 ms | 10 |
| C | 337 ms | 9 |
| C++ | 835 ms | 10 |
| Rust | 1677 ms | 10 |
| Blood | 3057 ms | 10 |
| Go | 1623 ms | 10 |
| C# (JIT) | 1623 ms | 1 |
| Java (JIT) | 366 ms | 1 |

## WASM track — execution time under node (median, ms)

| workload | kama→wasm | JS | TS |
|---|---|---|---|
| fib | 15.82 (1.0×) | 31.38 (2.0×) | 31.39 (2.0×) |
| pi | 23.07 (1.0×) | 27.12 (1.2×) | 27.37 (1.2×) |
| collatz | 93.29 (1.0×) | 439.37 (4.7×) | 436.81 (4.7×) |
| dispatch | 32.84 (1.0×) | 23.17 (0.7×) | 23.23 (0.7×) |
| alloc | 19.66 (1.0×) | 19.23 (1.0×) | 18.86 (1.0×) |
| fnptr | 14.63 (1.0×) | 42.49 (2.9×) | 42.53 (2.9×) |
| map | 28.75 (1.0×) | 46.38 (1.6×) | — |
| map_kernel | 20.89 (1.0×) | 28.12 (1.3×) | — |
| math | 18.5 (1.0×) | 179.51 (9.7×) | — |
| bulk | 32.48 (1.0×) | 64.42 (2.0×) | 64.9 (2.0×) |

## WASM track — peak resident memory (MB)

| workload | kama→wasm | JS | TS |
|---|---|---|---|
| fib | 44 | 46 | 46 |
| pi | 44 | 46 | 46 |
| collatz | 44 | 47 | 47 |
| dispatch | 46 | 47 | 46 |
| alloc | 46 | 49 | 49 |
| fnptr | 44 | 47 | 47 |
| map | 51 | 54 | n/a |
| map_kernel | 47 | 53 | n/a |
| math | 44 | 52 | n/a |
| bulk | 58 | 139 | 140 |

## WASM track — module size

_The size column is each language's `fib` artifact; the range spans every workload it built._

| lang | package size (`fib`) | range across workloads | kind |
|---|---|---|---|
| kama→wasm | 0.6 KB | 0.4 KB – 14.4 KB | + wasm/JS host |
| JS | 0.1 KB | 0.1 KB – 1.9 KB | source (+ node) |
| TS | 0.1 KB | 0.1 KB – 1.1 KB | source (+ node) |

## WASM track — compile time

_kama→wasm is transpile-to-C **plus** `emcc -O3`; TS is `tsc`. Hand-written JS has no compile step._

| lang | compile time | binaries built |
|---|---|---|
| kama→wasm | 16044 ms | 10 |
| TS | 232 ms | 1 |

## Caveats
- **`dispatch` measures *true* dynamic dispatch.** An earlier variant called two stack locals of
  known `final` type, which let optimizers (notably rustc) devirtualize the call to plain arithmetic
  — comparing Rust's *devirtualized* code against everyone else's real indirect calls (a ~5×
  artifact). The current variant dispatches over a heap-owned heterogeneous collection the optimizer
  cannot resolve, so every AOT language performs a genuine vtable call: **Rust converges to C** (the
  artifact is gone) and **kama ties the C/C++/Rust cluster**. Only **Go**'s interface dispatch
  trails (~2×).
- **arm64 results** — not comparable to x86 runs (arch recorded above).
- **JIT warmup** (C#, Java, node): mitigated by hyperfine warmups; tiny workloads still partly reflect
  startup. Java (HotSpot) has the heaviest fixed startup here, so startup-dominated workloads (e.g. `fib`)
  understate the warmed-up steady-state a **long-running app like Minecraft** gets from HotSpot's C2 tier;
  the longer compute loops (pi/collatz/dispatch/fnptr) still tier up within a run.
- **Container overhead** applies equally to all languages, so relative numbers are fair; absolute numbers
  carry slight overhead.
- **C# AOT** is built best-effort (`bench/build/csharp-aot`); the table shows the JIT runtime.
- Numbers are a snapshot to guide optimization, regenerated by `bench/run all`; do not hand-edit.
