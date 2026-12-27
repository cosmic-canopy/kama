# kama benchmarks

Reproducible, containerized cross-language benchmarks. Compares kama's execution speed and memory
footprint against other languages, and kama→wasm against hand-written JS/TS. Used as an ongoing guide
for kama optimization. Latest results: [`../docs/benchmarks/RESULTS.md`](../docs/benchmarks/RESULTS.md).

## Run

```sh
bench/run build-image   # one-time: build the kama-bench toolchain image (heavy, ~3-4 GB)
bench/run all           # build + run + report in one container (does NOT build the image)
# or step by step:
bench/run build         # compile kama + all languages into bench/build/
bench/run run [workload]# measure time/RSS/size (default: all ten workloads)
bench/run report        # render docs/benchmarks/RESULTS.md + results.json
bench/run sh            # interactive shell in the bench image
```

For a timing you intend to quote, `build` first and then `run` separately, taking the min of several:
a measurement taken straight after `all` rebuilt everything reads high (see the header of
`src/kama/map.kama`).

To re-render RESULTS.md after editing only its prose in `scripts/report.py`, on the host and without
measuring anything: `python3 bench/scripts/report.py --from-json` (reads the committed
`docs/benchmarks/results.json`).

Engine auto-detected (podman preferred); override with `KAMA_ENGINE=docker`.

## What's compared

- **Native:** kama vs C, C++, Rust, Blood, Go, C# (JIT), Java (JIT), Lua, Python. C# Native AOT is also
  built, best-effort, into `bench/build/csharp-aot`, but not measured — the tables show the JIT build.
  Blood is pre-alpha and breaks source between releases, so the Dockerfile pins its version and each tarball's
  sha256; move the pin only when re-measuring, and re-check `src/blood/` then. It is not in the server benchmark.
- **WASM (under node):** kama→wasm (`-O3`) vs JavaScript, TypeScript.
- **Workloads** (ten; one source per language under `src/<lang>/`):
  - `fib` — naive recursive Fibonacci summed over 0..31 (call / stack-frame cost).
  - `pi` — Leibniz series, 2×10⁷ float64 terms.
  - `collatz` — Collatz stopping times summed over 1..699 999 (integer ALU + branches).
  - `dispatch` — 8×10⁶ virtual calls over a heap-owned, heterogeneous `DynamicArray<Owned<Shape>>`
    (cannot be devirtualized).
  - `alloc` — 2000× build/fill/sum/drop a `DynamicArray<int32>` of 1000 items (RAII vs GC churn).
  - `fnptr` — 8×10⁶ indirect calls through an `fnptr`, routed through a function boundary.
  - `map` — 100 000 inserts then 10 scrambled lookup passes on each language's *idiomatic* map, pre-sized
    where the language has a capacity API (a library-design number; C has no stdlib map and sits out).
  - `map_kernel` — the same workload on one hand-rolled open-addressing map, identical in every language
    (a codegen number).
  - `math` — 2×10⁶ iterations of `std::math` `F32Vec4`/`F32Mat4`/`F32Quat` ops (tracks SIMD lowering).
  - `bulk` — 64× assemble a 4 MiB byte buffer from 7 B–64 KiB chunks, then copy it whole into a fixed
    buffer, each language through its idiomatic bulk append and slice copy (what the stdlib makes of memcpy).

  Each emits a checksum as its exit code; the report asserts every language produces the **same**
  checksum (fairness gate). TS compiles the first six and `bulk` (see `src/ts/tsconfig.json`).
- **Metrics:** time (`hyperfine`), peak RSS (`/usr/bin/time -v`), compile time (build wall-clock),
  package size (self-contained binary, or code + external runtime).

## Servers (KR-243)

`bench/run server [out.tsv] [rounds]` runs the server benchmark in the bench image: kama against Node (one process
and `cluster`), Go, tokio (work-stealing and thread-per-core) and a plain C event loop, on a 64-byte TCP echo, HTTP/1.1
keep-alive plaintext and idle connections. Every arm is measured through one load client, `bench/server/client.c`,
which verifies every reply and fails a run that answers wrongly. Each round runs every arm on every config as fresh
processes in a rotated order, with the reference arm (`c`) run twice for the noise floor; read the result with
`python3 bench/server/summarize.py <out.tsv>`, which claims a difference only past that floor in at least 12 of 15
paired rounds. `bench/server/run.sh` also runs on a macOS host (kqueue), leaving out any arm whose toolchain is
missing. kama has two arms: fibers, an isolate per core with a fiber per connection (KR-3), and the isolate per
connection it had before them. `SLOTS`, `CONFIGS`, `CORES`, `WARMUP` and `SECONDS_` narrow a run. The measured run,
with its caveats, is [docs/benchmarks/servers.md](../docs/benchmarks/servers.md).

## Layout

```
bench/
  Dockerfile          multi-language toolchain image (emsdk + dotnet/rust/blood/go/jdk/lua/ts/hyperfine)
  run                 podman/docker wrapper
  scripts/            build.sh, measure.sh, report.py
  src/<lang>/         identical workloads per language
  build/              compiled artifacts (gitignored)
  poller/             not a language comparison: what a fiber scheduler's park costs under each way of
                      registering a socket, on this host's epoll or kqueue (KR-3 decision 6,
                      docs/design/fibers.md). `bench/poller/run.sh <out.tsv>`, then `summarize.py`. Runs on the
                      host, or in the dev container for epoll, with no image of its own.
  pipe/               an in-memory stream pair against tokio's `duplex` and Go's `net.Pipe` (KR-264; the results are
                      in docs/ROADMAP_DETAIL.md). `bench/run pipe <out.tsv> [rounds]` for all three, `bench/pipe/run.sh`
                      on a host with no Go, then `bench/pipe/summarize.py`. Also what a fiber's park and wake cost.
  jobs/               KR-3's job pool: what a hand-out and its barrier cost, against `parallel_for`, Rayon, OpenMP and Go, and
                      what each burns to get there (the brief is docs/ROADMAP_DETAIL.md `s6-pools`). pool.c is a prototype of the
                      hand-out path, not the runtime. `bench/jobs/run.py <out.tsv>` on a host, `bench/run jobs <out.tsv> [rounds]`
                      for the Linux arms, then `bench/jobs/summarize.py`. Runs on the Windows box too, under msys2, where UCRT64's
                      rust and go give it every arm. `wasm.sh` is the node leg, and `probes/` holds what the brief ran through
                      the compiler.
  concurrent_map/     not a language comparison either: eight isolates on one `Locked<Map>` against a
                      `ConcurrentMap` (KR-232, SPEC *A concurrent map*). `bench/concurrent_map/run.py`.
  sorted_map/         a `SortedMap`'s phases (scrambled and ascending insert, overwrite, find, walk, remove) built by two
                      compilers and interleaved, for a before and after of the B-tree (KR-423). `KAMA_BEFORE=<install
                      layout>/bin/kama bench/sorted_map/run.py [rounds]`; the install needs its own `lib/kama`, or the
                      old binary builds the worktree's map.
  winio/              Windows only: what KR-3 step 8 changes for a fiber there (the brief is docs/ROADMAP_DETAIL.md
                      `s6-windows-io`). C probes of a scheduler's timer, where an overlapped completion lands,
                      `TransmitFile` and named pipes, prototypes rather than the runtime, and `today.kama` for the before.
                      `bench/winio/run.sh <out.tsv> [rounds]` under msys2 UCRT64.
  webinput/           not a benchmark: what a browser does with input its runner makes over CDP or WebDriver BiDi
                      (KR-378; the brief is docs/ROADMAP_DETAIL.md `s10-trusted-input`). `node bench/webinput/probe.mjs
                      <browser> --headless --out=<f>.json`, then `summarize.mjs <f>.json`. node 22+, no npm. On Windows,
                      `visible.ps1` runs it in visible windows and logs whether the input takes the desktop's focus.
```

Honesty note: kama→C is built by the same clang as the C baseline, so native compute matches C/C++ by
design. The meaningful signals are kama vs managed/interpreted languages, footprint/size, and wasm vs
JS/TS. See the report's "How to read this" section.
