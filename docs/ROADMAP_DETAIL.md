# kama roadmap — detail

The reasoning behind every item in [ROADMAP.md](ROADMAP.md). That file is the **order**; this one is the
**why**, one section per topic. Nothing here is history — when an item ships, its record moves to the
permanent doc (see the table below) and its section is deleted from here.

> ### ⚠️ Maintaining these two files — read before editing either
>
> **[ROADMAP.md](ROADMAP.md) is the short ordered list and must stay short.** It carries one row per item:
> a one-line summary and a link into this file. No reasoning belongs there, ever — that is what sent the
> single-file version to 1,279 lines and made "what is next" unreadable. `tools/check-roadmap.sh` holds
> down the line ceiling, that every row resolves to a section here, and that no section here is orphaned.
>
> **When an item ships, DELETE it from both files.** A roadmap that also logs completions stops being
> readable as a plan, and the single-file version drifted that way twice.
>
> ⚠️ **Deleting a row does NOT renumber anything.** `KR-<n>` is a permanent id — assigned once, never
> reused, never renumbered — so a shipped row's id simply retires and leaves a gap, and every `KR-` written
> anywhere (here, in a commit message, in someone's notes) keeps meaning what it meant. A new row takes the id
> on ROADMAP.md's **Next id** counter and bumps it in the same edit. This replaced position numbering, which silently re-pointed every
> `row N` in prose each time a row was deleted; `tools/check-roadmap.sh` now checks that ids are unique and
> that every `KR-` citation resolves, which is a check position numbering could not support.
> **Why a counter, and not "one more than the highest id present":** the highest id present is not the highest
> ever issued, since a newer row that shipped and was deleted makes its number look free again. Two ids were nearly
> reissued that way, and on 2026-09-14 two machines each filed the same id for different rows. The counter is one
> line, so two concurrent issues edit the same line and the second rebase conflicts: the collision is loud.
>
> Before deleting, confirm the record lives where it belongs, and **migrate it there if it does not**:
>
> | What shipped | Where its record goes |
> | --- | --- |
> | Language surface (syntax, semantics, stdlib API) | [SPEC.md](SPEC.md) |
> | A campaign, while it is still in flight | its `docs/design/*.md` — **deleted when the work ships**, once the rows above carry its record |
> | A capability against a target domain | [MCU_READINESS.md](MCU_READINESS.md) · [ENGINE_READINESS.md](ENGINE_READINESS.md) · [WEB_FRAMEWORK_READINESS.md](WEB_FRAMEWORK_READINESS.md) |
> | User-facing behavior + workflow | [packages.md](packages.md) · [editors.md](editors.md) · [mcu.md](mcu.md) · [targets.md](targets.md) |
> | *Why* a thing happened, and when | the git log — do not re-tell it here |
>
> What may stay behind is **at most a one-line pointer**, and only where a forward item depends on it.
> A **residual** of shipped work (a gap, a follow-on, a deferred optimization) stays — as its own forward
> item, stated as what is left to do, not as a recap of what was done.

<a id="s1"></a>

## 1. Remaining before 1.0

What the language *is* lives in [SPEC.md](SPEC.md); the engine/MCU capability matrices in
[ENGINE_READINESS.md](ENGINE_READINESS.md) / [MCU_READINESS.md](MCU_READINESS.md); the history in the git log.

**The language surface is feature-complete.** Anything that would *break* source has to land before the
tag or wait for 2.0.

**The docs/naming reconcile — CLOSED `0.9.98`, and the row was wrong about its own subject.** It was
scheduled as a NAMING pass (PascalCase types, lowerCamel methods, no `I`-prefix on contracts, lowercase
`string`). Measured across `lib/` and `prelude/`, every one of those conventions **already held** — no
`I`-prefixed contract, no non-PascalCase type declaration (the only lowercase ones are
`prelude/builtin.kama`'s primitives, which the convention wants lowercase), no non-lowerCamel public
method in `lib/std`. There was nothing to reconcile.

What was actually broken was **doc code that the compiler refuses**, and it was worse than stale: `SPEC.md`
says in prose *"Bare `int` is not a kama type"* and then used `int` as a type in seventeen of its own code
blocks. Those snippets were legal until the module campaign (`0.9.80`) made every C keyword a reserved
word; nothing noticed, because nothing reads the docs' code. Measured and fixed: **29 × bare `int`**
(SPEC.md), **10 × bare `float`** (TYPE_MODEL.md), and **8 ×** the `p::{X}` module-import spelling the same
campaign deleted (the form that parses is brace-first, `import { p::X };`) — all eight of those in prose
rather than in blocks. **13 fenced blocks were rejected by the lexer before; zero after.**

`tools/check-doc-spelling.sh` holds it down, deriving its flag set from `kama.l`'s own two tables (the C
words kama reserves, minus the ones kama uses) rather than listing them — hardcoding is how the docs
rotted in the first place. ⚠️ **It is a LEXICAL check on purpose.** Compiling every fenced block was the
first design and is wrong: 81 of 139 blocks do not parse standalone, and almost none of those is a defect
— they are deliberate fragments. That guard would mean annotating ~110 blocks with opt-out markers and
would not have caught one of the 47 real defects. A reserved word is refused wherever it appears, fragment
or not, which is why text is the right substrate here. The same extraction, aimed at negative claims
instead, is what the "~42 negative doc claims have no xfail link" row wants.

The **manifest** key set is reconciled: the entry field is `entry`, not `main` (npm's `main` names a
library's entry point for importers — the opposite end of the word), and `out` names the build-output
root. Both are read by `kama seed`, which is what would otherwise have propagated a wrong name into every
project created after it.

**A value-producing `match` is typed at CHECK time — shipped `0.9.37`.** ⚠️ **The row that tracked this was
right about the blind spot and wrong about what it cost, and the correction is the part worth keeping.**

The row said the cause was pass ordering: `emitMatchSwitch` binds an arm's payload during emission while
`rejectInitKindMismatch` runs earlier in `checkDeclaredTypes`. That path is **unreachable** — the only
shape `checkDeclaredTypes` could see is a `match` in a field initializer, and that is refused outright
(*"a value-producing `match` here needs a statement slot"*). Twenty probes across every ordinary position
— local init, assignment, return, free/method/collection argument, operand, ternary branch, nested match,
block arm, `ref` param, interpolation, `cast<T>(match …)`, `isize`/`usize` vs `int64`/`uint64`, and this
section's own `p.v` member-access example — were **already rejected**, because the destination is threaded
into `_matchTargetCType` and the rule fires on the ARM, one level down.

The real defect was **stale target inheritance**, and it was a silent miscompile:

```kama
fn int64 f(int8 p) { return cast<int64>(p); }
int64 y = f(p: true ? match (e) { case A(v: v): v; … } : match (e) { … });   // built clean, returned 44
```

Both gates that thread a destination (call argument, assignment) tested the node itself for being a
`MatchNode`, so the same match **wrapped in a ternary** slipped past — and a non-threading position left
`_matchTargetCType` alone rather than clearing it, so the match adopted the enclosing `int64`. The arm
check then passed, and an `int64` 300 reached an `int8` parameter as 44. The kind rule went the same way
(a number into a `bool p` was accepted). Two locks had to fail at once: the target was inherited, **and**
the argument-level check that should have caught it was silent because `typeOfExpr` answered `""` for a
`match` — which is the blind spot the row named.

Both are closed. `needsTargetType` looks through a ternary; non-threading positions now **clear** the
target so a miss fails closed on the existing "must appear in a typed position" error; `typeOfExpr` binds
each arm's payload types (via `matchSubjectClassQuiet` + `bindInstSubst` + `bindArmPayloadTypes`, shared
with the emitter) while classifying that arm. Two neighbours fell out and are fixed with it: the target
was also stale across an arm's **non-final statements**, and an **empty block arm** reached neither
arm-block check, emitting C that read the result temp uninitialized — caught only by clang, never by kama.

⚠️ Do not restore the **literal** fallback in `typeOfExpr`'s pass 2. A literal is contextually typed (D2a),
so it can only echo the destination (catching nothing) or contradict it (a false positive; `isize written =
match (wr) { case Ok(value: w): w; case Err(error: e): 0; }` was rejected as an `int32`). The fix is to
bind the payload types, not to guess — the `anyValueArm` gate stays exactly as it is.

**The classifier's blind spots, surveyed 2026-08-18** — measured with `kama check --strict-numeric` over
`tests/*.kama` **one file at a time** (checking them together makes one program and every `main` collides),
counting distinct `file:line` in the `unknown-src` + `op-unknown` buckets. The list in `typeOfExpr`'s
comment had drifted from the code in two places, both found by probe rather than by reading.

*Re-measured after the value-producing-`match` work (2026-08-18, `0.9.37`): **369 → 165** distinct blind
lines, and the `match`-shaped ones **220 → 16**. The 16 that remain were the generic-body family (closed `0.9.43`)
plus arms whose values are literal ternaries, not a residue of the match typing itself. **The corpus needed
no migration at all** — 1234 fixtures green with zero edits — which is itself the evidence that the arm
rule had been enforcing the same constraint all along, and therefore that this milestone's payoff was the
miscompile above and an honest instrument, never 220 silent numeric rules.*

| source | status | size |
|---|---|---|
| `foreach` binding | **closed** `0.9.31` | −69 lines |
| `match`-arm payload binding | **closed** `0.9.32` | −64 lines |
| `borrow` alias | **was already closed** — the comment outlived the code; the borrow site records both the C type and the type node | 0 |
| mixed arithmetic | **not a gap** — milestone 6 makes mixed operands an *error*, so there is no type to invent | 0 |
| value-producing `match` at check time | **closed** `0.9.37` | −204 lines |
| type parameter | **closed** `0.9.40`–`0.9.43` — an opaque type parameter gives `T` a type that promises what its bounds promise, so an expression typed by `T` resolves at the declaration | ~24 |
| comptime parameter | open — the residue of that work: a `comptime N: int32` stands for a VALUE, and a probe has none to invent without deciding the template's own `comptime assert`. Concentrated in `lib/std/num/fixed.kama` | ~19 |
| intrinsic / `extern fn` with no recorded return type | open, small — the `string.length()` class the isize campaign fixed one instance of | ~5 |
| a user **operator overload**'s result | open, small — **the table's missing row**, found 2026-08-18 by probe while writing the conformance fixtures: `(n + 3)` is `?` even though `operator+` declares `-> int32`. The operator-heavy files (`math/vec`, `quat`, `num/fixed`) are blind mostly for the *generic* reason above, so this is its own small bucket, not their cause | ~5 |

**What the binding milestone corrected about its own brief.** The migration was recorded here as 19
fixtures, measured by writing `_localCTypes[nm]` at the two `foreach` sites. The landed fix routes through
`_localTypeNodes` instead — read only by `neverNullType` and the numeric rules, where `_localCTypes` is
also read by `lvalueCType`, the compound-assignment path and the ownership/RAII paths — and breaks **six**.
`fs_roundtrip`, `net_tcp_options` and the `proc_*` family never fail through the classifier; those 13 were
the ownership paths reacting to a map they had no business seeing a binding in. The distinction matters
beyond the count: a `foreach (string s in …)` binding is a borrow on the indexed path and an owned value on
the iterator path, so teaching `_localCTypes` about bindings perturbs `ownsByValue` LHS detection.

**The gap showed in the emitted CODE**, now guarded by `tools/check-binding-widen.sh`: an unanswered source
falls back to `KAMA_NARROW`, so a *widening* `cast<int64>(v)` out of a binding carried a check that could
never fire. ⚠️ **It is not a release-speed claim, and this was measured rather than assumed** (2026-08-18):
at `-O2`/`-O3` clang inlines `kama_narrow_chk_s`, proves an `int32` always fits an `int64` and deletes it —
the same loop compiled with and without the check timed **identically** (0.11 s both, same clang, same
flags, a one-token diff in the C). The cost is a debug build and `--keep-c` readability, which is what the
README's "drops into an existing C codebase" rests on. **The "~19% of a 2M-iteration loop" figure recorded
during the cast trap does not reproduce for this shape** — do not repeat it without re-measuring what it
was actually about. Neither the exit code nor a timing can see this, which is why the guard reads the C.

**The Zed grammar pin follows the GRAMMAR — done, and no longer a scheduled row.** `editor/zed/extension.toml`
pins a *commit* and Zed fetches that rev, so the pin — not the working tree — is what Zed users get. It had
drifted 16 grammar changes and 19 days behind, which is why `slot` and named match patterns stopped
highlighting with nothing to say so.

This used to be scheduled as *"repoint it at the 1.0 tag"*, on the reasoning that a content guard could not
exist against a moving SHA — it would fail the very commit that changes the grammar. Two things were wrong
with that:

- **The trigger is the grammar, not the release.** Tying it to `VERSION` would fire on all 346 commits of
  that drift window when only 16 touched the grammar, and a pin that always moves signals nothing by moving.
- **The chicken-and-egg is one commit deep, not fatal.** The target is *computable* —
  `git log -1 --format=%H -- tree-sitter-kama` — and, decisively, **stable under its own fix**: the pin lives
  in `editor/zed/`, outside the grammar directory, so correcting it never moves the answer. So the guard
  converges in one step, and a grammar change simply lands as TWO commits (the change, then the pin), the
  same shape the `VERSION` rule already has.

Also wrong was a worry about pinning an unpushed commit: the pin travels in the same push as the grammar it
names, so no *published* state ever points at something the remote cannot serve.

`tools/check-editors.sh` §2d now asserts the pin IS the last grammar commit and prints the exact fix; §2c
still proves the rev resolves and carries a grammar at all. A tag pin was considered and rejected — a tag
only moves at releases, so it would be stale by this rule for the whole window between them.

Everything else here is library or toolchain work that does **not** gate the tag:

1. **A child's pipe without blocking** shipped in `0.9.786` (SPEC *Pipes and children on a fiber*). A served file's
   `stat`, `open` and `read` blocking a server's loop is KR-3 step 7's offload pool.
2. **Standard-library follow-ups — the M2 PARITY CAMPAIGN is COMPLETE** (M2a 2026-08-04; M2b
   `0.9.190`–`0.9.195` and M2c `0.9.196`–`0.9.197`, both 2026-09-05: sleep + wall clock, DNS, fs completion,
   `std::path`, stdio handles + `readLine`/`Lines`, then `std::random` and `std::encoding`). Its brief is
   deleted; the record is SPEC's per-module sections, and what stays here is the residue below.
   The bar is **Rust-`std` parity**: the only no-GC peer, and the only one whose stdlib also stops before
   regex/TLS/HTTP/crypto — which is the right line now that kama has a package manager.
   ⚠️ **So TLS, regex, HTTP and CIPHERS are DECLARED NON-GOALS for `std`, not unscheduled work**, and this
   is the sentence that says so. Refined 2026-09-06: **digests are in** (`std::digest::sha1`/`sha256`,
   SPEC § Digest) — a non-cryptographic protocol needs one (RFC 6455, git ids, content addressing, the
   registry's own integrity strings), and every batteries stdlib ships them; what stays out is the
   constant-time half — ciphers, key exchange, signatures — which is `@kama/sodium`'s job. Recorded emphatically because TLS has been mistaken for scheduled work, listed with
   the status "ROADMAP" and waited on: `wss://` is not coming to `std`, and the answer for a
   secure socket is a package or terminating TLS at a reverse proxy. A non-goal that reads like a
   backlog item gets re-triaged forever. **Re-affirmed 2026-10-14**, with what each asked-for piece is instead: the
   browser's `fetch`/`EventSource`, an HTTP client and server, and a native WebSocket — the first-party `@kama/http`
   (KR-173); native WebTransport — a package on `@kama/tls`; a file chooser and native video/audio elements — the UI
   toolkit's packages, since std has no UI. No new language
   surface; pure library/codegen. The items below are what the campaign left open:
   - **`std::net`** — DNS **shipped `0.9.192`** as explicit `resolve`/`resolveOne` + `TcpStream.connectTo`
     (IPv4 only, because every socket seam is `AF_INET`; a name resolving to IPv6 alone reports
     `HostUnreachable` rather than an empty list). *(UDP and ephemeral-port `getsockname` ship —
     `lib/std/net/udp.kama`; IPv6 and multicast are separate, tracked in §2 — and DNS is the first
     concrete reason to want that row: the resolver already sees the AAAA records it has to drop.)*
   - **`std::net` local sockets and TCP options — the verdicts (shipped `0.9.482`–`0.9.485`).** The
     record is SPEC's net section; what stays here is what was decided NOT to ship, each with its reason:
     `UnixStream.pair()` (socketpair) was genuinely optional until `std::process` could hand a descriptor to a child —
     between isolates a `Channel` answers, and a pair's use across processes is exactly that hand-off; it can since
     `0.9.624` (`Stdio::Handle`), so the pair shipped in `0.9.653` (`UnixStreamPair`, SPEC's net section); (a
     non-blocking Unix `connect` was filed here as optional, and that was WRONG — a blocking connect to a full
     queue waits on Linux, where the caller never sees the `EAGAIN` it was told to retry; it has shipped);
     getters for the keepalive and
     user-timeout knobs are genuinely optional — no std option has one, and a program sets what it wants;
     (`UnixDatagram` implementing `DatagramSocket` shipped in `0.9.650`, by making the contract generic over its
     address type.) And one ruling that outlives
     the rows (the maintainer, 2026-09-30): **a platform is never cut down to the common subset** — the primary
     interface is the same everywhere and each OS's deltas live in the per-platform TYPES it returns
     (`PeerCredentials`, `UserId`, Linux's `UnixAddr` with abstract names, POSIX's `UnixDatagram`), because
     `@compileFor` gates types, not members, by design.

**Post-1.0 — the decided big-arc sequence (with the user, 2026-07-26):**
1. **Editor tooling (§10).** The front end is a reusable query API with real source spans, which every
   later tool rides on; the residuals are in §10.
2. **Scripting / multimodal (§7) — the flagship 2.0.** The polymorphic-emitter → direct-wasm → bytecode-VM arc,
   driven by wanting a fast iteration/runtime tier for game engines + web. First concrete step: refactor the C
   emitter behind an abstract backend interface (C as the first impl), the shared lowering in the base.
3. **Self-hosting — the final-version capstone, LOWEST priority.** A maturity/dogfooding milestone, **not** an
   enabler: it rides on #1 (front-end-as-library) + #2 (runtime-into-kama), which is why §7 notes the
   runtime port makes multi-backend and self-hosting *the same project*. Do it last, when the language is stable.

**⚠️ Non-negotiable performance invariant (across all of the above).** kama is at **C parity today**, and the
**native/release tier (`kama → C → clang/emcc`) stays exactly as fast + lean — untouched.** Multimodal is
**strictly additive**: the same kama syntax *also* renders to direct-WASM and (later) a scripting VM as **separate
iteration tiers**, never a replacement for the C backend. Direct-WASM is "another hot-reload/scripting option" —
near-native and toolchain-free, but **not** as fast as native kama today (LLVM's optimizer + SIMD autovectorization
keep `C→emcc -O3` ahead on heavy numeric loops), so the **release tier remains the max-performance path for both
native and web**. Don't conflate "can emit WASM directly" with "the fast web path."

**Fixture hygiene — the retired-syntax `tests/xfail` sweep, DONE 2026-09-08 (tests only).** The row said 23;
the class was **25**, measured on `0.9.253` by running all 758 xfails and reading their errors rather than
grepping for `public Name(`: 23 carried the class-named constructor (two of them without `public`, which the
grep missed) and two more failed only on the unimported `DynamicArray`. Each produced 2–13 errors where its
`.msg` asserts one, passing because the harness checks that the asserted message APPEARS — not a false green,
but a fixture erroring for four reasons no longer showed its program refused for the ONE it names, and the
extra errors could mask a position drift. All 25 now spell `public ctor make(…)` / `Type.make(…)` /
`new Type.make(…)` and import what they name; 22 produce exactly one error. The three that do not are the
compiler's own behaviour, not stale syntax, and are left as they are: `self_move_owned` and
`new_bare_stateful` report a second error from the SAME offending line (a cascade of the asserted one), and
**`iface_collection` reports twelve, every one inside the instantiated stdlib and none in its own file** — its
`DIAGNOSTIC_LINES` row is now `-`, which is the finding: a contract as a collection element is refused only
by cascade, so it is a ROADMAP row (S). The other 120 multi-error xfails are cascades of their own asserted
error (a refused `borrow` binder leaves its name unresolved, an abstract type with no `ctor` fails twice,
…), read and left alone. **No error-count guard** was added: `DIAGNOSTIC_LINES` already pins every position
a fixture's diagnostics name, so a spelling retired later would move a row and fail the suite — the count
guard would duplicate that and need a per-fixture allowlist for the cascades above.

<a id="s1-compression"></a>

### Compression and archives past deflate, zlib, gzip and tar: zstd (KR-212), brotli (KR-213) and the rest

| | deflate · zlib · gzip | tar | zstd | brotli |
|---|---|---|---|---|
| Go | std, both directions | std | internal decoder; a proposal | — |
| Python | std, both | std | std since 3.14 (`compression.zstd`, PEP 784) | — |
| Zig | std (compression removed in 0.15, back in 0.16) | std | std, decode | — |
| C# | std | std (`System.Formats.Tar`) | — | std |
| Java | std | — | — | — |
| Node | std | — | experimental | std |
| Rust | crates | crates | crates | crates |

What shipped, deflate, zlib, gzip, tar and `extractInto`, is in [SPEC.md](SPEC.md) and its reasoning in the git log. What is below builds on its shape:
a decoder over a `BufReader<R>` with a required `limit`, a `finish` that reads nothing, an encoder's level as a typed `@nonExhaustive` enum.

#### Left out of deflate, zlib, gzip and tar, each with its verdict

- **Preset dictionaries** (RFC 1950 FDICT, raw-deflate dictionaries): **scheduled, KR-257.** zlib, Go, Python, Java and Node take one, and permessage-deflate's context
  takeover is one by another name.
- **zip**: **scheduled, KR-258.** jar, docx, epub and Python wheels are zip; Go, Python, Java, C# and Zig ship it. It sits on std's deflate and crc32.
- **xz and bzip2, decode**: **scheduled, KR-259,** after KR-213. kernel.org and the distributions ship `.tar.xz`, and a program must read what others send. Python ships both,
  Go bzip2 decode, Zig xz and lzma decode.
- **Sparse files, and other pax records** (`SCHILY.xattr.*`, which OCI layers carry): **scheduled, KR-303.** A sparse file reads as `TarKind::Other` with its raw form as the
  body, where Go, Python and Rust's `tar` expand it, and VM images use them.
- **GNU's incremental, volume and multi-volume types**: **genuinely optional,** since `Other` lists them and a body is still readable, and no format a program receives today needs more.
- **Writing a gzip name or an mtime**: **genuinely optional.** RFC 1952 makes them advisory, and a container, tar, is where names and times belong.
- **`extractInto` taking the last of a duplicated name**, as GNU tar, bsdtar and Python do: **a non-goal,** ruled with `CreateNew`. A listing that shows one file and an extraction that
  leaves another is how a scanner is fooled, and a program that wants those archives lists them with `TarReader` and decides.

#### KR-212 and KR-213, ruled provisionally (re-probed when each is built)

- **Z1.** `std::compress::zstd`, the same shape: a `BufReader<R>` source, a required limit, `InvalidData`/`LimitExceeded`.
  Concatenated frames are one stream, and skippable frames are skipped.
- **Z2.** A frame declares its window (RFC 8878 allows up to 2^41 bytes). The decoder allocates at most min(declared
  window, `limit`), and refuses a window over 128 MiB, the reference decoder's default (`ZSTD_WINDOWLOG_LIMIT_DEFAULT`
  27). That needs no second parameter, because the window can never usefully exceed the output. HTTP's zstd coding caps
  the window at 8 MiB (RFC 9659), which a caller's limit already enforces.
- **Z3.** The XXH64 content checksum is verified when present, and `std::digest::xxhash64` becomes public beside crc32.
  A frame that names a dictionary is `InvalidData` until a dictionary row. The encoder keeps its own verdict.
- **Z4 (recommended 2026-11-18, not yet ruled).** The encoder is scheduled right after the decoder, so the module writes
  what it reads: levels a typed `@nonExhaustive` enum over the reference's strategies, each measured against the
  reference interleaved, conditions stated. Python 3.14 ships both directions, and HTTP's `Content-Encoding: zstd` makes
  writing it a server's need.
- **zip's brief, recommended direction (2026-11-18, KR-258):** `std::archive::zip` beside tar: a reader over a seekable
  source (the central directory is at the end), a streaming writer with data descriptors, Zip64 both ways, stored and
  deflate (any other method refused by name), CRC-32 verified, encryption refused, and `extractInto` under tar's rules
  (no path escape, `CreateNew`, a duplicated name refused).
- **B1.** `std::compress::brotli`, the same shape. The window is at most the RFC's 16 MiB, and the large-window
  extension is refused.
- **B2.** The 122,784-byte static dictionary becomes a `comptime InlineArray<uint8>` literal. Measured 2026-10-29 with a
  stand-in of that size: the release build went from 0.10 s to 0.41 s, the binary grew 115 KB, and the literal is
  580 KB of source. Building it will split that cost between the kama front end and clang. If kama dominates, an
  embed feature (Zig `@embedFile`, Rust `include_bytes!`, Go `//go:embed`, C23 `#embed`) answers it, which since
  2026-11-08 has its own row and verdict, KR-345 (scheduled, design first):
  shaders and web assets want the same thing.
- **B4 (2026-10-31).** CVE-2026-111497 ("Node2Shell", CVSS 4.0 9.2): a crafted stream made Google's C decoder
  (`c/dec/decode.c`, 1.0.3 through 1.2.0; fixed in 1.0.10, 1.1.1, 1.2.1) write outside its state, reached through
  Node.js, Bun, .NET, Python's `Brotli` and `brotlicffi`, and Envoy. kama's decoder is kama: every buffer access is
  bounds-checked, so the same mistake traps instead of writing. The CVE's published proof-of-concept stream and the
  reference test vectors become `std::compress::brotli` fixtures that must answer `InvalidData` (or decode), under the
  sanitizer leg, and the decoder is a first target for coverage-guided fuzzing (KR-205) when that lands.
- **B3.** kama's decoders run on every target now. In a browser, an HTTP body's `br` or `zstd` is decoded before wasm
  sees it, and `DecompressionStream` is asynchronous where a kama `Reader` is not. The browser's own decoders come later,
  under the platform rule.

#### A faster CRC-32 (KR-302)

`Crc32` takes one table lookup per byte: about 570 MB/s on the M4 (14 ms for 8 MB, measured in step 4 above), which is over a third
of decoding a gzip file, though under 4% of encoding one. zlib folds with carry-less multiplication where the CPU has it and uses a
braided table where it does not; Go slices eight bytes at a time and uses hardware instructions where it can. Slicing-by-8 is the
step that fits std: pure kama, and its eight tables baked at compile time, as the one table is. Measure it interleaved, per byte
and through `GzipReader`, against the one-table loop, since every access in it is bounds-checked. `std::digest::crc32` is
public, so a faster one reaches PNG, zip and anyone else's checksum as well.

<a id="s1-http-package"></a>

### `@kama/http` — a first-party HTTP package for both targets (KR-173)

Decided 2026-10-14. **HTTP stays out of std on every target**, as the non-goal above says: std carries the
TRANSPORTS (TCP, UDP, DNS and the `Poller` natively; WebSocket, WebTransport and the DataChannel in the browser) and
the building blocks (SHA digests, base64, JSON, the `std::io` streams). The browser's own HTTP APIs, `fetch` and
`EventSource`, are HTTP clients, so they belong with HTTP, not with the browser transports: a std `fetch` would be an
HTTP client on one target only. Peers split down the middle (Go, Zig, C# and Python ship HTTP; Rust, C and C++ do
not, and Rust's browser `fetch` is the `web-sys` crate). **The web-first answer is a first-party package**, as
`@kama/tls` is: `fetch`/`EventSource` in the browser (its JS through `jsLibraries`), HTTP/1.1 client and server
natively on std's `TcpStream`/`Poller`, server-sent events, a native WebSocket client and server (the RFC 6455
upgrade on std's `sha1` + base64), and TLS through `@kama/tls`. Native WebTransport (QUIC + TLS 1.3) is a package on
`@kama/tls` too, not std.

**Streamed bodies (2026-10-15).** The server reads a request body in pieces as it arrives and writes a response
in pieces, with the body limit set per route. A server that reads a whole body before the handler sees it caps
every upload at one limit and holds it all in memory. A program can chunk uploads at the application level to get
around that, but the package should not require it.

### Reported by an HTTP package, 2026-10-18 (KR-202..208)

Each was run on `0.9.668` on macOS and, where the OS matters, on Linux (the `localhost/kama-dev` container), or shown
absent from std's source.

<a id="s1-async-dns"></a>

#### A DNS lookup that parks a fiber, with a deadline (KR-202)

`resolve` is `getaddrinfo`, and its own comment says it "BLOCKS, possibly for seconds, and cannot be given a
timeout … Resolve on another isolate". A client inside a server's loop needs a lookup that does not stall the loop,
and a bound on how long it may take. The report predates fibers. Since then kama's answer to waiting on many things
is a fiber, and a fiber's lookup is where it stalls today (below). The row was filed as *a DNS lookup a loop can
poll*; D7 renamed it.

**Briefed 2026-12-13 (the Windows box), on `0.9.1137`. The claim was narrowed the same day: D6 puts the POSIX arm
inside KR-3 step 7, the Mac's. Ruled 2026-12-13 (user): D1–D8 as recommended.**

**Measured** (Windows 11 here, scratch probes; the lookups were uncached names under `example.com` that answer
NXDOMAIN, 22–28 ms alone):
- **On a fiber, a lookup holds its isolate.** Ten fibers each looked up a name and finished one after another, in 207
  to 221 ms over two runs. A fiber napping 1 ms beside them ticked twice, with a 207–221 ms gap. SPEC promises no park
  for a lookup, so this is the row's own missing half rather than a defect. Only `docs/design/fibers.md` says DNS
  goes to the offload pool "with KR-202".
- **Windows' own lookup is asynchronous and cancellable.** `GetAddrInfoExW` with an `OVERLAPPED` holding an event
  (Windows 8 and later) answered `WSA_IO_PENDING` for every name, `localhost` included. Only a numeric host came back
  at once. The event fired on completion: 0.4–0.7 ms for a cached name, 6 ms for `localhost`, 23–29 ms for an
  NXDOMAIN.
  - `GetAddrInfoExCancel` returned in 0.008 ms, and the lookup completed `WSA_E_CANCELLED` 0.05 ms after its start,
    with no result to free.
  - The call's `timeout` argument works: 1 ms on an uncached name completed `WSAETIMEDOUT`.
  - mingw's `ws2_32` exports `GetAddrInfoExCancel` and `GetAddrInfoExOverlappedResult`, and its headers declare
    neither. `kama_os.h` already declares such calls itself (~742).
- **Windows' lookup is not free of threads.** The process went from 3 threads to 6 after the first lookups. With 64
  lookups in flight it reached 71, all 64 were done in 173–199 ms, and it stayed at 71 afterwards. `ws2_32` runs each
  pending lookup on a thread of the OS's pool. So the prediction of "no pool" (`s6-windows-io`) holds only for kama's
  own threads.
- **On wasm under node, `resolve("example.com")` succeeds with `172.29.1.0`.** That is an address emscripten makes up
  for its socket proxy, which maps it back to the name at connect (SPEC: "sockets need a host proxy"). It answers at
  once, and no lookup leaves the process.

**What others do** (from source, 2026-12-13, except where marked):

| | the lookup | a deadline | the late answer |
|---|---|---|---|
| C (glibc) | `getaddrinfo` blocks. `getaddrinfo_a` runs it on glibc's own threads and notifies by a signal or a thread; it exists in glibc only (not musl, bionic or Apple) | `gai_suspend`'s timeout | `gai_cancel` stops only a request not yet started |
| Rust std | `getaddrinfo`, blocking | none | — |
| tokio | `getaddrinfo` on `spawn_blocking`'s pool | `timeout(…)` drops the future | the thread finishes; the answer is dropped |
| Go | its own DNS client over the netpoller on Linux, unless `nsswitch.conf` names a source it cannot follow, which sends it to the C library; the system's on macOS (`goosPrefersCgo`: "Darwin pops up annoying dialog boxes") and on Windows, where it calls `GetAddrInfoW` from a goroutine, at most 500 at once (`concurrentThreadsLimit`) | `context`; `Dialer.Timeout` bounds the lookup and the connects | "we just let it finish" (`lookup_windows.go`) |
| .NET | Windows: `GetAddrInfoExW` with an `OVERLAPPED`. Unix: plain `getaddrinfo` (`SupportsGetAddrInfoAsync = false`), off the caller's thread | `CancellationToken` | Windows: `GetAddrInfoExCancel` |
| libuv, Node | `getaddrinfo` on libuv's 4-thread pool (`dns.lookup`); c-ares for `dns.resolve*` | none in libuv | — |
| curl | a thread per lookup (its threaded resolver), or c-ares | the transfer's timeout | the thread is left to finish |
| Zig | `getaddrinfo` with libc; without it on Linux, its own `resolv.conf` reader; blocking (*from memory*) | none | — |
| Java | `InetAddress`, blocking; a resolver SPI since 18 (*from memory*) | none | — |

**D1 — the mechanism. Recommended: Windows' own asynchronous lookup there, and the system resolver on a worker
thread on POSIX.**
- **Windows:** `GetAddrInfoExW` with an event, cancelled by `GetAddrInfoExCancel`. This is .NET's shape, and it is
  measured above.
- **POSIX:** `getaddrinfo` on a worker thread, as tokio, libuv and Go off Linux do.
- **Not kama's own DNS client** (Go on Linux, Zig without libc, c-ares, hickory). The C library is where the rest of
  name lookup lives: `nsswitch` modules (mDNS `.local`, LDAP, sssd), macOS's scoped and VPN resolvers, and
  systemd-resolved's per-link servers. A second resolver disagrees with it. Go itself goes back to the C library where
  `nsswitch` names what it cannot follow, and on macOS by default.
- **Not `getaddrinfo_a`.** It is glibc's alone, and it runs threads of its own anyway.
- **Apple's `DNSServiceGetAddrInfo`** hands back a descriptor that kqueue can wait on. It is a later native arm, the
  Mac's to probe. The worker serves Apple until then.

**D2 — when a lookup leaves its thread. Recommended:**
- **On a fiber: always, with or without a deadline.** It parks, and its isolate's other fibers run meanwhile.
- **On a thread with a deadline:** it leaves, so that the thread can stop waiting.
- **On a thread with no deadline: it stays inline, as today.** This is KR-3's decision 15: nothing else could run, so
  a hop would buy nothing.
- **A numeric host never leaves.** `parseIp` answers it, as today.

**D3 — the spelling. Recommended: `resolveWith(host:, port:, options: ResolveOptions)`**, with
`ResolveOptions.deadline`, an `Optional<Instant>`.
- This is the shape of `connectWith` with `ConnectOptions`, and of `bindWith` with `ListenOptions`. kama has no
  optional parameters, so a deadline on `resolve` itself would change every caller.
- Once the deadline passes the lookup is `Err(TimedOut)`, and at once if it has already passed: the socket rule
  (SPEC *Deadlines*).
- An absolute `Instant`, not a `Duration`, so that one deadline bounds an exchange of several calls.
- No `resolveOneWith`: take the first entry of the list.

**D4 — connecting to a name with a deadline. Recommended: `TcpStream.connectHostWith(host:, port:, options:
ConnectOptions)`.**
- One deadline bounds the lookup and every connect, as Go's `Dialer.Timeout` does. Today `connectHost` cannot be
  bounded at all.
- Each connect gets Go's partial deadline: the time left, split evenly among the addresses left, but no less than 2 s
  unless less than that remains. So one address that never answers cannot spend the time a later one needs.

**D5 — the late answer. Recommended: the caller leaves at the deadline, and the answer is dropped.**
- **Windows** cancels, and waits for the cancel's completion before returning (0.05 ms, measured), because the
  `OVERLAPPED` and the result's address live in the waiter's frame. This is KR-296's rule for a parked operation.
- **On POSIX** the worker finishes `getaddrinfo`, which nothing can stop, and frees the answer. Until it returns it
  holds its worker. Under the default `resolv.conf` (5 s timeout, 2 attempts) that can be 10 s or more for each server.

**D6 — POSIX's workers. Recommended: KR-3 step 7's offload pool, with the POSIX arm built there by the Mac.** KR-3's
decision 15 designs that pool: it grows on demand to a cap (512 on 64-bit), and idle threads exit. The ruling of
2026-11-04 already puts KR-202 inside step 7.
- **The boundary** (recut 2026-12-13, at the maintainer's question whether the claim made it obvious):
  - The Windows box holds the brief, the Windows arm and the shared API.
  - The Mac holds the POSIX arm, which is `getaddrinfo` handed to the pool, as the pool's first client beside the file
    calls.
  - Windows needs no pool of kama's either way.
- **Rejected: the Windows box building the pool's core early.** One machine would build the core of a design the other
  holds, and the two would meet in the same runtime files.
- **Not a thread per lookup** (curl's): a thousand fibers resolving at once would be a thousand threads, which is what
  decision 15 exists to stop.
- **Sacrifice, stated:** on Windows each lookup in flight is a thread inside `ws2_32` (measured), which kama does not
  cap. Go caps its own at 500; .NET caps nothing. A cap here waits for a program that meets it.

**D7 — "a loop can poll". Recommended: no pollable lookup object.**
- A fiber is kama's way to wait on many things, and with D2 its lookup parks.
- A program that drives its own `Poller` without fibers spawns an isolate for the lookup, which ends the loop's wait
  through `Poller.waker(token:)`.
- A `Lookup` with readiness would be a second way to do the same thing.
- The row is renamed to *A DNS lookup that parks a fiber, with a deadline*.

**D8 — wasm. Recommended: unchanged.**
- Emscripten's answer is local and immediate (its proxy's stand-in address, measured), so there `resolveWith` is
  `resolve` with the deadline checked once at the start.
- Fibers have no wasm switch yet, so no park arises there.
- SPEC gains a sentence saying the address stands in for the name.

**Build order, once ruled.** Each step bumps VERSION.
1. **The Windows arm (the Windows box). Built `0.9.1143`.**
   - `kama_resolve_host` calls `GetAddrInfoExW`. On a fiber it passes an `OVERLAPPED` with an event and parks in
     `kama__win_await` (a wait record, `kama__handle_park`); on a thread it passes none and runs inline (D2). No API
     is added yet.
   - The namespace is `NS_DNS`, not `NS_ALL`, which is .NET's. Measured 2026-12-13, medians over 1,000 `localhost`
     lookups on a thread: `GetAddrInfoW` (what `getaddrinfo` wraps) 107 µs, `NS_DNS` 119, `NS_ALL` 376. The two
     namespaces gave the same addresses as `getaddrinfo`, in the same order, for `localhost` and the host's own name.
     `NS_ALL` also asks the e-mail, Active Directory, network-location and Bluetooth providers, none of which answers
     a host name. An event wait on a thread cost 245 µs against 154 inline (the same day), which is D2's reason to
     stay inline there.
   - The proof is an order, not a time (`tests/fiber_resolve`): a fiber that resolves `localhost`, and a second that
     notes whether the first was still out when it ran. `GetAddrInfoExW` answered pending for `localhost` and for the
     host's own name 1,000 times of 1,000 each, so the test needs no slow lookup. That question stays step 3's, for
     the deadline. RED on `0.9.1142` (exit 3).
   - SPEC (*Fibers*) states that on POSIX a fiber's lookup still holds its core until step 7, as it states for a
     Windows pipe that has no overlapped I/O.
2. **The POSIX arm (the Mac, inside KR-3 step 7).**
   - `getaddrinfo` runs on the offload pool behind the same runtime seam.
   - A worker wakes a fiber through `kama_sched_wake`, which is safe from any thread, and wakes a thread through
     `kama_wait`.
   - A request record whose state the waiter and the worker settle with one compare-and-swap decides who frees the
     answer.
3. **The shared API (the Windows box), once both arms honour a deadline:** `resolveWith`, `ResolveOptions` and
   `connectHostWith`. Before then, a deadline on POSIX could only be ignored. On Windows a thread waits on the event
   with the time left.
4. **The proof wants a lookup that is slow on purpose.** No fixture may depend on a network, and `localhost` answers
   at once from the hosts file. Go uses a test hook (`testHookLookupIP`). How kama's harness makes one is the first
   question of step 1. It must not be a test-only switch compiled into every program. Measure that, then decide;
   nothing here is ruled by it.

<a id="s1-freebsd-balance"></a>

#### FreeBSD's `balance` (KR-227)

Listener options were ruled 2026-10-21 with `balance` on Linux and FreeBSD, and shipped in `0.9.713` (SPEC *Listener
options*) for Linux alone. FreeBSD's
balanced port sharing is `SO_REUSEPORT_LB` (FreeBSD 12+; its manual, unmeasured), not `SO_REUSEPORT`, which there
behaves as macOS's does. kama detects a FreeBSD host (`src/kama.driver.cpp`) but has no built-in FreeBSD target and no
FreeBSD leg, so a `@compileFor(OS_FREEBSD)` twin would compile nowhere this repo runs. It falls into the
`!OS_LINUX, !OS_MACOS` twin today: the backlog alone, which is correct, only narrower than FreeBSD can do. To build:
a FreeBSD leg (a CI runner or the container), then the twin, its `kama_set_reuseport_lb` helper, and the fixture's
`shared()` branch. The same leg owes `cpuCount()` its FreeBSD half: `cpuset_getaffinity`, as Linux and Windows read
their masks (`kama_isolate.h`); FreeBSD falls into the `sysconf` branch today, which sees no mask.

<a id="s1-fuzz"></a>

#### Coverage-guided fuzzing (KR-205)

`kama --help` has no fuzz command, and no doc mentions libFuzzer. A parser that reads bytes from strangers wants a
coverage-guided target. Without one, a package runs a seeded mutation loop under an ASan build, which finds only what
random bytes find. **Design first.** The questions:
- the entry: a `fn` over a `ConstView<uint8>`, with a marker or a manifest key;
- whether `kama fuzz` drives it or a documented harness does;
- toolchain reach: clang's `-fsanitize=fuzzer` needs a clang with the libFuzzer runtime. Linux's and Homebrew's
  LLVM have one, and Apple's clang does not;
- how a corpus and crashes are kept in a project.

<a id="s1-float-parse"></a>

### kama's own float parser (KR-348)

Ruled 2026-11-07, while std was made to build on bare metal (`0.9.879`–`0.9.881`, SPEC *Building*). `std::fmt::parse::<float64>` and `<float32>`, and the JSON reader, call the C library's `strtod` and
`strtof` (`kama_fmt.h`). So a bare-metal board with no C library cannot parse a float at all, and elsewhere the bits are whatever that
library rounds to.

| | parses a float with |
|---|---|
| Rust | `core`'s `dec2flt`, Eisel-Lemire since 1.55 with a big-decimal slow path; in `no_std` too |
| Go | `strconv.ParseFloat`, Eisel-Lemire since 1.16 |
| Zig | `std.fmt.parseFloat`, Eisel-Lemire |
| .NET | its own since Core 3.0, correctly rounded |
| C, C++ | `strtod`, `from_chars`: the C or C++ library's |
| kama | `strtod`, `strtof` |

Why they own it: correctly rounded whatever the C library (older ones were not), no locale, about 3 to 4 times faster than `strtod`
(fast_float's published measurement, not kama's), and available with no C library. **Ruled: kama's own, written in kama, on every
target.** Eisel-Lemire for the common case, on `std::num::mulWideU64`, which clang folds to one `mul`/`umulh` pair, and the
simple-decimal-conversion slow path that Go, Rust and Zig share for what it cannot decide. It replaces `strtod` on every target, so it
ships behind a gate measured interleaved against each OS's `strtod`, and a correctness corpus: the published test vectors and every
`float32` by exhaustion. Until it lands, a bare-metal build declares `strtod`, and a board with no C library fails at link naming it.

<a id="s1-time-zones"></a>

#### Time zones (KR-267)

Filed 2026-10-30. `std::time` has instants, durations and the civil calendar, but no zone: no lookup by IANA
name, no local zone, no offset at an instant. A database client needs it for a zoned timestamp, a server for a user's
local time. Go's `time.LoadLocation` reads the system's TZif files, with an embeddable `time/tzdata`; Java ships
`java.time.ZoneId` with bundled data; Rust leaves it to `chrono-tz` and `jiff`. **Design first:** a `TimeZone`
looked up by name (TZif v2+ with its POSIX footer rule from `/usr/share/zoneinfo`; on Windows the ICU it ships since
10 1903, or bundled data), the local zone (`TZ`, `/etc/localtime`, `GetDynamicTimeZoneInformation`), and the offset
and abbreviation at an instant, with a civil time in a gap or a fold answered explicitly rather than guessed.

<a id="s1-thread-cpu-time"></a>

#### A thread's CPU time (KR-536)

**Filed 2026-12-14, when std gained the CPU time of a process and of a child (`processCpuTime`,
`Process.cpuTime`, 0.9.1159). Verdict: scheduled; it wants a brief.** std has no CPU time for the calling thread. The
OS calls exist:
- `CLOCK_THREAD_CPUTIME_ID` (POSIX);
- `GetThreadTimes` (Windows);
- Mach's `thread_info` (Apple);
- `RUSAGE_THREAD` (Linux only).

Python has `time.thread_time` and Java `ThreadMXBean`; .NET reads it per `ProcessThread`; Go and Rust std have none.
A profiler wants it, and so does a per-worker budget.

**Why it is its own row:** under fibers (KR-3), a thread's time is the sum of every fiber it ran. So the brief settles
whether std answers for the thread, for the fiber (which needs the scheduler to account it at each switch), or for
both, each under its own name.

<a id="s1-instant-awake"></a>

#### What `Instant` counts across a sleep (KR-373)

**Ruled 2026-11-10: the monotonic clock counts the time the system is awake, on every target** (SPEC.md, *Time*). Before
it, `Instant` meant three things and SPEC said none: Linux left a suspend out, while macOS, iOS and Windows counted it.
Apple's reading was also costly and coarse, since Apple's `CLOCK_MONOTONIC` is the time of day less the boot time: it
stepped by a whole microsecond and cost 16.2 ns a read, where `CLOCK_UPTIME_RAW` through `clock_gettime_nsec_np`, as
Apple's documentation asks, steps by 42 ns and costs 8.2 (M4, 15 interleaved rounds; the step held by
`tests/time_monotonic_step`). Apple moved in `0.9.917`. Windows moved in `0.9.918`, to `QueryUnbiasedInterruptTimePrecise`:
19.6 ns a read, where kama's QPC read took 22.8 and bare QPC 16.7, each stepping by 100 ns (Ryzen AI 9 465, 15
interleaved rounds).

| | Linux | macOS, iOS | Windows | what its docs say of a suspend |
|---|---|---|---|---|
| kama before | `CLOCK_MONOTONIC`, leaves it out | `CLOCK_MONOTONIC`, counts it | QPC, counts it | nothing |
| kama now | unchanged | `CLOCK_UPTIME_RAW`, leaves it out | unbiased interrupt time, leaves it out | SPEC: awake time |
| Go 1.27 | `CLOCK_MONOTONIC` | `mach_absolute_time` | interrupt time, counts it | "the monotonic clock will stop if the computer goes to sleep" on some systems |
| Rust | `CLOCK_MONOTONIC` | `CLOCK_UPTIME_RAW` | QPC | "not specified whether system suspends count" |
| Java, .NET | `CLOCK_MONOTONIC` | `mach_absolute_time`, `CLOCK_UPTIME_RAW` | QPC | nothing |
| Zig 0.15 | `CLOCK_BOOTTIME` | `CLOCK_UPTIME_RAW` | QPC | master splits `.awake` from `.boot` |
| libuv (Node) | `CLOCK_MONOTONIC` | `mach_continuous_time`, counts it | QPC | nothing |

**Why awake time.** Every kernel measures its own timed waits without the sleep: epoll's and kqueue's timeouts, and
Windows' since Windows 8, which stopped advancing relative timeouts on wake because "when you open your laptop lid, every
timer in the system goes off all at once" (Microsoft, golang#35447). Linux made `CLOCK_MONOTONIC` count a suspend in
2018 and reverted it within the release, because "systemd and other applications rely on the documented behaviour… After
resume daemons time out" (a3ed0e43). Go withdrew counting sleep as "ill advised" (golang#24595); Rust's source picks
Apple's uptime clock because it "is the clock that all timeouts and deadlines are measured against inside the kernel".
For kama it also makes a fiber's deadline, which the scheduler arms as a kernel wait, agree with the `Instant` it was
taken from, and a frame time after a wake a frame's, as iOS's `CADisplayLink` and Android's `Choreographer` time frames
on the same clocks. **The cost:** a span that must include time asleep (WireGuard's rekey, a lease) reads the wall
clock, which jumps; that clock is KR-373.

**KR-373's brief: a clock that counts a suspend (prepared 2026-11-13 on the Windows box; ruled 2026-11-14, all eight
decisions as recommended; decision 7's wait is KR-391).** It is for a span
that the other side of a protocol counts in its own seconds, asleep or not: a lease, a token's lifetime, a cache entry's
TTL, a session ticket, a rate window, a rekey. Linux's WireGuard checks every key's age against
`ktime_get_coarse_boottime_ns()` (`wg_birthdate_has_expired`, `timers.h`). On `Instant` such a check passes after a
night asleep; on the wall clock it moves whenever NTP or a user does.

| | counts a suspend | does not | one type or two | a wait on it |
|---|---|---|---|---|
| Swift 5.7 (SE-0329) | `ContinuousClock` | `SuspendingClock` | two `Instant` types; mixing them does not compile | `Task.sleep(until:clock:)` on either, `.continuous` by default |
| Zig master (`std.Io.Clock`) | `.boot` | `.awake` | one `Timestamp` carrying its clock; mixing is a run-time `assert` | a deadline on either |
| Go | `ExternalNow` (#36141, accepted 2021-06-02, unbuilt) | `time.Now`'s monotonic part | one `time.Time` that knows its kind | `ExternalSleep`, `ExternalNewTimer`, unbuilt |
| Android | `elapsedRealtimeNanos()` | `uptimeNanos()` | plain `long`s | `AlarmManager`'s `ELAPSED_REALTIME` |
| Python | `clock_gettime(time.CLOCK_BOOTTIME)`, Linux only | `monotonic()` | floats | |
| Rust, C++, Java, .NET | none | | | |

Rust's `Instant` says it is "not specified whether system suspends count", and its libs team closed both moves to
`CLOCK_BOOTTIME` unmerged (#87907, #88714) because futex and pthread condvars wait only on the realtime and monotonic
clocks. C++'s `steady_clock` says nothing either way, and libc++ on Apple counts a sleep where libstdc++ on Linux does not.
POSIX has no `CLOCK_BOOTTIME`.

| target | counts a suspend | `Instant` reads | |
|---|---|---|---|
| Linux, Android | `CLOCK_BOOTTIME` (2.6.39) | `CLOCK_MONOTONIC` | in the vDSO since 5.3 on x86-64 and arm64 (`VDSO_HRES`), a syscall before; timerfd takes it since 3.15 |
| macOS, iOS | `CLOCK_MONOTONIC_RAW`, which is `mach_continuous_time` (10.12, iOS 10) | `CLOCK_UPTIME_RAW`, which is `mach_absolute_time` | |
| Windows | `QueryInterruptTimePrecise` | `QueryUnbiasedInterruptTimePrecise` | QPC counts a suspend too |
| browser, node | none | `performance.now()` | HR-Time says nothing of a sleep (hr-time#115, open); emscripten's `clock_gettime` takes only the four WASI ids |
| bare metal | the board's | the board's `@monotonicClock` | |

FreeBSD, which kama does not target yet (KR-227), has none: its `CLOCK_BOOTTIME` is an alias of `CLOCK_UPTIME` in 14 and
of `CLOCK_MONOTONIC` in 15, whose commit says "we do not have a monotonic clock that counts suspended time" (`108de784`).

**Measured on the Windows box** (Ryzen AI 9 465, Windows 11 26200, clang 23 `-O2`, median of 15 interleaved rounds of 4M
reads): `QueryInterruptTimePrecise` 19.3 ns a read, its unbiased twin that `Instant` reads 19.4, QPC 16.8, each stepping
by 100 ns; the non-precise interrupt-time reads cost about 2 ns and step by 1 ms. The two interrupt times read the same
second to the millisecond 2.7 days after boot, and QPC sat 20 ms off them. This box has not slept since it booted, so the
suspend itself is Microsoft's word here, not a measurement: QPC's page says it counts "standby, hibernate, or connected
standby", and the unbiased page and `KeQueryUnbiasedInterruptTime` say the biased count adds what a suspend missed.

**Decisions, each ruled as recommended 2026-11-14:**
1. **A second type, not a clock parameter.** A subtraction that mixes the two does not compile, as with Swift's two
   `Instant`s. A parameter (Zig's `assert`, Go's `Time` that knows its kind) makes the same mistake a wrong span or a
   crash at run time. One way per meaning.
2. **`BootInstant`, read by `bootNow()`.** kama names a reader after its clock (`monotonicNow()`, `unixNow()`), and *boot*
   is this clock's name on Linux and OpenBSD and in Zig: every second since boot, asleep or not. Swift's
   *continuous* is the alternative, but it names a property `Instant` has too. SPEC's table of clocks gains a third row.
3. **The surface is `Instant`'s:** `since`, `elapsed`, `-` giving a `Duration`, `+ Duration`, and `Equatable`, `Comparable`,
   `Hashable`, `Sendable`. It shares `Duration`, and nothing converts one instant to the other; the time asleep over a
   span is the difference of two `Duration`s.
4. **Readers:** `CLOCK_BOOTTIME` on Linux and Android; `clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)` on Apple, the
   continuous twin of what `Instant` reads there, as Swift and Zig read it; `QueryInterruptTimePrecise` on Windows,
   looked up by API set as `Instant`'s reader is, as Swift, libdispatch and Go's master read it. On Windows it costs what
   `Instant` costs and shares its origin, so the two differ by exactly the time asleep; QPC's 2.5 ns would buy a second
   origin. Linux's and Apple's costs are measured when it is built.
5. **Where no clock counts a suspend, a program that reads `bootNow()` is refused at compile time, with the chain:
   wasm today.** Zig's `.boot` "may behave identically to `awake`", which is the silent wrong answer: a token checked
   after a night asleep reads as fresh. The refusal names what a page uses today, the wall clock (`unixNow()`).
6. **Bare metal: `@bootClock` on a `type resource` implementing `MonotonicClock`,** a third entry in the boards' hook
   table. A board that never suspends puts `@monotonicClock` and `@bootClock` on one resource, which says so; reaching
   `bootNow()` with none declared is refused as the other clocks are.
7. **No wait takes a `BootInstant` in this row; a deadline that fires across a suspend is its own row,
   [KR-391](#s6-boot-deadline).** Every wait kama has counts awake time, and a boot deadline needs a timer source per
   OS in each isolate's `Poller`. Until it lands, a program sleeps on the awake clock and checks `bootNow()` when it
   wakes.
8. **Proof:** fixtures for its step and its monotonicity beside `time_monotonic_step`, and one that a span on
   `BootInstant` is never shorter than the same span on `Instant`; xfail fixtures for a mixed subtraction, for `bootNow()`
   on wasm and for a board that declares none. A suite cannot suspend its host, so a probe reads both clocks across a
   minute asleep, once by hand on the Windows box and once on the Mac.

**Built `0.9.946`** (the record is SPEC.md's *Time*), as decided, and two things the decisions did not foresee:
- **The refusal on wasm needed the board walk to run on a hosted target.** `std::process`'s refusal on wasm is at the
  import; the only walk that names the chain was `checkBoardHooks`', which ran on bare metal alone. It now runs where a
  target lacks a service, and FreeBSD joins wasm there, since its `CLOCK_BOOTTIME` is a clock that leaves the sleep out.
- **A resource that was two clocks did not compile.** `@monotonicClock` and `@wallClock` on one board resource defined
  `kama_monotonic_clock` twice, and C refused it (measured on `0.9.945`). One resource is now one instance, whatever
  clocks it is; the board fixture is its monotonic and its boot clock (`tools/check-embedded.sh`).

Measured on the Windows box (`bench/time/clocks.kama`, `--release`, median of 15 interleaved rounds of 4M): `bootNow()`
19.1 ns a read, `monotonicNow()` 19.6, `unixNow()` 3.9. **Owed before KR-373 closes:** `bench/time/suspend.kama` across a
minute of real sleep on the Windows box (the user, when free) and on the Mac, where `asleep` must jump by the sleep and
`awake` must not; and `clocks.kama` on Apple and Linux, whose readers this box can only compile. Then this section goes,
with the row.

Sources: [clock_gettime(2)](https://man7.org/linux/man-pages/man2/clock_gettime.2.html), Apple's `clock_gettime.3`
(the SDK's man page, lines 67–84) and [Libc's clock_gettime.c](https://github.com/apple-oss-distributions/Libc/blob/71bbe350ab79eef58113991d817ccc6165061a64/gen/clock_gettime.c),
[QPC](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps),
[QueryUnbiasedInterruptTimePrecise](https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-queryunbiasedinterrupttimeprecise),
[golang#24595](https://github.com/golang/go/issues/24595), [golang#35482](https://github.com/golang/go/issues/35482),
[golang#35447](https://github.com/golang/go/issues/35447#issuecomment-552115687), [Go 16d46baf](https://github.com/golang/go/commit/16d46baf6f96),
[Rust's unix time.rs](https://github.com/rust-lang/rust/blob/ac8310ba643a3796cbe77d2e06944d7c8513999f/library/std/src/sys/time/unix.rs),
[Rust's `Instant`](https://doc.rust-lang.org/std/time/struct.Instant.html),
[Zig 0.15.2 time.zig](https://codeberg.org/ziglang/zig/src/tag/0.15.2/lib/std/time.zig),
[.NET's minipal time.c](https://github.com/dotnet/runtime/blob/52236d5d2b12625093081b2409c6706ee67f4f78/src/native/minipal/time.c),
[libuv darwin.c](https://github.com/libuv/libuv/blob/ac325226bd37e9ca978694dd01b7cf600f05a339/src/unix/darwin.c),
[Linux a3ed0e43](https://github.com/torvalds/linux/commit/a3ed0e4393d6885b4af7ce84b437dc696490a530).
KR-373's brief, read 2026-11-13: [SE-0329](https://github.com/swiftlang/swift-evolution/blob/edf3d1b52952bf2fbe4b5531fa9d27e157fc88b7/proposals/0329-clock-instant-duration.md),
[Swift's Clock.cpp](https://github.com/swiftlang/swift/blob/d715c738f99b2bb60669ddbb76d9438054993d66/stdlib/public/Concurrency/Clock.cpp#L111-L171),
[libdispatch's time.h](https://github.com/swiftlang/swift-corelibs-libdispatch/blob/22798930c98f60dcdbd8ede3edb560be6abf4a81/src/shims/time.h#L139-L181),
[Zig master's Io.zig](https://codeberg.org/ziglang/zig/src/commit/8dfb7a7cca0ed2132507f2ca71b0d1a04f5cda15/lib/std/Io.zig#L868),
[golang#36141](https://github.com/golang/go/issues/36141),
[Rust #87907](https://github.com/rust-lang/rust/pull/87907#issuecomment-901394948) and [#88714](https://github.com/rust-lang/rust/pull/88714),
[Android's SystemClock](https://developer.android.com/reference/android/os/SystemClock),
[timerfd_create(2)](https://man7.org/linux/man-pages/man2/timerfd_create.2.html),
[Linux 361f8aee](https://github.com/torvalds/linux/commit/361f8aee9b09) (`CLOCK_BOOTTIME` in the generic vDSO),
[FreeBSD 108de784](https://cgit.freebsd.org/src/commit/?id=108de784513d87bbe850e7b003a73e26b5b54caa),
[hr-time#115](https://github.com/w3c/hr-time/issues/115),
[QueryInterruptTimePrecise](https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-queryinterrupttimeprecise),
and Linux's WireGuard `drivers/net/wireguard/timers.h`.

<a id="s1-recovery-unwinds"></a>

#### A panic aborts, or is recovered at a declared boundary that runs every destructor (KR-502)

**Ruled 2026-12-10 (user): the direction is C below, and D1–D10 as recommended, each provisional on its probe.** Abort
by default; recovery only at a boundary the program declares, and it always runs destructors. The user's condition: where
a recommendation is uncertain, probe and read the prior art before building on it. The session that builds this opens
with the probes listed under *Probes owed first*.

**The problem.** A panic is a bug caught at run time (a bounds miss, an overflow, a failed assert, out of memory), and
kama aborts on it: "a bug that can't continue; recoverable errors use `Result`". The one exception, an `@onPanic` region,
recovers by a longjmp that runs nothing in the frames it abandons. That is sound only while those frames own nothing
with a destructor, which the region gate proves by listing owners. In two days it missed four:
1. `Map` growth's new table (fixed in `0.9.1114`);
2. a constructor's half-built `this` (a defect then, closed by this step);
3. an assignment's temporary;
4. `addAll`'s copies past `len`.

Each leaked, and each traps the next `Arena.reset()`. The gate also makes a region nearly unusable: it may own no
`string`, no container, nothing with a destructor.

**Why recover at all.** The reason is blast radius: one bug in one part should not end everything. The cases, read
2026-12-10:
- a callback on a thread the OS owns (SPEC's own case: "the mixer dies and the game goes silent");
- a server: Go's `net/http` "assumes that the effect of the panic was isolated to the active request";
- tasks: Rust's `join`, "If the associated thread panics, Err is returned"; tokio forwards a task's panic "to the
  task's JoinHandle and all other spawned tasks continue running";
- test runners: Rust's libtest runs each test under `catch_unwind`, and "The rustc test harness currently requires unwind
  behavior";
- supervisors: Erlang's "A supervisor can restart a worker if something goes wrong".

**Recovery has two problems, and running destructors fixes only the first.**
1. *Leaks:* the abandoned frames own things. Fix: run their destructors. Every language read that recovers does:
   C++ ("Each object with automatic storage duration is destroyed"), Rust ("live objects in those frames that implement
   Drop will have their drop methods called"), Go's deferred calls, Java's and C#'s `finally`. The ones that run none
   (Swift, Zig, Rust under `panic=abort`) do not recover at all.
2. *Damaged state that survives:* the bug may have left something half-updated. Rust names it (`UnwindSafe`, broken
   "logical invariants") and poisons a mutex "if it recognizes that the thread holding it has panicked". The clean
   answer is a boundary that discards everything the failed code could touch: Erlang's process, a Rust thread whose
   `join` answers `Err`. kama's **isolate** is already that shape: "its own stack, heap and module statics", reached
   only through channels, `Atomic` and `Locked` (SPEC *Isolates*).

**The options weighed.**

| | a program with no recovery | pros | cons |
|---|---|---|---|
| A. abort only, `@onPanic` removed | free | simplest; never runs on damaged state | a bug in a callback ends the process; no containment for servers, tasks, tests, plugins |
| B. today's regions, the gate's list finished | free | small | soundness rests on a list that missed four times; a region may own nothing; damaged state survives |
| **C. abort by default; declared boundaries that run destructors, the isolate the general one** | free | memory-sound by construction; the isolate boundary also discards damaged state; one construct | real work; code a boundary reaches pays code size |

**How C-emitted code runs destructors** (probed 2026-12-10, `.scratch/brief497/`):

(a) *The toolchain's unwinder:* `__attribute__((cleanup))` under `-fexceptions`, raised by `_Unwind_ForcedUnwind` (as
glibc's thread cancellation does) or by a C++ throw.
- It ran every cleanup, innermost first, on Apple clang 21, gcc 13.3 and clang 18.1, and none without the flag.
- On emsdk 7.0.4, native wasm EH ran none, and `-fwasm-exceptions -fexceptions` crashed its clang. Only the JS-based
  EH works ("relatively high overhead").
- MSVC's C has no `cleanup` (SEH `__try/__finally` is a second spelling, unprobed). On bare metal, ARM's EHABI tables
  are "an overhead on all functions".
- It would also charge every function of every program that owns a local, as Rust's default does ("The unwinding code,
  however, does require extra binary size").

(b) *kama's own cleanup chain:* each owner in a body a boundary reaches (a destructible local, a constructor's built
field, an assignment's temporary) pushes `{prev, place, drop}` where it becomes live and pops where the emitter drops
or moves it today. Recovery walks the chain to the boundary's mark, running each drop, then longjmps.
- It is one C shape on every target, with no toolchain flag.
- An owner registers where it is dropped, so the normal path, which every fixture and the san leg exercise, is the
  list recovery walks. The gate's list had no such check.
- The chain's head belongs to a fiber, saved and restored by the switch as its stack is.

**Cost, measured.**
- *A program with no boundary:* none. No recovery code is emitted at all today (`setjmp` 0, guards 0 in the emitted
  C), and the chain keeps that shape.
- *One region added to a small program:* +252 bytes of code (6,252 → 6,504, `--release`, arm64).
- *The chain in a function with two owned locals and five calls* (200 M calls, 15 interleaved rounds, min, M4, `-O2`):

| arm | ns a call | instructions |
|---|---|---|
| today: explicit drops | 5.15 | 24 |
| (a) `cleanup`, `-fexceptions` | 5.43 | 34, plus a 40-byte table entry |
| (b) chain push and pop | 5.18 | 46 |

  All are inside this box's ±13% drift: the cost is code size, not time, in a call-dominated function.
- *Owed:* an isolate boundary's reach can be most of a server, so step 2 ships only behind a measurement on
  `examples/httpd` and `bench/server` with the handlers under a boundary. Parity is the bar; if it misses, this is
  re-ruled.

**The decisions.**
- **D1. Abort stays the default.** A panic is recovered only at a boundary the program declares with `@onPanic`, so
  `grep @onPanic` lists every place a panic can be survived.
- **D2. Recovery always runs the destructors of the frames it leaves,** innermost first, by the chain (b), emitted only
  in bodies a boundary reaches. (a) is rejected: no native wasm, a second spelling on MSVC, tables on bare metal, and a
  cost in every program.
- **D3. The gate's refusal of a destructible owner goes, and `@noheap` is no longer required beside `@onPanic`.** A
  callback that must not allocate still says `@noheap`, for its own reason. The half-built constructor's defect closes with
  it: a constructor's built fields are registered and dropped, as C++ and Rust do.
- **D4. One construct, placed at the boundary.** `@onPanic` on a callback's body is today's use. `@onPanic` on an
  isolate's entry makes the isolate the boundary: at its panic every frame's owners drop (its `Sender`s close their
  channels, its sockets close) and the isolate ends. Probed 2026-12-10: a scoped isolate with an `@noheap @onPanic`
  entry that divides by zero ends, and `main` joins and goes on. Today that needs an entry that owns nothing.
- **D5. A panic that ended an isolate is raised again in whoever joins it** (re-ruled 2026-12-12 after the probes,
  which found an enum would be dropped silently by `give h.join();`). `join()` stays `void`. The explicit `join`, the
  handle's drop and the scope's brace each raise the child's message and place again. A spawner that contains it asks
  with a second method answering `Result<Unit, Panicked>` (name open; `joinCaught()` is a placeholder), which the
  discarded-`Result` rule holds to being handled. A drop-join's raise is inside a destructor, so it ends the process
  (D10): only an explicit join can be caught by the joiner's boundary.
- **D6. A panic while the thread holds a lock that may write its value is never recovered** (re-ruled 2026-12-12 after
  the probes; poisoning was the ruling before). The value is every handle's, so no boundary short of the process
  discards what the panic may have half-written. One check in `kama_try_recover`, in step 1; a shared (read) window
  does not count. SPEC's "There is no poisoning" stays true, and there is no poison state and no API to take a
  poisoned value.
- **D7. A child that borrows its parent's frame is not its own boundary.** A scoped `spawn` with a `ref`, a
  `spawn job`, a `parallel_for`, a `parallel_spawn` and a scope's fibers may have half-updated what they borrowed, so a
  child's panic is raised again in the scope's owner at the brace, after every child has joined, and lands on the
  owner's boundary or ends the process. Rust's `thread::scope`: "If any of the automatically joined threads panicked,
  this function will panic"; rayon: "any panics are propagated at that point". Until this step is built, a boundary
  that reaches one stays refused, as today.
- **D8. A fiber's panic is its isolate's, first.** Fibers of one isolate share its statics and `Shared` storage, so the
  isolate is the clean boundary, and when it ends every fiber's chain is walked. A boundary at one fiber (a request
  ending alone, Go's `net/http`) is **scheduled as the last step, with its own brief**: the access model already
  records which `Shared` storage a fiber has open, which is what would be poisoned.
- **D9. O1, O2 and O3 stay.** A fault inside a destructor, the program's own or one recovery runs, ends the process
  (C++'s `std::terminate`). A region takes no `out`. std keeps raw ownership visible at each call into user code, as
  the `Map` record does, since the chain covers what the emitter owns, not what unsafe code holds in a raw pointer.
- **D10. Never recovered:** a stack overflow, a fault inside the panic hook, a panic while a destructor runs. The
  process-level hook still does not run for a recovered panic.
- **D11. A region writes only what it owns** (ruled 2026-12-12, under *Probes run 2026-12-12*): writable state enters
  a region's root by ownership (in by value, out by the return) or through an `UnsafePtr` in `unsafe` code; a writable
  `ref`, a writable view, a written receiver, a `Shared` or `Weak` handle and a non-atomic static written anywhere the
  region reaches are refused, and a recovery drops what the region owned. `recover:` takes `Optional::None` (D11c).

**GOALS audit.**
- #3 (deterministic lifetimes): destructors run on the recovered path too.
- #3a (safety): nothing is abandoned.
- #4 (one way): one construct and one mechanism.
- #5 (explicit): a boundary is declared where it stands.
- The performance invariant: nothing is emitted outside a boundary's reach.
- Consistent with kama's practice: the isolate is already the unit of shared-nothing execution, `PanicInfo` already
  carries the message, and the runtime already keeps a per-isolate list a recovery puts back.

**Build order, each step its own commits and gate:**
1. The chain, and regions that run destructors. The gate's owner refusals retire (their xfails become passing
   fixtures), and the half-built constructor's defect closes.
2. The isolate boundary. `join` raises again and `joinCaught()` answers (D5), an isolate's fibers end with it, and the
   server measurement is taken.
3. (Lock poisoning, retired by D6's re-ruling: the check ships in step 1.)
4. Propagation from children that borrow (scoped spawns, jobs, `parallel_for`).
5. The fiber boundary's brief.

Each step that changes a safety rule gets an independent review before its commit.

**Probes run 2026-12-12** (`0.9.1126`, macOS arm64, ASan and UBSan). Each program was run, and each source was read for
this section, not recalled. Two corrections came out of them, to D5 and D6. **Both were ruled as recommended
2026-12-12** (the decisions above carry them). The user's goal behind the ruling, "I definitely want to prevent corrupt
and incorrect data", opened D11 below.

*D7: how a child's panic reaches the joiner. It never does.* Every fault leaf goes through `kama__fail`
(`kama_runtime.h`), which writes the message, tries recovery, runs the hook and calls `abort()` on whichever thread
panicked. One program per case:

| the panic is in | what happened |
|---|---|
| a `parallel_for` chunk on the pool / run inline (`chunks: 1`) | the message, then exit 134; the waiter in `jobBarrier` never learns |
| a `spawn job` child | the message, exit 134 |
| a scoped isolate's entry | the message, exit 134 |
| a fiber | the sibling's `join` and the line after it ran, then the panic ended the process (134), not the fiber or the isolate |
| an isolate whose entry is `@onPanic`, scoped and by handle | recovered on its own thread; the brace and `give h.join();` return normally, and the spawner cannot tell |
| a chunk that calls a region | recovered on the worker's own slot (one chunk answered `recover:`), exit 0 |
| **a region called inside a `Locked` window** | **recovered; the window then closed normally, and another isolate read `a=1 b=0`** |

None of `kama__isolate`, `JobGroup` or `JobChild` carries panic state. `PanicInfo` is a stack local pointing into a
1024-byte buffer on the panicking thread. So step 4's propagation needs a copy of the message and place in the child's
record, recovery armed in the job and isolate trampolines, and a re-raise in the joiner after the brace has joined
every child. The last row of the table is the D6 hole below, live today.

*D6: a lock held across a recovered panic. Read:*

| | what a lock held across a panic does | source |
|---|---|---|
| Rust std | poisoned: "a mutex becomes poisoned if it recognizes that the thread holding it has panicked"; "Most usage of a mutex will simply unwrap() these results, propagating panics among threads"; "only advisory" (`into_inner`), and "the panic detection is not ideal" | [Mutex](https://doc.rust-lang.org/std/sync/struct.Mutex.html#poisoning) |
| Rust `nonpoison` (nightly) | released: "will not become poisoned when a thread panics while holding a guard". The ACP's problem: "you are forced to handle lock poisoning"; accepted 2024 with "in a future edition, we can change which type is exported as std::sync::Mutex"; the edition-2027 default is still open | [nonpoison](https://doc.rust-lang.org/nightly/std/sync/nonpoison/index.html), [ACP 169](https://github.com/rust-lang/libs-team/issues/169), [#149359](https://github.com/rust-lang/rust/issues/149359) |
| parking_lot | released: "No poisoning, the lock is released normally on panic." (no rationale given) | [docs.rs](https://docs.rs/parking_lot/latest/parking_lot/type.Mutex.html#differences-from-the-standard-library-mutex) |
| Go | released, if the program deferred the unlock (the idiom the blog teaches) | [defer, panic and recover](https://go.dev/blog/defer-panic-and-recover) |
| Java | released: "If execution of the Block completes abruptly for any reason, then the monitor is unlocked" | [JLS 14.19](https://docs.oracle.com/javase/specs/jls/se21/html/jls-14.html#jls-14.19) |
| C++ | released: "When control leaves the scope … the lock_guard is destructed and the mutex is released" | [lock_guard](https://en.cppreference.com/w/cpp/thread/lock_guard) |

No language read aborts. They release (and other threads read whatever was half-written), or they poison. Poisoning is
Rust's alone, and its own maintainers accepted non-poisoning versions and are weighing them as the default. The thread
records both views: "Without poisoning you are way too likely to keep limping around" against a poison "putting the
program into a permanent bad state when it would've been fine otherwise", and "the poison behavior is on best-effort
basis and must NOT be relied for safety purpose".

kama's hole today: the gate refuses a lock window inside a region, but not a region inside a window. So the table's
last row already releases silently, which D6 rules out.

**Correction for D6, ruled 2026-12-12: a panic while the thread holds a lock is never recovered**, the
alternative this section named, instead of poisoning. The reason is D4's own: the boundary that discards damaged state
is the one that owns it. An isolate owns its stack, heap and statics. A `Locked` payload is shared by every isolate
holding a handle, so the only boundary that discards it is the process. A poisoned lock keeps the process up with every
isolate that touches the lock panicking at each `lock()`; that is the permanent bad state Rust's thread describes, and a
supervisor restart (systemd, Kubernetes, Erlang's way) recovers cleanly where a poison cannot.

What each side gives up:
- *Abort:* a bug inside a locked section ends the process even under a boundary, as one inside a destructor already
  does (D10). The windows that run user code are where it lands: a `ConcurrentMap` shard's `equals`, copies and drops.
- *Poison:* a flag in every lock cell, a list of the locks each thread holds so recovery can mark them, `ConcurrentMap`'s
  shards, and a typed way to take a poisoned value. All of that is to keep alive a process whose shared state is
  already marked unusable.

It is one check, `kama_locks.held` (kept in every build, `kama_locked.h`), in `kama_try_recover`. It covers both shapes
and keeps SPEC's "There is no poisoning" sentence true. A shared (read) window cannot write its payload, so only an
exclusive hold needs to block recovery, as Rust poisons an `RwLock` only in write mode. **Step 1 builds this check
under either ruling**: it is D6's interim already ("never released silently"), and with poisoning, step 3 would replace
it.

*D5: what `join` answers.*
- The corpus has 38 `Isolate` handles: 22 joined by `give h.join();` and 15 by the handle's drop. 86 files use the
  handle-less scoped `spawn`.
- `Fiber<R>.join()` already answers `R`.
- kama refuses a discarded `Result` (`emitDiscardedValue`) and drops a discarded plain enum silently. So D5's enum would
  keep the 22 statements compiling, and a discarded one would swallow a contained panic without a word.

Read:

| | `join` answers | an unjoined or dropped handle | a caught panic printed by default |
|---|---|---|---|
| Rust | `Result<T>`, `Err` the payload; `Result` is `#[must_use = "this Result may be an Err variant, which should be handled"]` | `JoinHandle` drop detaches (lost); `thread::scope`: "If any of the automatically joined threads panicked, this function will panic." | yes: the hook "is invoked when a thread panics, but before the panic runtime is invoked", and it runs "before the panic is caught" |
| tokio | `Result<T, JoinError>` (`is_panic`) | "its return value is lost"; other tasks continue | not stated |
| Swift | `value` "propagates that error" (throws) | — | — |
| Erlang | a link's exit signal carries the reason (the linked process dies with it unless trapping exits); a monitor gets `{'DOWN', Ref, process, Pid, Reason}` | — | `proc_lib`: "a crash report is generated, which is written to terminal by the default logger handler" |

Sources: [JoinHandle](https://doc.rust-lang.org/std/thread/struct.JoinHandle.html),
[result.rs](https://github.com/rust-lang/rust/blob/master/library/core/src/result.rs),
[scope](https://doc.rust-lang.org/std/thread/fn.scope.html), [set_hook](https://doc.rust-lang.org/std/panic/fn.set_hook.html),
[catch_unwind](https://doc.rust-lang.org/std/panic/fn.catch_unwind.html),
[tokio JoinHandle](https://docs.rs/tokio/latest/tokio/task/struct.JoinHandle.html),
[Task.swift](https://github.com/swiftlang/swift/blob/main/stdlib/public/Concurrency/Task.swift),
[Erlang processes](https://github.com/erlang/otp/blob/master/system/doc/reference_manual/ref_man_processes.md),
[proc_lib](https://github.com/erlang/otp/blob/master/lib/stdlib/src/proc_lib.erl).

Every typed language answers a `Result` (or throws). Propagation is the default where the join is implicit: Rust's
scope and Erlang's link.

**Correction for D5, ruled 2026-12-12: `join()` stays `void`, and a panic that ended the isolate is raised
again in whoever joins it.** That covers the explicit `join`, the handle's drop and the scope's brace, with the child's
message and place. A spawner that contains it asks with a second method answering `Result<Unit, Panicked>`, which
kama's discard rule then holds to being handled. (The name is open; `joinCaught()` is a placeholder.)
- There is one rule for every implicit join, Rust's `scope` and Erlang's link: a panic is never lost.
- The common case stays the short spelling: the 22 statements and 15 drops keep their meaning, "wait for it; its failure
  is mine", with no source break.
- `Fiber<R>.join()` keeps answering `R` under the same rule when D8's step comes.
- `grep @onPanic` still lists every survivable place (D1): without one on the entry, the process ended at the panic.

The fork: D5 as ruled, or Rust's own shape (`join()` answers the `Result`), is defensible. It is one method, at the
cost of editing the 22 statements to `_ = give h.join();`, which reads as "ignore a failure" on isolates that cannot
return one.

*Reporting* (D10 unchanged): a recovered panic is reported in kama as in the prior art. The fault leaf writes its
message before recovery (every probe above printed it). Only the user's hook stays reserved for termination.

*D8: one request's failure* (for step 5's brief):
- Go's `net/http` serves each connection on its own goroutine (`go c.serve(connCtx)`), recovers, logs "http: panic
  serving …" and closes the connection. It only "assumes that the effect of the panic was isolated to the active
  request". A goroutine the handler started is outside it, and `TimeoutHandler` carries its goroutine's panic back over
  a channel and panics again
  ([Handler](https://pkg.go.dev/net/http#Handler), [server.go](https://go.dev/src/net/http/server.go),
  [spec](https://go.dev/ref/spec#Handling_panics)).
- tokio's unit is the task: "The panic's error value is forwarded to the task's JoinHandle and all other spawned tasks
  continue running" ([Builder::unhandled_panic](https://docs.rs/tokio/latest/tokio/runtime/struct.Builder.html#method.unhandled_panic)).
- tower-http's `CatchPanic` turns a handler's panic into a 500
  ([catch_panic](https://docs.rs/tower-http/latest/tower_http/catch_panic/index.html)).
- Cowboy creates "a new process for every request coming in"; "The request processes are never reused", and "Erlang/OTP
  will reclaim all memory at once"
  ([flow_diagram](https://github.com/ninenines/cowboy/blob/master/doc/src/guide/flow_diagram.asciidoc)).
- None of these protects state shared between requests. Go and tokio do not say so; Erlang shares none.

kama's fiber boundary would be Go's and tokio's shape plus what they lack. The access model's record of a fiber's open
`Shared` storage marks what the request could have touched, and under D6's correction a held lock still ends the
process.

*D2: a prediction for step 2's gate.* With every drop call counted in `examples/httpd`'s emitted C, one request makes 27
to 37 drops (std's own included): 37 for `GET /`, 27 for `/index.html`, 30 for a 404. That is about 11 instructions an
owner (46 against 24 for two owners in the micro-benchmark above), so 300 to 400 instructions a request, against a
request that makes at least five system calls. The prediction is a few percent of the handler's CPU at most, and under
noise at the socket. The measurement stays step 2's gate: `bench/server`'s fiber arm cannot sit under a region today (a
region refuses a park in a fiber program), so its handlers can only be measured under the isolate boundary.

Probe programs, outputs and the quotes: `.scratch/kr502-probes/` (README inside).

**Step 1's build map** (from the emitter as of `0.9.1126`; every site is in `src/kama.cemit.cpp` unless named otherwise):

*The record is per frame, not per owner* (revised 2026-12-12, while laying the plumbing). A record per owner, linked
where its C declares it, lives in a C block, and the emitter opens many blocks and jumps that are not kama scopes:
`guardHoisted`'s `goto` over a temp's build, a loop condition's temps hoisted outside the body's scope, a `match` arm's
`switch` block. A record linked in one of them, and not unlinked before its block ends, leaves the chain pointing into
dead stack, which is a crash during recovery. So each body a region reaches gets one frame record instead:
- `void* kama__fs[N] = {0};` and the record `{prev, slots, drop}`, linked at entry. The region root links its own
  frame after its landing pad takes the mark, so the walk covers it.
- Each owner takes a slot index when the emitter registers it. One store sets the slot to its place after the value
  is built, and one store clears it after the value is dropped or moved.
- `drop` is a function generated after the body: `if (s[i]) T_i__kama_dtor(s[i]);` for each slot, newest first. That
  is a typed call, so there is no function-pointer cast (wasm's `call_indirect` checks signatures).
- The frame unlinks at every function exit, which the emitter already centralizes (`emitUnwindAll` and the root's
  fall-through).

Slots cannot dangle, since they live for the whole frame. The only failure that can drop twice is a missed clear, and
a missed set only leaks. `N` is known only after the body is written, so the prologue is a placeholder the emitter
fills afterwards, as a constructor's buffered prologue already is. A body with no owners emits nothing.

*The runtime* (`kama_runtime.h`, under `KAMA_ONPANIC`, so a program with no region is untouched):
- The frame head is `KAMA_ISOLATE_LOCAL` beside `kama_recover_top`.
- `kama_recover_t` saves the head's mark when the region arms.
- `kama_try_recover` refuses to recover while an exclusive lock is held (D6, `0.9.1130`). Otherwise it turns recovery
  off, calls each frame's `drop` from the head down to the mark (a panic in one of those drops ends the process, D10),
  resets the head to the mark, and longjmps.

*Which bodies carry it.* Which bodies a region reaches is known only after emission (`buildCallGraph`, read off the
emitted C), so a frame is gated per body the way O1's disarm guard is: a tentative `static` flag (`openDisarm`,
`disarmedBodies`, `emitDisarmGuards`), set for each body a region reaches and folded away in a body none reaches. A
destructor and a body C can enter run with recovery off, so they need no frame.

*Set* goes after an owner's C is built, not where the emitter registers it. Hoisted temps are registered before
`flushHoisted` writes them, so their sets follow the flushed lines; a temp built only on some paths (`guardHoisted`)
sets its slot from its `kama_dfN` flag. The owners are:
- what `recordDestructibleLocal` (25 callers) and `recordDestructibleOwner` already see;
- the four the gate never saw: a constructor's fields as each is built (`emitMethodOrCtorBody` and `emitAggregateFill`,
  the facts `emitDropBuiltFields` already uses), every `kama_asgnN` temp, the `foreach` owning temp, and the consumed
  `match` binding.

A constructor's field slots clear when it completes, and the caller's owner takes over.

*Clear* follows every drop the emitter writes outside the frame's exit: `dropStmtTemps`, `dropCondTemps`,
`emitDiscardedValue`, an assignment's old value, and a scope's drops when the frame lives on (a loop's next pass reuses
the slot).

*A move* clears the slot at `markMoved`, the one choke point, and an assignment that revives the target sets it again.

`markMoved` is compile-time only today ("there is no drop flag"), so the clear is the first run-time drop flag kama
emits, and *where* it lands decides soundness. A clear too late (after the callee took the value) is a double drop; a
clear too early (before a later argument that can panic) is a leak. Probed: `take(t: give x, v: g(z: z))` emits
`kama_seqarg0 = k_x;` and then `take(kama_seqarg0, g(k_z))`, so the value sits in a temp nothing records while `g` may
panic. The rule step 1 builds, for each value in flight: it has a slot (the `kama_seqargN` temps join the four unseen
owners), or its window holds nothing that can panic. In a body a region reaches, a call that moves an owner into a
by-value parameter has its other arguments hoisted first. The clear then sits right before the call, with only loads
between it and the callee's own set of that parameter's slot.

*Fibers.* The head stays per thread for step 1. That is sound while the park rule stands: a body whose frame is linked
and that reaches a park is refused, and `kama__sched_parkClean` also asserts no frame is linked. Moving the head per
fiber is step 2's.

*std* (D9). Each std constructor that defect listed is made red first by an element copy that faults, then restructured so its
partial state is a whole owner (built into a local and moved into `this`), or records its raw block as `Map` does.

*The gate retires:* the owner walk, with its `borrow` variant (dead code: nothing sets the flag since recovery restores
the access list), and the `@noheap` requirement. The park walk, the job refusals, O1, O2 and O3 stay.

*Commits, each with its own gate:*
1. D6's check, with its fixtures: **shipped `0.9.1130`.**
2. The frame for the owners the emitter already records, with the gate still in place: no behaviour changes, and a
   program with no region emits byte-identical C across the corpus. Proven before commit on probes built with the owner
   walk switched off in a scratch build. **Shipped `0.9.1138`.** As built, where it differs from the map above:
   - The drop function is declared before the body's signature, beside the tentative guard (both `KAMA_UNUSED`), and
     defined after the body. The call graph counts the frame's reference to it as an edge, so pruning keeps it.
   - Each exit's unlink is a placeholder line, settled when the body is done: an early `return` comes before owners
     declared after it, and a body with no owner writes no frame at all.
   - A named owner is set at the end of the statement that declares it, and only the sets that statement owes: a
     `return` inside a `match` arm of its initializer comes before the local exists. A `foreach` element is set right
     after its binding, inside the pass. A temporary is set from its own hoisted run, never after the statement, whose
     end drops it. A `slot` is set when filled: by an assignment, an `out` argument, a method on it or `addr(of:)`.
   - A move's clear travels with the C that hands the value on: after the line at a statement site, after the hoisted
     line that moves it, or inside the value as `(clear, value)` at an argument, a variant field or a consuming receiver,
     so it runs on every test of a loop's condition and only on the path of an operand that runs sometimes.
   - **`./dev test frames`** (`KAMA_CHECK_FRAMES=1`) builds every fixture with a frame in every body, linked only where a
     region reaches it, and checks each entry where the program drops or moves its owner and at every exit. A missed set
     would leak on a recovery; a missed clear would drop twice. Every fixture passes under it, so the list a recovery walks is the list
     the normal path keeps, on every fixture. It also names, at compile time, a move whose clear no site placed. Five
     guards fail under it by design: it frames programs with no region, which a bare-metal or wasm32 build, or a check
     that reads the C's text or a breakpoint's line, does not expect.
   - Probes (`.scratch/kr502-step1/probes/owners.kama`, owner walk off): 13 shapes (a root local, two frames down, nested
     blocks, a loop with `break` and `continue`, an early return, a `match` arm, a by-value parameter, a local given to
     the callee that faults, recursion, nested regions, a local given away and assigned again, a `slot` filled by `out`,
     a temporary built only when `&&`'s left side holds), and a second recovery on the same thread: `made == drops` in
     every one, clean under ASan and UBSan.
3. The four unseen owners and the `kama_seqargN` temps, with the in-flight call rule; the half-built constructor's `Pair` goes green.
   **Shipped `0.9.1139`.** As built:
   - A constructor's destructible fields each take an entry, kept by the frame apart from the scopes (so the move
     analysis reads no new local): set at the end of the prologue for a field the default fill left holding a value,
     and at the end of the statement that assigns one; cleared at every exit, since the value goes to the caller, or its
     built fields are dropped after the frame has left the chain (`emitDropBuiltFields` runs after the unwind). That defect's
     program is the fixture `onpanic_ctor_half_built`: red on `0.9.1138` (`a` never dropped), green with the gate in place.
   - The owners declared by the line just written take their entry on the next: a `foreach`'s owning operand and its
     owning iterator, a consumed `match` binding, a `borrow`'s window guard and a closing view's alias.
   - Values in flight. In a body with a frame, a call with a by-value owner argument evaluates every other argument
     that may act first, into a temporary; a fresh owner's temporary takes an entry set once built; and every owner is
     cleared inside the call's own argument list, where nothing that can panic is left to run before the callee's frame
     takes it. A variant's payloads follow the same rule, and so do the temporaries that hold a moved value for an array
     element, a box or a variant field.
   - Not given an entry, and why: `kama_asgnN`. Between its build and the store only the old value's destructor runs,
     and a panic there ends the process (D10).
4. std's constructors.
   **Shipped `0.9.1140`.** As built:
   - `copyElements`, the one builtin every copy loop goes through, records how far a run got (`kama_frame_range`, an
     entry the body's drop walks) in a body with a frame: the copies a fault leaves past a container's `len` drop on
     recovery. That covers `addAll` and every constructor's element loop.
   - `DynamicArray.copy`, `Deque.copy`, `Map.copy` and `OrderedMap.copy` build into a local, which owns the buffer from
     the moment it is drawn, and return it; `Deque` counts its first run before its second can fault. `SortedMap.copy`
     already did; `PriorityQueue.copy` assigns a `DynamicArray` copy to a field, which commit 3 records.
   - `FixedArray`'s three fills hold the block and the elements placed so far in a `FixedFill` (hashbrown's `ScopeGuard`)
     until the array takes them, which covers all seven of its constructors. Measured, `--release`, 15 interleaved rounds
     (M4): 200 `make` + `filled` of 1M `int64`, 30.0 ms min both before and after.
   - Proven on the scratch build (owner walk off): `.scratch/kr502-step1/c4/std_copies.kama` faults part-way through each
     of `DynamicArray.copy`, `addAll`, `FixedArray.copy`, `filledWithAllocator`, `withAllocator`, `Map.copy`,
     `OrderedMap.copy`, a wrapped `Deque.copy`, `PriorityQueue.copy`, `InlineDynamicArray.copy` and `SortedMap.copy`,
     over an `Arena`: `made == drops`, and the reset finds no live block (exit 134 with the old collections, 42 now),
     clean under ASan and UBSan. Its fixtures land with commit 6, when a region may own a collection.
5. D11c, `recover:` taking a case with no payload of the region's return type. **Shipped `0.9.1141`**, ahead of the
   write rule since nothing else depends on it: `recoverValue` looks the case up among the return type's own before
   building it as a `return` would (`_variantTargetType`), so a wrong one is one sentence in the region's terms
   (`onpanic_recover_case`, xfails `onpanic_recover_case_payload` and `onpanic_recover_case_other`).
6. D11's write rule takes the owner walk's place (D11d, with D11e and D11f below), and the walk and the `@noheap`
   requirement retire, in one commit: a region that takes its state by value owns it, which the walk refuses, so
   the two halves cannot land apart without moving every converted fixture twice. The O3 container fixtures and
   the half-built constructor's take their state by value and recover to `Optional::None`, or hold it behind the callback's pointer; the
   region from D11's problem becomes an xfail; the five owner xfails and `onpanic_not_noheap` become fixtures that
   count `made == drops` after recovery (with `Atomic` counters: a destructor a region reaches writes no plain
   `static`); commit 4's std constructors get theirs; SPEC's *Recoverable regions* is rewritten. The independent
   review comes before this commit.
   **Shipped `0.9.1149`.** As built:
   - The gate's owner walk and the `@noheap` requirement are gone (and `_destructibleOwners` with them). The walk over the
     region's reach now looks for a write to a module `static` (`_staticWrites`), and `checkRegionInputs` judges the
     region's parameters and receiver where it is declared: a writable `ref`, a writable view (`View<T>`, or a user
     `type view` with a method that is not `const`), a method region that is neither `const fn` nor `give fn`, and an
     input `regionInputReason` finds a writable `Shared`/`Weak` in (fields, bases, variant payloads, and a generic
     instance's type arguments, since a container keeps its elements behind an `UnsafePtr`), a contract value whose
     contract does not require `Sendable`, or a `BindableFunctionPtr`.
   - The static-write record missed two shapes, which `0.9.1142` fixed first, as a defect of the `@foreignEntry` check
     that reads the same fact: a method that is not `const` called on a static (`box.bump()`, `box.inner.bump()`), and a
     `foreach (ref …)` over one, including a fixed array, which has no mint to record it.
   - Settled with the build (D11g, 2026-12-13), each read off a ruling already made:
     - **A `static` never holds an `Atomic`**: a module static holds values only, and `Atomic` is a resource. So D11a
       has no static to exempt; it applies where atomics live, as a `ref Atomic<T>` input, which passes the writable-`ref`
       rule, and so does a `ref` to a synchronized handle (`Locked`, `ReadWriteLocked`, `ConcurrentMap`, `Waker`), whose
       writes are made under a lock D6 never recovers from.
     - **A body that runs with recovery off is neither judged nor entered** by the static walk: a destructor a region
       reaches and a body C can enter carry a guard that turns recovery off for their extent, whatever path reaches them
       (O1), so a fault never stops one of their writes part-way (D10). A destructor that counts its drops in a plain
       `static` is fine inside a region; a constructor that counts its makes is not.
     - **An `UnsafePtr` static is the vouched way out**, as an `UnsafePtr` input is the way in: a write through one is
       `unsafe`, and the pointer is one word, never half-stored.
   - Fixtures. The fourteen region fixtures that took a `ref`, wrote their receiver in place or wrote a static now take
     their state by value (`onpanic_ctor_half_built`, recovering to `Optional::None`) or behind the callback's pointer
     (the O3 containers, the method regions, the drop traps), and `onpanic_order_user_panic` faults on a chosen pair of
     ids rather than a count, which a region may no longer keep in a static. Six xfails became fixtures that count
     `made == drops` or a rollback after recovery (`onpanic_destructible_local`, `_callee`, `onpanic_not_noheap` over an
     `Arena`, `onpanic_slot_destructible_local`, `view_closes_onpanic`, `foreach_closing_onpanic`); commit 4's probe is
     `onpanic_std_copies`; `onpanic_inputs` holds every accepted input; seven xfails hold the refusals (`onpanic_ref_param`,
     D11's own problem program, `_static_write`, `_method_writes_receiver`, `_writable_view`, `_shared_input`,
     `_contract_input`, `_bindable_input`).
   - Filed while building, since fixed (`0.9.1155`): an `UnsafePtr<T>` stood in for a `T` under `copy`, and a `ref` for a
     pointer.
   - The independent review (a fresh agent with the code and a compiler snapshot, trying to break it from safe code)
     found ten breaks, each fixed with its program as a fixture:
     1. A `scope` whose isolate child borrows the frame: the longjmp skipped the join and the child wrote a dead frame.
        SPEC already refused a `join` or a `scope`'s close in a region; the walk refused only a fiber switch, so a
        program with no fibers got through. `kama_isolate_join` is now refused in every program (`onpanic_scope_join`).
     2. An `out`-filled `slot`'s entry was set ahead of the filling call in a hoisted run, so a callee that faulted first
        had its never-built value dropped (`~Fd` closed descriptor 0). A call's fills are now set inside the call's own
        expression once it returns (`emitInvocation`, `noteCallFill`).
     3. The `@globalAllocator` pool ran with recovery on (a fault holding its spin lock was recovered, and the next
        allocation spun forever); its three entries are bodies C enters now (`trap/onpanic_pool_fault`). And
        `global::<T>()` was writable from a region unseen; it is a static to the walk (`onpanic_pool_write`).
     4. A `View<T>` inside an `Optional`, a field of a `type view`, or a view receiver passed the input rule; the walk
        now finds one at any depth (`onpanic_view_in_optional`).
     5. A static written through a `fn ref` that hands out its place went unrecorded (`resolvePlaceWrites`,
        `onpanic_static_ref_fn`).
     6. A `new`'s block leaked when a constructor argument or the constructor faulted (every lowering: a declaration, an
        expression, a contract box, `try new`): the block is an entry until the box adopts its object (`kama_frame_block`,
        `onpanic_new_box`), C++'s answer, keeping construction in place.
     7. An `InlineArray` literal's fresh elements, a `[v; N]` fill and a `copy` leaked what they had built: the literal holds
        each element in flight, and the fixed-array helpers keep a counting frame (`onpanic_frame_gaps`).
     8. A `give fn`'s fresh receiver was in no frame while the call's other arguments ran: it is held in flight, and a
        consumed receiver sequences the arguments as an owner argument does (`_inFlightLead`).
     9. An enum's or an adapter's method as the program's only region left the C with no recovery (`unitsUseOnPanic`).
     10. A method region returning its own type was refused as a constructor (`isCtor` now decides;
        `onpanic_enum_region`).
     What held, by the review's own list: the input rule through `Optional`, `Result`, `InlineArray`, maps, `ConstView`,
     generic instances, `Owned`, bases and non-`Sendable` contracts; static writes in callees, generics, across modules,
     through contracts, `fnptr`s and bindables; frames across values in flight, control flow, constructors, dispatch,
     nested regions, recursion, strings and containers; and a program with no region unchanged. A design residual it
     named, not a finding: a region that uses a `ref Atomic<int32>` as a spin lock leaves it held after a recovery, as
     Rust allows (D11a).
   - A second review, on the fixed build, found eleven more, each fixed with its program as a fixture:
     1. A lock group's guards took their entries as each was made, but hold nothing until `kama_lockgroup_end` takes every
        lock, and that call traps on a lock named twice: the recovered trap released locks never taken and drove the held
        counts below zero, after which a panic under a write lock was recovered, past D6. The entries are set after the
        group's end (`trap/onpanic_lock_group_twice`).
     2. `IteratorMut` views (`DynamicArrayIterMut`, `MapValueIterMut`, …) passed as inputs: a view is writable when it
        implements `IteratorMut` or hands out a writable place (`onpanic_iter_mut_input`).
     3. A class others may extend hid an extending class's writable `Shared` (`const ref Base`, a `const fn` on one, an
        `Owned<Base>`): such a class passes only when it declares `Sendable`, D11e's rule for a hidden type
        (`onpanic_extensible_input`).
     4. A static written through a method or a static method that hands out its place went unrecorded; only a free
        `fn ref` was followed (`placeCallee`, `onpanic_static_ref_method`).
     5. A derived `Deserializable` reader, a merge and a graph's walk are synthesized C, and held what they had read in C
        locals no frame recorded. In a program that declares a region each is written as `<fn>__fr(…, void** kama__fe)`
        with a drop function and a wrapper that links its frame (`emitSynthFrame`; the record readers, the enum readers,
        the class frame an extended hierarchy is read inside and its `Owned` and contract boxes, the merge walk and step, and a graph's root reader,
        shell reader, per-node pass 1 and writer). Each error path drops what it holds itself, so it clears the entries
        first. A merge's commit log is an entry whose drop rolls the log back. Swept by failing every allocation in turn
        (`onpanic_serde_oom`: 869 failure points over ten shapes; `onpanic_graph_oom`: 258 over a graph and a
        hand-written participant, read and written).
     6. An enum's copy held each payload it had copied in no frame: a counting frame and a drop (`__cp_drop`).
     7. A derived constructor's base took no entry: it counts from `this.base`'s install, and a fault later in the
        constructor runs `~Base` on it, as C++ destroys a constructed base when the derived constructor throws.
     8. A callee's own `out` parameter was in no frame from its fill to its return: it is a field entry (`adoptOutParams`).
     9. The runtime drew and then panicked: a channel's header was left to nobody when its ring could not be drawn or was
        too large to ask for, normalizing text kept its buffer and a poller's event list its first array. Each is handed
        back before the panic (`onpanic_runtime_oom`).
     10. `Shared.from(owned:)` released the object before drawing its new block, so no room left it to nobody, through
        the stdlib's `Shared<T>` and the compiler's box over a contract alike: the object is re-owned before the panic.
     11. Fix 2's wrapper made a call that returns a place and fills an `out` argument an rvalue, and the C did not compile:
        it stays a place (`onpanic_frame_gaps`).
     Not a region defect, filed and since fixed (`0.9.1154`): `borrow arr[0].lock().value()` over an
     `InlineArray<Locked<T>>`.
   - Found by the sweeps while building fix 5, each fixed:
     - **A complete `this` is dropped through its destructor.** A constructor's field entries became one entry for `this`
       whole once every field holds a value, dropped through `~T`: SPEC's rule for a constructor's abandoning `return`
       (*Fallible construction*), now the rule for a recovered panic too. C++ never runs the destructor of an object whose
       constructor threw, and Rust has no partly built value; kama already ran it for an abandoning `return`, and a
       collection that keeps elements behind a raw pointer is released only by its destructor. The consequence for std:
       a constructor keeps `this` valid once it is complete. `FixedArray`'s fills published their size and data before
       the elements existed, so a fault dropped elements twice; they take the block out of `this` (`unpublish`), fill it,
       and put it back.
     - A box a recovery may drop is built with its drop beside it (`kama_box_value_d`, `kama_box_shared_d`): no room drops
       the value before the panic, only when the panic will be recovered, so no destructor runs before an abort.
     - A graph's table took a shell before growing its index, so a panic there left the shell in the table and in the
       reader's hand, and it was freed twice; the table's arrays leaked the first when the second could not be drawn,
       and the index's growth installed its new arrays before checking them. Each allocation now comes before the table
       changes. A node read behind an `Optional`, an `Owned` or a contract box was built where nothing dropped it, and a
       node behind an `Owned` was read into a block never checked for null: each is read in place, its block the
       handle's before it is read, and an extended class's vptr is stamped before its declared values are filled, so a
       half-read one is dropped through its own class.
   - A third review, on that build, found five more, each fixed with its program as a fixture:
     1. A write through a `borrow` of a static's element or field (an assignment, a mutating method, a `ref` argument, a
        nested window) was taken for a local's: a name bound to a place writes what it names (`recordStaticWrite` follows
        the binding to its host; `onpanic_static_borrow_alias`).
     2. A constructor's own write to a static passed. A constructor that builds in place is `__into`, and its facts were
        filed under the value-form wrapper, which no caller that builds in place reaches; the same filing hid its calls
        through a `fnptr` from the walk (`_factBody`; `onpanic_static_ctor_write`).
     3. `try new` into a contract box left its block to nobody when the constructor faulted, from the global allocator,
        a `copy` or an arena, whose `reset` then refused: it holds the block as the concrete form does (`onpanic_new_box`).
     4. A constructor's prologue set its field entries after the whole fill, so a fault in a later field's `default` or
        initializer left the earlier ones to nobody: each is set as its fill lands (`FillHook`; `onpanic_ctor_fill`).
     5. A derived reader's `@field(default)` values likewise, before the reader's entry: each takes an entry of its own
        until the reader's entry takes them all (`onpanic_ctor_fill`).
     Found by its probes and then by a sweep with an exact oracle, each fixed: a reader's frame dropped the field whose
     read faulted, which held nothing yet (its prologue zeroes it, and a read stores only once it succeeds), and an enum
     reader dropped a payload the same way, so a user destructor ran over a value nobody built (a `close` on descriptor
     0); and a value read for an `Owned` field leaked when its box could not be drawn. `onpanic_serde_built` gives every
     `D` it builds a nonzero tag and counts each destructor run over one without, over a record of every field shape
     (a declared value, `Optional`, `Owned`, an enum payload, an extended class by value and boxed, a contract box),
     read and merged, over JSON and the numbered binary format, failing each allocation and each construction in turn.
     What held, by its list: containers under every failed allocation, language owners, exit paths, partial moves,
     owners in conditions, copies, binary and graph serde, owning iterators, destructors that panic, locks, and the
     static-write gate over every other route it tried. Filed, not region defects (each is wrong with no region):
     KR-525, KR-526, and a raw element bound to a contract (fixed `0.9.1153`).
   - The gate on that build found one more, and two defects of 0.9.1138's own: the call graph, which is read off the
     emitted C, took a body's reference to its frame's drop for a call, in every body of a region program, so once a
     constructor's frame held its complete `this`, a window calling `Fiber`'s constructor outside any region was refused
     as reaching its join, and a path through it printed the drop's internal name. The drop is now the body's call only
     where a region reaches the body, and there it is folded into the body's own calls (`onpanic_park_unreached_ctor`).
     `./dev test frames` ran every guard with a frame in every body, which no bare-metal build, line table or pruning
     count can pass: it runs the fixtures, and the native leg the guards. `check-onpanic-disarm`'s region took a `ref`.

**D11 (briefed and ruled 2026-12-12, user: B, with D11a–D11d as briefed, and D11e–D11f the same day): a recovery leaves nothing half-written that outlives its boundary.** It
was opened by the maintainer's goal behind the D5/D6 ruling, "I definitely want to prevent corrupt and incorrect data".

*The problem.* D6 closes the route through a lock, but a region needs no lock to tear data. A region that writes half
of a value its caller owns, then faults, leaves it half-written:

```kama
static int32 total = 0;
@noheap @onPanic
fn void step(ref Pair p, int32 z) { p.a = p.a + 1; total = total + 1; int32 x = 10 / z; p.b = p.b + 1; total = total - 1; }
```

After recovery the caller holds `a=1 b=0` and `total` is one too many (exit 101 where a whole update reads 110,
`0.9.1126`). SPEC accepts this today: O3 says a std container a region was updating "may leave the container logically
wrong (a key not put, or put but not found)". The isolate boundary already meets the goal by construction, since an
isolate's heap and statics are discarded with it and what it shares stays whole (a message, an atomic's value, a lock
under D6). A region does not: the code after it runs on whatever the region wrote outside its own frames.

*What others do* (read 2026-12-12):

| | state a recovered failure may have left half-written | source |
|---|---|---|
| Rust | allowed and flagged: "It is possible, however, for **logical** invariants to be broken"; `&mut T` is not `UnwindSafe`, "any mutable state which can be shared across `catch_unwind` is not unwind safe by default"; yet the trait is "a “speed bump”" and "mostly an advisory", `AssertUnwindSafe` opts out, and `catch_unwind` "is **not** recommended … for a general try/catch mechanism" | [UnwindSafe](https://doc.rust-lang.org/std/panic/trait.UnwindSafe.html), [AssertUnwindSafe](https://doc.rust-lang.org/std/panic/struct.AssertUnwindSafe.html), [catch_unwind](https://doc.rust-lang.org/std/panic/fn.catch_unwind.html) |
| C++ | each function promises a level: strong, "the state of the program is rolled back to the state just before the function call"; basic, "all objects' invariants are intact"; or none, "invariant-destroying errors may have occurred" | [exceptions](https://en.cppreference.com/w/cpp/language/exceptions) |
| .NET 5+ | a corrupted-state failure is not caught at all: "Recovery from corrupted process state exceptions is not supported" | [HandleProcessCorruptedStateExceptions](https://learn.microsoft.com/en-us/dotnet/api/system.runtime.exceptionservices.handleprocesscorruptedstateexceptionsattribute) |
| Erlang | the failed process owned everything it could write, and it is discarded: "Erlang/OTP will reclaim all memory at once" | [Cowboy flow](https://github.com/ninenines/cowboy/blob/master/doc/src/guide/flow_diagram.asciidoc) |
| Go `net/http` | assumed away: "assumes that the effect of the panic was isolated to the active request" | [Handler](https://pkg.go.dev/net/http#Handler) |

*kama's own precedents of the same shape:*
- O2 refuses an `out` parameter on a region because "the caller would read a hole as a value". A half-written `ref`
  is the same hole, half-filled.
- D4 makes the boundary the one that owns the state.
- D6 sends a shared lock's value to the process boundary.
- SPEC already advises "Keep the region's state behind the pointer the callback receives".

*The options:*
- **A. Keep today's rule.** A region may leave what it wrote half-done (O3), and the docs say so. The goal is not met.
- **B (ruled). A region writes only what it owns.**
  - Writable state enters a region's root by ownership (a value moved or copied in, its result handed back) or through
    an `UnsafePtr`, where `unsafe` is the program vouching for it, as `AssertUnwindSafe` does in Rust.
  - Refused at compile time:
    - a writable `ref` parameter, as `out` already is;
    - a writable view;
    - a method whose receiver it may write;
    - a `Shared` or `Weak` handle;
    - a write to a non-atomic module static anywhere the region reaches.
  - On a recovery the chain drops whatever the region owned, half-written or not. That is C++'s strong guarantee, won by
    ownership rather than by rollback.
- **C. Only an isolate recovers; the function-level region goes.** A fault on a thread the OS owns, such as an audio
  callback, then ends the process. This removes the one in-process use the projects built on kama have.
- **D. Roll back by copying in and out.** It covers only copyable values and no statics. Rejected: not general.

*Under B,* the region from the problem is refused, and its stateful form is written:

```kama
@noheap @onPanic(recover: Optional::None)
fn Optional<Pair> step(Pair p, int32 z) { p.a = p.a + 1; int32 x = 10 / z; p.b = p.b + 1; return Optional::Some(value: p); }
Optional<Pair> next = step(p: give p, z: z);   // recovered: None, and the half-written pair dropped with the region
```

`recover: Optional::None` is refused today (probed: "`recover:` takes a literal"), so B needs D11c.

*Measured* (a throwaway count over the emitted C of every fixture with a region, its call graph walked from each
landing pad; `.scratch/kr502-probes/d11/`). Of 28 region roots, B refuses about 20:
- 16 take a writable `ref` or `out`, mostly the O3 container fixtures and the half-built constructor's `Pair`;
- 3 are methods;
- 7 reach a write to a module static, overlapping the first two.

Outside this repo, the projects built on kama have five region roots, all audio callbacks:
- three reach their state through the callback's `UnsafePtr` and are untouched;
- two are `renderInto` methods on the synth and are refused; their fix is to make the callback's pointer the root.

One of those projects already stops calling its synth after a recovered fault, in its C side, so it treats the state as
dead in practice.

*Sub-decisions:*
- **D11a.** An `Atomic` static stays writable. Its value is whole, as Rust makes atomics unwind safe. An invariant spread
  over several atomics or several messages is the program's protocol, as with a peer that dies.
- **D11b.** O3 stays: a std container reached through a pointer still drops whole and reports only what is there. Its
  fixtures move their containers behind the pointer.
- **D11c.** `recover:` also takes a payload-less enum case, typed by the region's return type (`Optional::None`). It is
  a constant, like the literals it takes now.
- **D11d.** It is built in step 1: the gate's owner walk retires, and this write rule takes its place on the same call
  graph.

*Settled with the build* (probed and ruled 2026-12-12, user, both as recommended):
- **D11e. What a region's inputs may carry: a structural check, and `Sendable`'s rule where a type hides its contents.**
  - *The problem.* A `Shared` handle copies without copying its object, so a value that comes in whole can still
    point at the caller's object. On a scratch build with the owner walk and `@noheap` off (what step 1's last commit
    makes real), `step(const ref Holder h, int32 z) { Shared<Core> mine = h.core(); mine.bump(z: z); }`, where
    `bump` writes `a`, faults, then would write `b`, leaves its caller reading `a=1 b=0` (exit 10); a `Holder` taken
    by value does the same. Probed, the routes that do not exist: a `static` cannot hold a `Shared`
    (`module_static_resource`), and a `const ref` cannot write through one it holds without copying it (constness
    passes through the handle: "cannot call non-const method … through `deref()`").
  - *What others do* (read 2026-12-12, [UnwindSafe](https://doc.rust-lang.org/std/panic/trait.UnwindSafe.html)):
    Rust's check is the closure's inputs, "structurally composed (e.g., a struct is unwind safe if all of its
    components are unwind safe)"; `impl UnwindSafe for Rc<T, A> where T: RefUnwindSafe`; `UnsafeCell`, "the root of
    all interior mutability", is `!RefUnwindSafe`; `impl !UnwindSafe for &mut T`. An erased `dyn Trait` says
    `+ UnwindSafe` where it is erased. No other language checks a recovery boundary at all.
  - *kama's own precedent:* `Sendable`, a structural check at the isolate seam, where "two shapes are never Sendable,
    because their types hide what they hold": a `BindableFunctionPtr`, and a boxed contract unless the contract
    requires `Sendable` of every implementor. `immutable` is deep and verified.
  - *Ruled:* a region's inputs (its parameters and its receiver) may not carry a writable `Shared` or `Weak` in any
    field, element or payload, at any depth, by value or by `const ref`. `Shared<immutable T>` passes, as does a
    `Shared` the region makes itself, which nothing outside holds. A contract value or box passes only when its
    contract requires `Sendable` of every implementor, and a `BindableFunctionPtr` input is refused: every verdict
    is local to the region, unlike a scan of every implementor in the program, which a type added in another
    package could overturn. An `UnsafePtr` stays the vouched way in. Requiring `Sendable` of every input was weighed
    and not taken: it refuses safe inputs too (an arena-backed container, a thread-affine C handle), the reason
    Rust keeps `UnwindSafe` apart from `Send`.
- **D11f. A method region: the receiver's own spelling decides, with no new one.** A `const fn` region reads its
  receiver, which is checked as a `const ref` input under D11e; a `give fn` region owns it, checked as a by-value
  input; a plain `fn` writes it in place and is refused, the message naming the fix (root the region at the
  callback's pointer, or take the state by value and hand it back). This is Rust's line (`&mut self` is not unwind
  safe, `&self` is when `Self` is). Refusing every method region was weighed: it makes a read-only renderer a free
  function over a `const ref` for no safety gain.

*GOALS audit for B:*
- #3a: no torn state is reachable from safe code after a recovery.
- #4: state crosses a region one way, by ownership, or by a raw pointer in `unsafe`.
- #5: the vouching is explicit and greppable.
- It matches O2, D4, D6 and SPEC's own advice. It makes Rust's advisory into a rule, as kama already makes a discarded
  `Result` an error.

**Next:** step 1, the frame design below, with D11's write rule taking the owner walk's place in the gate (D11d).

<a id="s2"></a>

## 2. Deferred language bits (tracked)

Policy: **no known limitation stays untracked** — each is scheduled or a declared non-goal. The
language-completeness residual is **closed**; what remains here is genuinely later-track or opt-in.

### Verdicts on reported gaps (2026-10-08)

- **A scoped `unsafe { }` block is a NON-GOAL.** It existed and was removed: one block disabled definite
  assignment for its whole function, and `unsafe` became a property of the function so that the inventory is
  greppable at declarations (GOALS §3a). The need is a safe type whose methods all reach one raw field. The answer:
  put the C-touching code in private `unsafe fn` helpers and make the public methods safe callers of them. Calling
  an `unsafe fn` from safe code is unrestricted.
- **Per-function optimization (`@optimize`) is a NON-GOAL.** C has no portable spelling: `optimize` is GCC-only, and
  clang can only lower a function's level (`optnone`, `minsize`), never raise it. `debug.optimize` (docs/targets.md,
  `0.9.564`) and `release.speed`/`release.size` (`0.9.965`) give the package granularity instead; the latter marks a
  size-level package's functions `minsize` inside a release build's one translation unit, the compiler's doing, not a
  surface.
- **A package setting its own optimization level, a ceiling or a floor, is a NON-GOAL** (ruled 2026-11-15 with the
  release level, docs/targets.md *release*). The ask was a ceiling keeping a package's vendored constant-time C at
  `-O2` or `-Os`. A level buys no
  constant-time property: BoringSSL keeps its code constant-time with value barriers and warns that an unoptimized
  build may not be; libsodium builds at `-O3`, its wasm too; and a 2024 study (*Breaking Bad*, Schneider et al.)
  found violations at every level, `-O0` included. Cargo refused a ceiling outright (RFC 3924), and its floor is a
  hint any root setting overrides. The answer is barriers in the C, and the root's `release.speed` and
  `release.size` (docs/targets.md, `0.9.965`) for a package's level, which a package's README can name.
- **A workspace member's path dependency on a directory the workspace does not list is refused, BY DESIGN.** A
  member is extractable only when what it path-depends on is declared beside it (docs/packages.md), and the remedy
  is one line in `kama_workspace.json`. A consumer does not restate a dependency's own path dependencies. Measured
  on `0.9.542`: a member depending on `audio`, which path-depends on `voice` (C sources included), builds without
  naming `voice`. A consumer that imports `voice` itself must declare it.

<a id="s2-shared-self"></a>

### A method cannot reach the `Shared` that holds its object (KR-395)

**Briefed 2026-12-13 on `0.9.1152`. All eight decisions were ruled as recommended the same day (user).** What a
`shared const fn` may do with its handle follows SPEC's copy rule, *A copy out of a `const` place stays read-only*,
shipped in `0.9.1156` (decision 3).

#### The problem

- **A method cannot name the handle that holds its object.** Inside a method `this` is the object, never the `Shared`
  holding it, and nothing reaches the holder.
- **Where it was met.** A scene graph holds its nodes through `Shared`, with a `Weak` link from each child to its
  parent. Three.js spells adding a child `scene.add(cube)`, a method of the parent, and that method must give the child
  a `Weak` to the parent. `public fn void add(Shared<Node> child) { Weak<Node> me = this.downgrade(); … }` is refused:
  "`Node` has no method `downgrade`". Filed 2026-11-15 from a downstream report; reproduced on `0.9.959` and again on
  `0.9.1152`.
- **The workaround** gives each node a small `Shared` part, made in its constructor, holding its children and world
  matrix, and a child's parent link is a `Weak` to that part. It costs an allocation and an indirection per node.
- **What the workaround cannot do:** `parent()` cannot hand back the parent node itself, since the part does not know
  which `Shared` holds its owner.

#### What others do

C++ and Rust were run on this box (x86-64 Linux, 2026-12-13). Swift was not.
- **C++**, `std::enable_shared_from_this<T>`, opt-in by deriving from it: a hidden `weak_ptr` in the object, which
  `make_shared` fills in. Measured with clang 18, `-std=c++17`: a `Node { int id; }` deriving from it is 24 bytes,
  not 4. Off a `shared_ptr`, `weak_from_this()` is empty and `shared_from_this()` throws `bad_weak_ptr`.
- **Rust** has two answers, and both solve `add`. Measured on 1.97.1.
  - **A stored `Weak` to itself, set by `Rc::new_cyclic`** (stable since 1.60). `Rc::new_cyclic(|me| Node { me:
    me.clone(), … })` hands the value a `Weak` to its own box while it is built, and the value keeps it in a field.
    An ordinary `&self` method then copies that field: `fn add(&self, child) { *child.up.borrow_mut() =
    self.me.clone(); … }`. It costs one `Weak` per object (8 bytes in Rust: a node went from 56 to 64). While the
    value is being built `me.upgrade()` answers `None`, and a method wanting an `Rc` to itself gets an `Option`.
  - **A method whose receiver is the handle** (stable since 1.33): `fn add(self: &Rc<Self>, child: Rc<Node>)`. It
    borrows the caller's `Rc` (the strong count stays 1 across the call), `Rc::downgrade(self)` makes the child's
    parent link, and calling it on a plain `Node` is refused (E0599). Rust's own library uses it:
    `std::task::Wake` declares `fn wake(self: Arc<Self>)` and `fn wake_by_ref(self: &Arc<Self>)`.
  - **Why Rust has both.** An `Rc`'s value cannot be changed after it is built without a `RefCell`, so before
    `new_cyclic` a self link was a `RefCell<Weak<Self>>` set in a second step and checked on every use.
- **C++23's explicit `this` parameter does not do it.** `void add(this std::shared_ptr<Node> self)` called as
  `p->add()` is refused by clang 18: "no viable conversion from `Node` to `std::shared_ptr<Node>`".
- **Swift**: a class value is its reference, so `self` is the handle, and a back link is `weak var parent`.
- **Java, C#, Go**: garbage-collected, so `this` is the reference.

#### Measured on `0.9.1152`

- **Where the counts are.** A `Shared`'s counts head its object's own block, immediately before the object, whatever
  `T`'s alignment and whatever the allocator: `kama_ctrl_of(obj)` is `obj - sizeof(Ctrl)`.
  - A box over a contract is laid out the same way (read in the emitted C: `kama_ctrl = kama_ctrl_of(kama_obj)`).
  - So is a derived object held as its base, since the base sits at offset 0: a `Shared<Mesh>` copied into a
    `Shared<Obj>` answered the same through both.
- **The counts are set late.** `new T.make()` into a `Shared` draws the block, runs the constructor in place, and only
  then does `adopt` set the counts. Inside a constructor they are not set yet.
- **What a method receives.** A method called through a handle gets the object's address and nothing else
  (`Node__add(Node* self, …)`), and the handle stays with the caller. So when `this` came through a `Shared`, its
  counts are one fixed step back, but nothing tells the method whether it did.
- **The allocator is not in the block.** Each handle carries its allocator's value (`A alloc`), and the block does not.
  - For `GlobalAllocator` the value carries nothing.
  - For a `BumpAllocator` it is the arena's handle, which no object address leads back to.
  - A `Shared` or `Weak` over an allocator other than the global one appears in 19 files, all of them `tests/`
    fixtures of the arena feature itself.
- **kama has no borrowed handle, on purpose.** A `ref Shared<T>` parameter is refused ("borrow the object with
  `ref Node`, or transfer ownership by value"). A handle's place can move while its object stays put, as an element
  of a growing array does, so the object's address is the stable one.
- **A method cannot free its own object.** A child's method upgraded its parent link and had the parent remove the
  child's only handle, then read its own field. It trapped before the removal: "a `Shared` value is accessed while a
  mutation of it is in progress … the mutation may free what the access points into". SPEC's run-time access rule
  (*Two handles to one value cannot pull its storage out from under each other*) already keeps a receiver's object in
  place for the length of a call.
- **A `const` handle today.**
  - Through a `const Shared<Node>` only `const fn` methods of `Node` may be called.
  - `downgrade()` is refused on a `const Shared`, and `tryUpgrade()` on a `const Weak`: neither is a `const fn`.
  - A bare copy of a `const` handle is accepted, and the copy is an ordinary handle. A `const fn` that copies its
    `Shared` field into a local and calls a mutating method through the copy builds and runs.
- **`shared` is already a name in std.** The tar reader uses it for a field and two parameters.
- **kama has contextual words already.** `fiber` and `job` are words only directly after `spawn`, decided in the lexer.

#### The solution: a `shared fn`

**A `shared fn` is a method whose receiver is the `Shared` holding its object.** It is Rust's `self: &Rc<Self>` in
kama's `const fn` / `give fn` family.

```kama fragment
type resource Node {
    DynamicArray<Shared<Node>> kids;
    Optional<Weak<Node>> up;
    public ctor make() { this.kids = DynamicArray.empty(); this.up = Optional::None; }
    public shared fn void add(Shared<Node> child) {
        child.up = Optional::Some(value: this.downgrade());    // `this` is the parent's `Shared`
        this.kids.add(item: give child);
    }
}
Shared<Node> scene = new Node.make();
scene.add(child: new Node.make());
```

How it works:
- **The call site is the proof.** Only a call on a `Shared` reaches a `shared fn`, so inside it the handle exists. The
  compiler checks that where the call is written. Nothing is checked when the program runs.
- **The method still receives the object's address**, as every method does, and never the address of the caller's
  handle, which can move. Inside, `this` used as a handle is rebuilt from the layout: `{self, kama_ctrl_of(self),
  allocator}`. It is borrowed and never dropped.
- **The allocator comes with the call when it carries a value.** Over `GlobalAllocator` the C is the ordinary method's,
  argument for argument. Over a stateful allocator, its value is one more argument.
- **The object stays in place for the call** by the access rule measured above, exactly as it does for an ordinary
  method.

**Pros:**
- **Nothing is added to the object.** No hidden field and no extra count.
- **Nothing is added to the call** over the global allocator, and one small argument over a stateful one.
- **No `None` and no throw.** A missing handle is a compile error at the call, not a failure when the program runs.
- **It covers every case:** every allocator, and static, virtual and contract dispatch alike.
- **It is local and explicit.** The marker sits on the declaration, as `const fn` and `give fn` do, and
  `grep -rn 'shared fn'` lists every such method.
- **The type stays an ordinary type.** It can still be a local, a field, an element or an `Owned`. Only its marked
  methods ask for a handle.
- **No new safety rule.** The rules that protect every method's receiver protect this one.

**Cons:**
- **The marker spreads up the call chain.** A method that calls a `shared fn` on `this` must be one itself, since an
  ordinary method's `this` is the object alone. Rust pays the same. It spreads only along methods that need the handle.
- **A borrowed object cannot call one.** Code holding a `ref Node` has no handle, so it must be handed the `Shared`
  instead.
- **Not in a constructor or a destructor.** No handle exists there, so a node is wired in a second step: `new`, then a
  `shared fn`, usually inside one factory function.
- **One more word in the language**, and a third receiver marker to learn.
- **It leans on the one-block layout** (the counts immediately before the object). SPEC states that layout, and
  `adopt` already depends on it.

#### The alternatives

- **C++'s hidden `Weak`** (an opt-in contract; `new` fills the field; `this.weakSelf()` answers an `Optional`).
  - Pro: any method can call it, so no marker spreads.
  - Con: every object grows. C++ adds 20 bytes to a 4-byte node, and a kama `Weak` is three words.
  - Con: a missing handle is found when the program runs, as a `None` every caller must handle.
  - Con: the field is hidden, and `new` must fill it behind the constructor's back.
- **Rust's cyclic constructor, with a stored `Weak`** (the value is handed a `Weak` to itself while it is built, and
  keeps it in a field of its own).
  - Pro: it solves `add`: any ordinary method copies the stored `Weak`, so no marker spreads.
  - Pro: it works where no handle can be passed along, such as a method called through a borrow by code the type's
    author does not control.
  - Pro: the field is written by the author, in plain sight.
  - Con: every object carries a `Weak`. A kama `Weak` is 24 bytes today.
  - Con: a method that wants a `Shared` to itself gets an `Optional` from `tryUpgrade()`.
  - Con: it is a second way to build an object. The counts must be set before the constructor runs, with a state
    in which `tryUpgrade()` answers `None`, and every form of `new` has to carry it (`try new`, an allocator, a box
    over a contract).
  - Con: a type built that way can only ever be built into a `Shared`.
- **A type that only ever lives in a `Shared`**, as a Swift class does (every method's `this` is then the handle).
  - Pro: no marker spreads, and no `None`.
  - Con: the type can never be a local, a field, an element or an `Owned`.
  - Con: that is a new rule at every position a type can appear, generic arguments included, for what one method
    marker does.

#### Decisions, ruled as recommended 2026-12-13

1. **The shape: a `shared fn`**, over the three alternatives above.
2. **The spelling.**
   - `shared fn`, and `shared const fn` for a method that changes nothing through `this`.
   - The word sits in the slot directly before `fn` where `const` and `give` go, after the other modifiers:
     `public shared fn`, `protected virtual shared fn`.
   - It is a contextual word, by the lexer rule that makes `fiber` a word only after `spawn`. The tar reader's
     `shared` field and parameters keep their names.
3. **What `this` is inside: the caller's handle, typed `Shared<This>`.**
   - Members reach the object as in any method (`this.kids`), with the handle's own members first
     (`this.downgrade()`).
   - `copy this` retains, and `give this` is refused as it is in every method (SPEC, *`this` is a named value*).
   - It is never dropped, and it cannot be reassigned.
   - The counts are the type's own kind: atomic for an `immutable` type, plain otherwise.
   - **In a `shared const fn`** the object is read-only through `this`, and `this` is a `const` handle under SPEC's
     copy rule:
     - `copy this` goes only into a `const` local or a `const` parameter;
     - `this.downgrade()` is refused, as it is on any `const Shared` today;
     - std's `downgrade()` and `tryUpgrade()` stay as they are.
   - **When KR-532 lands,** `copy this` there is a read-only handle that can be returned and kept, and `downgrade()`
     gives its weak form.
4. **Where it may be called.**
   - **On any place holding a `Shared<T>`:** a local, a parameter, a field, an element, or a fresh `new`. The call
     changes no count.
   - **Through a `Shared<Derived>`, to a base's `shared fn`.** The upcast is free.
   - **On `this` in another `shared fn`.**
   - **Refused, naming the reason, everywhere else:**
     - on a `ref T`;
     - on a `T` that is a local, a field or an element;
     - on an `Owned<T>`;
     - on `this` in an ordinary method, a constructor or a destructor;
     - on a `Weak`, which takes `tryUpgrade()` first.
5. **Every allocator, spelled on the marker.**
   - `this` is `Shared<This, A>`, and `A` is `GlobalAllocator` unless the marker names another:
     `public shared(allocator: BumpAllocator) fn …`.
   - `A` may be a type parameter in scope, so a `Node<A>` writes `shared(allocator: A) fn`.
   - The receiver must be a `Shared` over that allocator. Any other is refused, naming both.
   - It follows the rule a box already has: the allocator is spelled on the type, never inferred (SPEC,
     *Allocator-aware `new`*).
   - Not recommended: the global allocator only (an arena-held graph would have no method form), or a method
     silently generic over its allocator (the body's types would hang on something no declaration names).
6. **Where it may be declared.**
   - **On a method of any type a `Shared` can hold.** A `view` is stack-only, so not on one.
   - **In a hierarchy too:** `virtual`, `abstract` and `override` all apply, and an override matches the marker
     exactly, allocator included.
   - **Refused:**
     - on a `static fn`, which has no receiver;
     - as `give shared fn`, since nothing takes an object out of its `Shared`.
7. **Contracts.**
   - A contract member may be a `shared fn`, and a conformance matches the marker exactly, as it does for `give fn`.
   - It is called through a `Shared<Contract>`, never through a contract value: that is a borrow, with no handle
     behind it.
8. **The stored `Weak`, and the constructor that fills it.**
   - **C++'s hidden field: a non-goal.** Decision 1 answers it, at no cost to the object.
   - **Rust's cyclic constructor: a non-goal.**
     - A type that needs a `Weak` to itself where no handle reaches it keeps one in an `Optional<Weak<This>>`
       field, set once by a `shared fn` that its factory calls after `new`.
     - What the cyclic constructor would add is that field without the `Optional`.
     - Rust needed it more than kama does. There the two-step form is a `RefCell` checked on every use. Here a
       `Shared`'s object can be written through its handle, so the second step is one plain assignment.
     - The price is a second way to build an object, carried by every form of `new`.

**The build,** in three steps, each with its fixtures and one `tests/xfail/` per refusal:
1. **Shipped in `0.9.1174`** (SPEC, *Methods that receive their `Shared`*): the marker, the call rule, `this` as a
   handle, and the C, for concrete types, generic types and hierarchies over the global allocator, `shared const fn`
   included. What the build settled beyond the decisions:
   - **`this` is a hidden local**, `Shared<This>`, declared first in the body and built from the object's address. So
     every rule a `Shared` local has is the rule `this` has, with no new path through the checker; `this.name`
     reaches the object unless the handle has a method of that name.
   - **A `Shared` over another allocator is refused now**, naming both: the handle is rebuilt over `GlobalAllocator`,
     and a copy of it would free through the wrong one. Step 2 lets the marker name another.
   - **A bindable over a `Shared` binds one**, since it keeps the handle for as long as it can be called; over an
     `Owned`, and as a plain `fnptr` (`Node::add`), it is refused.
   - **A call the compiler writes by name** (a synthesized body, a loop's `next()`) passes no call rule, so the
     build reads the C it produced, and a use of a `shared fn`'s C name the rule did not mark is refused. It is a
     backstop: every such call found goes through a contract (`Iterator`, `Formattable`), whose conformance refuses
     the marker first, and it stays quiet in a build already refused.
2. The allocator on the marker. **Where it lands** (read on `0.9.1174`):
   - **The word and the marker.** `shared` before `(allocator:` is the marker too (`sharedMarker` in the lexer reads
     `fn` and `const fn` today). `method_marker_opt` gains `SHARED LPAREN … COLON type RPAREN` and its `const` form; a
     label other than `allocator` is refused. The node keeps the type, and `finishMethod` (kama.y) writes it as the
     hidden local's second argument: `Shared<This, A>`.
   - **The receiver rule.** `sharedReceiverOk` already refuses a `Shared` over any allocator but the global one, naming
     both. It compares against the marker's `A` instead, rendered in the callee owner's instance (`cTypeInInstance`), so
     a `Node<A>`'s `shared(allocator: A) fn` takes each instance's own. `this` calling a `shared fn` from another one
     compares the two markers' allocators.
   - **The value.** `GlobalAllocator` carries nothing, and the C stays an ordinary method's. Any other `A` is one more
     parameter, last, as `@trackCaller`'s location is (`paramListC`'s hidden parameters), and `ThisHandleNode` fills
     `.k_alloc` from it. The caller reads it from the handle: the deref fallback in `emitDispatch` knows the handle's
     address (`(Shared<…>*)recvPtr`) and hands it to the dispatch beside `_derefFrom`; from `this`, the current method's
     own parameter is passed on.
   - **The receiver is evaluated once.** The handle's address and the object's are both read from `recvPtr`. A name,
     a field or a hoisted temporary (a call's result is one, `kama_recvN`) may be read twice; an element is an
     `__at(…)` call, so its address goes into a temporary first, in `_hoisted` where `emitReorderedCall` hoists its
     lead, and in its `unhoisted` sequence elsewhere, so it runs where it ran before.
   - **The slot.** A `virtual` `shared(allocator: A) fn`'s vtable slot type takes the parameter too, and an override
     matches the allocator exactly (`checkOverrideSignatures`, beside the marker). `@trackCaller` refuses `virtual`
     because a slot carries no location; this one is part of the signature, so the slot carries it.
   - **A bindable** calls its function as `fn(obj, args…)` and has no place for the value, so binding a `shared fn`
     over another allocator is refused, naming it, until a thunk is worth building.
   - **Fixtures:** an arena-held graph (`Shared<Node, BumpAllocator>` and `add`), a generic `Node<A>` over both, a
     virtual one; refusals for a mismatched allocator, a wrong label, `this` across two allocators, an override that
     differs, and a bind.
3. Contract members.

**Where step 1 lands** (read on `0.9.1152`):
- **The word.** `contextualWord` in the lexer decides `fiber` and `job` after `spawn`. `shared` is decided there,
  directly before `fn`, `const fn` or `(allocator:`.
- **The marker.** `method_marker_opt` in the grammar holds `const` and `give`, and each method rule sets `isConst` and
  `isConsuming` from it. A third flag sits beside those on `ClassMethodDeclarationNode`.
- **The checks.** `isConsuming` is read at 22 sites in the emitter, and they are the map of where a receiver marker
  matters: the call, the conformance, the override, the hierarchy, the query answer.
- **The refusals' wording.** The `const` receiver's five messages ("cannot call non-const method … on a const
  receiver") are the model for "`add` is a `shared fn`: call it on a `Shared<Node>`".

SPEC gains a section beside *Consuming methods*, and the row leaves both roadmap files.


<a id="s2-const-field-shallow"></a>

### A `const` field is write-once, where SPEC says `const` is deep (KR-541)

**Found 2026-12-14 on `0.9.1175`,** asking whether a `const` field could keep a handle read through a `const` place
(KR-532).

- **What SPEC says.** *Immutability — `const`* opens: "`const` is runtime immutability, and it is deep: neither the
  binding nor anything reached through it may be mutated. It appears in exactly seven positions", and the second is
  "`const T f;` in a type body: a field, write-once, assignable only in a constructor".
- **What happens.** With `const int32 n; const Text own; const Shared<Text> shared; const Owned<Text> owned;` in a
  `type resource Holder`, and a method `touch()` that is not `const`:

  | in `touch()` | answer |
  |---|---|
  | `this.n = 2;` | refused: *"cannot assign to a `const` field outside the constructor"* |
  | reassigning `this.shared` | refused, the same |
  | `this.own.clear();` (a method that is not `const`) | accepted |
  | `this.shared.clear();` | accepted |
  | `this.owned.clear();` | accepted |
  | `Shared<Text> o = copy this.shared; o.clear();` | accepted |

  The same three on a `const` local are refused: *"cannot call non-const method `clear` on a const receiver"*, *"…
  through `deref()` — a read-only place"*, and the copy rule's message.
- **Why it matters now.** A deep `const` field would be a read-only handle that is kept, in the one position a field
  covers, and the copy rule would take it as a destination beside the `const` local and parameter. Today that copy is
  refused (*"cannot copy `text` into `this.text`"*), while the field it is refused for is itself writable through.
- **To decide.** Either the field form is deep, as the section's first sentence says of all seven, and these four are
  refused with an xfail each; or SPEC says the field form is write-once only.
- **Counted 2026-12-15** (the `const` audit, below). No program calls a method that is not `const` through a `const`
  field: std, `examples/`, `bench/` and twelve packages write no `const` field at all, and `tests/` writes one,
  `const int32 id;` in `tests/const_field.kama`. The audit's matrix found 29 of 35 writes through the field form
  accepted. Making it deep breaks nothing that exists, and the audit recommends it (its decision 2).

<a id="s2-const-call-result"></a>

### A call made directly on what a `const fn` handed back writes through a `const` place (KR-542)

**Found 2026-12-15 on `0.9.1175` by the `const` audit** (below).

- **What SPEC says.** *Immutability — `const`*: "What a `const fn` hands back is as `const` as its receiver. Called on a
  `const` place, its result is judged as a copy out of that place."
- **What happens.** With `public const fn Shared<Leaf> handle() { return this.leaf; }` on a `type resource Holder`, and
  `h` a `const Holder`:

  | on `h` | answer |
  |---|---|
  | `Shared<Leaf> o = h.handle();` | refused, the copy rule |
  | `takes(s: h.handle());` | refused, the copy rule |
  | `h.handle().bump();` | accepted. Run: `h` reads 1 where it read 0 |
  | `b.get().bump();`, `b` a `const ref Box<Shared<Leaf>>` and `get()` a generic `const fn T` | accepted |
  | `h.handles()[0].bump();`, a `const fn` returning a copy of its list | accepted |
  | `match (h.up().tryUpgrade()) { case Some(value: u): u.bump(); … }`, a `const fn` returning its `Weak` | accepted, and run |
  | `s.handle().bump();`, `s` a `const Shared<Holder>` | accepted, and run |

  It is accepted where `h` is a `const` local, a `const` parameter, a `const ref` parameter, `this.h` in a `const fn`,
  a `foreach (const ref …)` binding, and a field or element of any of those. Only a `const ref` place handed back by a
  `const fn` refuses it.
- **Why.** The copy rule judges a handle where it is stored. The gate on a call's receiver (`isConstReceiver`,
  `src/kama.cemit.cpp`) answers by the receiver's root binding, and a call's result has none. The copy rule's own
  reader, `constSources`, already answers "a call of a `const fn` answers by its receiver".
- **The fix:** the receiver gate asks `constSources` when the receiver is a call's result, or an index or field of
  one, and its type reaches a writable handle. An xfail per row accepted above. **Size:** S.

<a id="s2-const-raw-copy"></a>

### A raw pointer copied out of a `const` place is writable (KR-543)

**Found 2026-12-15 on `0.9.1175` by the `const` audit** (below). Two things, one cause: the copy rule reads `Shared`,
`Weak` and views, and an `UnsafePtr` is none of them.

| program | `kama check` | built |
|---|---|---|
| `unsafe fn f(const UnsafePtr<int32> p) { p[0] = 1; }` | refused: *"cannot write to `const p`"* | |
| `… { UnsafePtr<int32> q = p; q[0] = 1; }` | accepted | clang refuses: *"initializing 'int32_t *' with an expression of type 'const int32_t *' discards qualifiers"* |
| an `unsafe const fn` copying its `UnsafePtr<int32>` field to a local and writing through it | accepted | builds |
| `type value Rc { UnsafePtr<Pt> p; … }` with an `unsafe fn poke()`, then a safe `fn reader(const Rc c) { Rc q = c; q.poke(); … }` | accepted | builds. Run: the object is written twice |

- **The first is two tools disagreeing:** `kama check` passes a program the C compiler refuses, since a `const
  UnsafePtr<T>` parameter lowers to `const T*`. `kama check` should refuse the copy as it refuses the write, naming
  `UnsafeConstPtr<T>` as the local's type.
- **The last is the general case.** `Rc` is a handle type a program writes itself: a value whose copies reach one
  object. Its author marks `poke()` as not `const`, the gate refuses `c.poke()`, and one plain copy later the same
  call is accepted in safe code. The author has no way to say a copy out of a `const` place stays read-only.
- **To decide** (the audit's decision 4): refuse the copy of a `const UnsafePtr<T>` binding now; whether an `UnsafePtr`
  field makes its type a handle to the copy rule waits on where read-only lives (KR-532), since a qualifier on the
  pointee and a twin answer it differently. **Size:** S for the first.

<a id="s2-const-audit"></a>

### The `const` audit (2026-12-15)

**Asked by the maintainer before KR-532 is ruled:** what `const` is used for today, whether it is deep where SPEC says
it is, and whether a read-only type means a twin for every generic. Everything below was run on `0.9.1175`.

**How it was measured.** A generator wrote one program per position and operation, each beside a control: the same
text without the `const`, so a probe counts only where the control compiles.
- Ten types of value: `int32`, a value type, `DynamicArray<int32>`, a `DynamicArray` of the value type, `Shared<Leaf>`,
  `Owned<Leaf>`, `Weak<Leaf>`, `Optional<Shared<Leaf>>`, `DynamicArray<Shared<Leaf>>`, and a resource holding a
  `Shared<Leaf>` behind a `const fn` that returns it.
- Ten positions: the ones in the table below.
- 51 operations, 40 of them writes: assignment, compound assignment, a `ref` argument, a field write, a call that is
  not `const`, an element write, `foreach (ref …)`, `viewMut()`, `give`, a handle copied to a plain local, to an
  argument and into an element, `derefMut()`, `downgrade()` then `tryUpgrade()`, a `match` binding, and a call made
  directly on what a `const fn` handed back.
- 510 pairs through `kama check`, 41 more written by hand (views, raw pointers, `shared const fn`, a contract value,
  generic bodies, a handle type a program writes itself), and five programs built and run to see each hole write.

#### What the keyword is used for

| where `const` is written | what it says | in `lib/` + `prelude/` | in 12 packages' `src/` |
|---|---|---|---|
| `const fn` on a method, with `give const fn` and `shared const fn` | the receiver is read-only | 847 | 1,094 |
| `const ref T` on a parameter, a `foreach` or a `parallel for` binding | a read-only borrow | 560 | 736 |
| `fn const ref T`, `const ref T operator[]` | a read-only place handed back | 50 | 143 |
| `const T x` on a by-value parameter, a contract value, an operator's operand | the callee reads its argument | 14 | 0 |
| `const T x = init;` | a read-only local | 8 | 0 |
| `const T f;` in a type body | a field set once, in a constructor | 0 | 0 |
| `const fnptr R Name(…);` | a signature only a `const fn` binds to | 0 | 0 |
| `extern const T name;` | a C constant | 0 | 0 |

The field form is written once in everything measured: `const int32 id;` in `tests/const_field.kama`. The last two
forms are written in fixtures only.

**Where it is refused** (each a parse error today): a type argument (`Shared<const Leaf>`), an element type
(`DynamicArray<const Shared<Leaf>>`), a by-value return type (`fn const Shared<Leaf> f()`), a module-level constant
(that is `comptime`), a by-value `foreach` binding, and a `match` binding.

**Read-only that is not the keyword.** Two types, `ConstView<T>` and `UnsafeConstPtr<T>` (426 mentions in std, 577 in
the packages), and `type immutable`, which is a property of a whole type and licenses sharing across isolates.

So in the code that exists, `const` is a method marker and a borrow, and read-only *types* are separate names. The three
forms that bind a value (local, field, by-value parameter) are 22 uses in std and none in the packages. Counts are of
source with comments stripped.

#### Where it is deep

Writes through each position, of those whose control compiles:

| position | writes refused | writes accepted |
|---|---|---|
| `const T c = …;` local | 38 | 1 |
| `const T c` parameter | 38 | 1 |
| `const ref T c` parameter | 22 | 1 |
| `this.c` in a `const fn` | 34 | 1 |
| a `const fn const ref T` place | 33 | 0 |
| `foreach (const ref T c in …)` | 34 | 1 |
| a field of a `const` local | 34 | 1 |
| an element of a `const ref` list | 33 | 1 |
| a `match` payload of a `const` subject | 28 | 1, and 6 that write the binding's own copy of a value |
| **`const T c;` field, in a method that is not `const`** | **6** | **29** |

- The one accepted write in eight of the rows is the same program, the second defect below.
- A `match` over a `const Optional<Value>` binds a copy of the payload: run, the subject keeps its value. Those six are
  right.
- By hand, all refused: a write in a `shared const fn` and a copy of its `this`; a call that is not `const` on a
  `const` contract value and on a `const ref T` in a generic body; a write through a `const View<T>` binding and
  through a `ConstView<T>`, and either passed where a `View<T>` is wanted; a write through an `UnsafeConstPtr<T>` and
  its conversion to `UnsafePtr<T>` without a cast; `addr(of:)` a `const` local into an `UnsafePtr<T>`; a copy out of a
  `const T` in a generic body where `T` is a `Shared` (judged at the instantiation); a copy of a `const` resource that
  wraps a `Shared`; a write two fields down; an enum payload.

**Three defects.**
1. **The field form** (KR-541): 29 of 35 writes accepted. Only a write to the field itself is refused: assignment,
   compound assignment, a `ref` argument.
2. **A call made directly on what a `const fn` handed back** (KR-542). The copy rule judges a handle where it is
   stored (a local, an argument, a return, a field, an element) and not where it is the receiver of the next call.
3. **A raw pointer copied out of a `const` place** (KR-543), which is also how a handle type a program writes itself
   loses its depth: the copy rule reads `Shared`, `Weak` and views, and an `UnsafePtr` field is not one.

**One refusal that is too strict.** A `const Weak<T>` cannot be upgraded even to read (`tryUpgrade()` is not a
`const fn`), and a `const Shared<T>` cannot `downgrade()`. Both are KR-532's: what they would hand back is a read-only
handle, which has no type yet.

#### Is it a twin for every generic?

No for most generics, yes for every handle, and that second half is already larger than the two types KR-532 names.

- **A generic that owns what it holds needs none.** `DynamicArray`, `Map`, `Optional`, `Owned`, a program's own
  `Box<T>`: `const` on the binding is deep through all of them (the table above), and a collection of read-only handles
  is that collection with the read-only handle as its element.
- **A type that is a second way to reach something needs a read-only form,** and std already writes that by hand ten
  times as types and five as contracts:

  | family | the forms |
  |---|---|
  | `View<T>` | `ConstView<T>` |
  | `UnsafePtr<T>` | `UnsafeConstPtr<T>` |
  | eight iterator families (`DynamicArray`, `Deque`, `FixedArray`, `InlineDynamicArray`, `View`, and the values of `Map`, `SortedMap`, `SlotMap`) | `…Iter`, `…IterConst`, `…IterMut` each: 24 of std's 43 `type view`s |
  | contracts | `Iterator` / `IteratorConst` / `IteratorMut`, `Iterable` / `IterableConst` / `IterableMut`, `ValuesIterable` / `…Const` / `…Mut`, `Viewable` / `ViewableMut`, `Deref` / `DerefMut` |
  | methods | 30 `name` / `nameMut` pairs in std; 112 `…Mut` methods in the packages, 102 of them handing back `ref T` |

  `Shared` and `Weak` would be the eleventh and twelfth type families.
- **A handle type a program writes itself needs its own twin, written by its author,** and has no way to tell the
  compiler the two are a pair. The fixtures write such handles: `Rc<T>` 8 times, `Box<T>` 5, `RcWeak<T>` 3, `Own<T>`,
  `Tagged<T>`. Today `const` does not reach through one at all (KR-543).
- **A generic that holds a handle to its own parameter** (a `Graph<N>` over `DynamicArray<Shared<N>>`) needs a second
  type, or a parameter for the handle, to have a read-only form that can be kept. Std and the packages have none
  today, which says only that they were written in a language with no spelling for one.

#### What this says about KR-532

The brief there recommends a std pair for `Shared` and `Weak`. The audit widens the question past those two types,
and it is one question: **where read-only lives.** Three shapes answer it.

1. **On bindings, with a twin per handle** (today, and the brief's recommendation).
   - Each handle type is written twice, by std or by a package's author.
   - Depth is a rule that follows a handle to each place it can go. KR-542 is a place the rule did not list, and
     KR-543 a handle type it does not read.
2. **A qualifier on what a handle points at** (`Shared<const T>`, `View<const T>`, `UnsafePtr<const T>`, and a
   program's own `Rc<const T>`): C++'s, Zig's.
   - One mechanism for every handle, a program's own included. Each family above is one type shorter, and a generic
     over `T` takes both forms.
   - A copy of a handle out of a `const` place has a type of its own, so the next call, the argument and the element
     are refused by the type and not by a list of places.
   - A resource that only *contains* a handle (not generic over it) still has no read-only form that can be kept, so
     the copy rule stays for those.
3. **`const T` as a type, for any `T`**: D's `const(T)`, which is transitive as kama's `const` is.
   - kama's rules are already D's: deep, what a `const fn` hands back is as `const` as its receiver (D's `inout`), and
     a value with no handle in it copies out freely (D's rule for dropping `const`). Here they are enforced on
     bindings.
   - Every position in the table is then one rule, and a field, an element and a return need no rule of their own.
   - The largest change: a `const` element cannot be assigned or given, so what a collection of them may do has to be
     said, and every generic body is checked with `T` possibly `const`.

**Not measured yet, and needed before any of the three can be recommended:** what `T = const X` costs in the emitter
(`const fn` is ABI-neutral, so a qualified type argument may not need a second C type: unverified); what a generic
body may do with a `const` element; what moving `ConstView`, `UnsafeConstPtr` and the iterator families to a qualifier
touches in std and the packages; and D's and Zig's behaviour compiled. Neither compiler is on the box this was run
on, so what is said of D and Zig here is from their references.

#### Decisions to rule

1. **KR-532 is re-briefed as "where read-only lives",** the three shapes above each measured, and its std-pair
   recommendation stands withdrawn until then. Recommended: yes. Both waiting programs are unblocked by any of the
   three, so the choice is not hurried by them, and a pair built now is a thirteenth and fourteenth type to migrate if
   shape 2 or 3 is chosen.
2. **KR-541, the field form, is made deep.** Recommended: yes, now. SPEC says so, one fixture in all the code measured
   writes a `const` field and it is an `int32`, and all three shapes need it.
3. **KR-542 is fixed in today's rule,** by judging the receiver of a call as one more place a handle goes.
   Recommended: yes, now. It writes through a `const` place in safe code under every shape until one of them replaces
   the rule.
4. **KR-543:** `kama check` refuses the copy clang already refuses (now); whether an `UnsafePtr` field counts as a
   handle to the copy rule waits on decision 1, since shapes 2 and 3 answer it differently.
5. **The matrix becomes a guard** when the holes close: positions times operations, each with its control, so a new
   position or a new handle cannot ship shallow. Recommended: yes, with KR-541's fix.

<a id="s2-const-handle-kept"></a>

### A read-only handle that can be kept (KR-532)

**Filed 2026-12-13 beside the copy rule it completes. Verdict: scheduled, design first (ruled the same day: wanted, as
the read-only half of that rule).**

**2026-12-15: the recommendation below is on hold.** The `const` audit above found the question wider than `Shared` and
`Weak`: std already writes a read-only form by hand for ten type families, and a handle type a program writes itself
has no way in. Its decision 1 asks for this brief to be redone as "where read-only lives", across three shapes.

- **The need.** `const` is deep through a copied handle (SPEC, *A copy out of a `const` place stays read-only*,
  `0.9.1156`): a writable handle copied out of a `const` place goes only into a `const` local or a `const` parameter,
  and a `const fn`'s result is as `const` as its receiver. Three things then have no spelling:
  - a renderer handed a `const ref` scene keeps handles to the meshes it will draw;
  - a `const fn` follows a `Weak` link to read its parent;
  - a `shared const fn` (KR-395) returns or stores its own handle.
- **What kama can say today** (`0.9.1152`). No handle type is read-only in itself: `Shared<const Leaf>` does not
  parse. `const` is written on a local and a parameter, and not on a return, a field or an element.
- **What others do.**
  - **C++:** `shared_ptr<const T>`. Compiled with clang 18: a `shared_ptr<Leaf>` converts to it, and so does its
    `weak_ptr`; a mutating call through it and the conversion back are both refused.
  - **Rust:** the plain `Rc<T>` is the read-only handle, and the writable one is spelled `Rc<RefCell<T>>`.
  - **D:** `const(T)`, which is transitive. Not run here.
- **The copy rule's count** (2026-12-14, the rule as a warning on `0.9.1152`, then refusing on `0.9.1156`). Over
  `lib/`, `prelude/`, `examples/`, `bench/` and `tests/`, the first pass named 40 source lines:
  - 32 were a value whose type hides what it holds. 31 were serializer results (`Result<Unit, Owned<Error>> r =
    this[i].serialize(w: w);` in a `const fn serialize`), and 1 was a contract value. The rule now judges what a type
    definitely reaches, and a `const fn` may not box a handle read through `this` into a return type that hides it.
    The contract value is a borrow, judged since `0.9.1171` as SPEC's *Contracts* says.
  - 6 were `sameObject` arguments; its parameters are `const` now.
  - 1 copied a handle out of `getRef()`'s `const ref` place in a method holding the map mutably; it uses `getRefMut()`.
  - 1 was a place `return`, which the prototype judged by mistake.

  So no program in the corpus keeps a handle read through a `const` place, and none is given back by this row. Its
  need is the three shapes the brief weighs, and "no consumer yet" is not a verdict.

#### Two programs waiting on it (2026-12-14)

Each was a `const` declaration that the copy rule refused once it landed, and each was made writable as a stopgap.
Both are reproduced in miniature on `0.9.1175` and refused with the copy rule's message.

- **A request that keeps what it reads.** A shader module's `const fn compilationInfo()` returns a request holding
  `copy this.text`, a `Shared<ShaderText>`. The request only calls `ShaderText`'s `const fn`s, as it polls. Refused:
  *"cannot copy `this.text` into the argument `text` — it is read through a `const` place"*. The stopgap made
  `compilationInfo()` a plain `fn`.
- **A list kept for later.** A renderer's `compileViews(const ref DynamicArray<Shared<View>> views)` copies each handle
  into a deferred request when the GPU is not ready yet, and compiles from them later, only reading. Refused at
  `held.add(item: copy views[i])`. The stopgap takes the views by `ref`.

Both keep the handle in a field or a collection, so `const` on a return (the third shape the row named) answers
neither. The same package has two more of the shape ahead of it: a `const fn` that returns a child handle
(`copy this.kids[i]`) and a `const fn` that returns its parent's `Weak`.

#### Measured on `0.9.1175`

- **`const` lives on bindings only.** `_constLocals` holds names, and a type node has no `const`. A type argument cannot
  be `const`: `Shared<const N>` is a parse error.
- **kama already has two read-only twins** that narrow implicitly at every sink and refuse the reverse:
  `UnsafePtr<T>` → `UnsafeConstPtr<T>`, and `View<T>` → `ConstView<T>` (SPEC, *Slices / spans*).
  - View's is a structural test in the emitter (`constViewOf`, `narrowViewValue`) at the argument, initializer,
    assignment and `return` sinks, plus a generic `ConstView<T>` parameter inferring `T` from a `View<T>`.
  - The reverse is refused naming `viewMut()` (`rejectClassIdentityMismatch`).
- **The handles.** `Shared<T, A>` and `Weak<T, A>` are std types (`lib/std/memory/`).
  - `Shared` implements `Deref<T>` and `DerefMut<T>`, and auto-deref picks `deref()` on a `const` receiver.
  - `Shared.downgrade()` and `Weak.tryUpgrade()` are plain `fn`s, so a `const` place can call neither.
  - About 290 emitter lines test for one of the three handles, mostly through helpers (`isSmartPtrClass`,
    `smartKind`, `isSharedOrWeakClass`).
- **Code that reads through either handle needs nothing new.** `fn int32 total<H: Deref<View>>(const ref
  DynamicArray<H> vs)` reads `vs[i].rank()` through a `DynamicArray<Shared<View>>` and runs.

#### What others do, compiled

- **C++** (clang 18 and g++ 13, both run): `shared_ptr<const T>` serves both programs. A `shared_ptr<T>` converts to it
  wherever it is passed or stored, and a `weak_ptr<const T>` upgrades to one. Three things are refused: a write through
  it, the conversion back to `shared_ptr<T>`, and the same for its `weak_ptr`.
  - C++ keeps an explicit way back, `const_pointer_cast`.
  - C++'s `const` is shallow: a `const` member function may still return a writable `shared_ptr<T>` to its member.
  - `const T` is general as a type argument, yet `vector<const T>` is ill-formed, so in practice it lives on handles.
- **Rust** (1.97.1, run): the writable shared handle is `Rc<RefCell<T>>`, and std has no read-only handle to it. A
  program writes a newtype exposing only `borrow()`, plus a weak twin. A never-written object uses plain `Rc<T>`.
- **D** (`const(T)`, transitive like kama's): not installed, not run.

#### The problem

`const` is deep through a copied handle (`0.9.1156`), and the only read-only destinations are a `const` local and a
`const` parameter. A program that reads an object through a `const` place cannot keep a handle to it in a field, an
element or a return value. Its choices are to make the place writable or to drop the `const`, and both give up the
guarantee the rule exists for.

#### The solution (recommended): a read-only twin of each handle, as `ConstView` is of `View`

- **The types.** `std::memory` gains `ConstShared<T, A: Allocator = GlobalAllocator>` and `ConstWeak<T, A>`.
  - They have `Shared`'s and `Weak`'s layout and counts, so narrowing copies one pointer pair and counts once.
  - `ConstShared` implements `Deref<T>` and not `DerefMut<T>`. A write through it, or a call to a non-`const fn`, is
    refused as a write through a `const ref` place.
  - `ConstShared.downgrade()` is a `const fn` answering `ConstWeak`, and `ConstWeak.tryUpgrade()` is a `const fn`
    answering `Optional<ConstShared<T, A>>`.
- **Narrowing.** `Shared<T, A>` narrows to `ConstShared<T, A>`, and `Weak<T, A>` to `ConstWeak<T, A>`, implicitly at
  every sink `View` narrows at. The reverse is refused, naming the writable handle the caller should keep instead.
- **The copy rule gains the read-only destination.** A copy out of a `const` place is accepted where it lands in a
  `ConstShared` or `ConstWeak`, as it is in a `const` local or parameter today, and the diagnostic names that way.
  - The request's field becomes `ConstShared<ShaderText>`, and `compilationInfo()` is a `const fn` again.
  - The deferred list becomes `DynamicArray<ConstShared<View>>`.
  - A `const fn` returns `ConstShared<Object3D>`.
  - A `Weak` read in a `const fn` is upgraded through its twin: `ConstWeak<Anchor> up = copy this.up;`.
- **One table of read-only pairs in the emitter.** View's structural test becomes the first entry, and `Shared` and
  `Weak` join it, so every sink narrows every pair by the same code.
- **Pros.**
  - It is the shape kama already teaches twice, with the same rule and the same refusals: one way to do a thing.
  - No change to the type system: `const` stays on bindings.
  - Code that only reads takes either handle through `Deref<T>`, measured.
  - Every allocator is carried, since `A` is the twin's own parameter.
- **Cons.**
  - Two more names in std.
  - A `DynamicArray<Shared<T>>` does not become a `DynamicArray<ConstShared<T>>`; no collection converts its elements,
    in kama or in C++. Code that takes either list is generic over `H: Deref<T>`.

#### The alternatives

- **`Shared<const T>`, `const` as a type argument (C++'s shape).**
  - Pros: one qualifier instead of two names; reads naturally; reaches every generic type.
  - Cons: `const` would move from bindings into types. Every type comparison, mangling, substitution and inference
    would carry it, and so would the ~290 lines that test for a handle.
  - Cons: it would be a second way beside `ConstView`, `UnsafeConstPtr` and `const ref`, unless they all moved too.
  - Cons: once `DynamicArray<const T>`, `Optional<const T>` and `Map<K, const V>` exist, each needs a meaning, and
    C++'s answer for most of them is to forbid them.
- **`const` on a return, as on a local and a parameter.**
  - Pros: no new type.
  - Cons: it answers neither program, since both keep the handle in a field or an element.
- **Shallow `const` through a handle, as C++ has.**
  - Cons: overturns the ruling that made `const` deep (`0.9.1156`), and a `const` place would again hand out writable
    handles. Not recommended.

#### Raised before the ruling (2026-12-14): why `const` is not in types, and a fourth shape

- **The record.** No decision against a `const` type is written down. `const` began on bindings (a local, a field, a
  parameter, `const fn`), and each time a read-only *type* was needed a twin was added: `UnsafeConstPtr<T>`,
  `ConstView<T>`, and `const ref T` as a parameter's form. The recommendation above continues that, and its case
  against `Shared<const T>` is cost and consistency, not a refusal on the merits.
- **What a binding cannot reach.** A `const` binding has no spelling for an element of a collection, a return type or
  a type argument, which is where both waiting programs keep their handle. A field does take `const`, but that form is
  write-once only today (KR-541).
- **Who has it** (C++ and Rust compiled above; the rest from each language's reference, not run here):
  - A qualifier on what a pointer points at: C and C++ (`const T*`, `shared_ptr<const T>`), Zig (`*const T`,
    `[]const T`), D (`const(T)`, transitive).
  - In the reference type, not on a smart pointer: Rust (`&T` and `&mut T`; `Rc<T>` is always read-only).
  - Not at all, with read-only twins or interfaces instead: Kotlin (`List` beside `MutableList`), C#
    (`IReadOnlyList<T>`), Java, Swift, Go.
- **A fourth shape, not weighed above: `const` on a pointee only.** `Shared<const T>`, `Weak<const T>`,
  `View<const T>` and `UnsafePtr<const T>`, for a type whose parameter is what it points at, and for a user's handle
  type that declares the same. `DynamicArray<const T>` stays a non-thing, as in C++ in practice and as Zig's rule is.
  - Pros: one mechanism for every handle, a user's own included, where twins need a second type written for each.
    Generic code takes both (`fn f<T>(Shared<T> h)` binds `T` to `const X`). It is the spelling C++, D and Zig
    programmers bring.
  - Cons: a qualified type argument is new to the type system (identity, mangling, inference: when `T` binds to
    `const X` and when the `const` is dropped). `ConstView` and `UnsafeConstPtr` would move to it or stand as a second
    way. A `const Shared<T>` binding and a `Shared<const T>` type then both exist and differ only in whether the handle
    can be kept or reassigned.
  - It needs its own measurements before it can be recommended or ruled out: what `T = const X` means in a generic
    body under deep `const`, and what the twins' migration touches.

#### How it relates to what kama has

| | reads the object | writes it | keeps it (field, element, return) | from a `const` place |
|---|---|---|---|---|
| `Shared<T>` | yes | yes | yes | no: the copy rule refuses it |
| `const Shared<T>` local or parameter | yes | no | no | yes |
| `ConstShared<T>` (new) | yes | no | yes | yes, by narrowing |
| `View<T>` / `ConstView<T>` | the pair this copies | | a view keeps only in a view | `ConstView` |

#### Decisions to rule

1. **The shape:** the std pair `ConstShared<T, A>` and `ConstWeak<T, A>`, over `Shared<const T>` and `const` on a
   return.
2. **Narrowing:** implicit at every sink `View` narrows at, the reverse refused naming the writable handle. There is no
   way back: C++'s `const_pointer_cast` has no counterpart, and a program that writes keeps the writable handle.
3. **One table of read-only pairs** in the emitter, View's test its first entry. Not a contract a user type could
   implement: that would be a general implicit conversion, which GOALS' explicit-over-implicit rules out.
4. **The copy rule** accepts a copy out of a `const` place into either twin, and its message says so.
5. **The methods:**
   - `ConstShared` gets `deref()` and a `const fn downgrade()`.
   - `ConstWeak` gets a `const fn tryUpgrade()`.
   - `Shared` and `Weak` keep theirs, so a `Weak` in a `const` place is upgraded through its twin.
   - `sameObject` takes the two handles of a pair, which infer through the pair as `ConstView`'s parameters do.
6. **Every allocator,** carried by `A`, and over a contract: `ConstShared<Contract>` dispatches the contract's `const`
   members only (the intrinsic box's twin).
7. **`Sendable` unchanged.** A `ConstShared<T>` is `Sendable` when `T` is `Immutable`, as `Shared` is. A read-only
   handle does not stop the object's other holders writing it; sharing read-only data across tasks is KR-329's.
8. **No `ConstOwned`: a non-goal.** An `Owned` is its object's only handle, so no other holder exists to keep the
   object from. A holder that does not write needs no type to say so.
9. **KR-395's deferred half.** In a `shared const fn`, `copy this` into a `ConstShared<This>` is accepted, and its
   `downgrade()` gives the `ConstWeak` that decision 3 there waited on.

**The build,** in three steps, each with its fixtures and a `tests/xfail/` per refusal:
1. The pair, narrowing through the one table, the copy rule's new destination, and SPEC beside *A copy out of a
   `const` place stays read-only*.
   - Fixtures: the two programs above, a `const fn` returning a `ConstShared`, a `Weak` followed in a `const fn`, a
     `Deref<T>`-bound reader over both lists, and `sameObject` across a pair.
   - Refusals: a write through the twin, a non-`const` call through it, and each conversion back.
2. Over a contract: the intrinsic box's twin.
3. A `shared const fn`'s own handle, with or after KR-395 step 2.

<a id="s2-reach-properties"></a>

### Declared reachability properties (KR-79)

The row holds the idea: `@noheap` and `--no-heap` are a reachability proof with one hardcoded predicate, and the same walk
could decide *no panic*, *no recursion*, *no blocking syscall* and *no unsafe*. This section gathers the uses as they turn
up, for the design pass.

- **A job that does no OS wait (2026-11-04).** `s6-pools`: a `parallel_for` chunk may block on a file, `sleep` or a
  socket, and a program that wants the proof asks for it per function, with *no blocking syscall*. `@noparks` is one
  more hardcoded walk for this to absorb.
- **A replay step reaches no outside input (2026-11-04).** No clock, file, socket, environment, `cpuCount()` or OS
  randomness, for an engine's deterministic replay.
- **A real-time callback never blocks (2026-11-13, an audio library's render path).** The render callback runs on the
  device's thread natively and as an AudioWorklet's processor on the web, where the browser refuses to block at all
  (`Atomics.wait` throws in a worklet). Measured on `0.9.938`: inside a `@noheap` function, `kama check` passes a
  `Locked` window, `Atomic.wait`, `sleep(d:)`, `println` and a channel `send`. On a `@foreignEntry @noheap @noparks`
  callback's type, `@noparks` refuses the wait, and passes the `Locked` window, `sleep` and `println`. That is by
  design: `@noparks` is a job's rule, no wait on another task (SPEC, *Data parallelism*), and it allows waits on the
  OS, output and a `Locked` window. A callback that takes a lock the main thread holds, sleeps or writes to a console
  misses its deadline, and the listener hears a click. C audio libraries state "no allocation, no locks, no I/O" in a
  comment. **Asked for:** the property on a callback's `fnptr` type beside `@noheap`, as `@noheap fnptr` and
  `@noparks fnptr` already work, so the whole render path is checked where a function is bound to it. **To read in the
  design pass:** Clang's function effects (`[[clang::nonblocking]]`, `[[clang::nonallocating]]`, checked at compile
  time), its RealtimeSanitizer (`-fsanitize=realtime`, at run time), and Swift's `@_noLocks` and `@_noAllocation`.

### Verdicts on reported gaps (2026-10-14), each measured on `0.9.577`

- **A gated-out `csources`/`cincludes` path must still exist, BY DESIGN** (docs/targets.md): a path that is wrong only
  on the platform nobody builds daily is exactly what a gate would otherwise hide.
- **A build with no `--target` applies `select.TARGET.HOST`, never the `LINUX` or `MACOS` arm, BY DESIGN.** A target
  name is how a build was spelled; a per-OS setting gates on the fact (`OS_LINUX`). `csources` and `cincludes` take a
  fact gate, and since `0.9.609` so do `link` and a dependency edge (docs/targets.md), which is where this was felt.
- **A path dependency of a path dependency across separate repositories is restated at the top, BY DESIGN**
  (docs/packages.md): a fetched package cannot carry a local path. A `kama_workspace.json` holding both packages
  permits it, and registry versions end it.
- **`scope` is in the shipped agent guide's reserved words**, since `0.9.557`; the report read a guide that lists it.

<a id="s2-contract-narrow"></a>

### A boxed contract cannot be narrowed back to its type (KR-314)

Reported 2026-11-04 by a game engine on kama; reproduced on `0.9.844`. Erasure works: a `DynamicArray<Owned<Column>>` holds
`new Store::<Pos>.make()`, and `cols[0].length()` dispatches. The way back does not: `Optional<Store<Pos>> back =
cols[0].as<Store<Pos>>();` is refused, "`.as<T>()` applies to a boxed error". On an `Error` it answers a copy and refuses a type that owns
memory (SPEC, `xfail/as_downcast_uncopyable`), so a store could not come back even there. Storage whose types are chosen at run time (an
archetype store, an inspector, mods, a project loading a type the program never named) needs a typed way back, and today it takes
`UnsafePtr` and hand-rolled type ids, outside kama's checks. Rust has `Any::downcast_ref`, C# `as`, Go a type assertion.

**The verdict: scheduled, design first.** Asked for: any boxed contract, answering a borrow rather than a copy. To settle: where the type
identity lives, whether it costs a contract that never narrows anything, and how the borrow roots under the window rules.

<a id="s2-immutable-array"></a>

### An `immutable` type cannot hold an array (KR-329)

Reported 2026-11-05 by a game engine on kama; reproduced on `0.9.852`. `Shared<immutable T>` is how many isolates read one large read-only value with no
copy: SPEC's table of how state reaches an isolate gives it to every isolate, unbounded, because nothing can change. But `type immutable value Clip { public InlineArray<float32>#(4) keys;
public int32 n; … }` is refused, *"`immutable` type `Clip` has a mutable member `keys` of type `InlineArray<float32>#(4)` — every part of an `immutable`
type must itself be deeply immutable"*, and a `DynamicArray` in a `type immutable resource` the same way. A `string` field builds, so untyped bytes are
the only array an immutable type may carry: no typed table, mesh, animation clip or navmesh. It matters more under KR-3: a `scope`'s children will share
a `const ref` (decision 10), but a held `Job<R>` takes a moved `Sendable` bundle and cannot borrow, so work that spans frames reads shared data only
through `Shared<immutable T>`. Unity's blob assets are the precedent (*"immutable binary data… you can access them safely in parallel"*, with `BlobArray`),
and Rust's `Arc<[T]>` is the same idea without a type rule.

**The verdict: scheduled, design first** (the maintainer: "a general good thing for kama to have as a general systems language"; any program sharing a
large read-only table across threads needs it). The least is an `InlineArray` whose elements are immutable, which kama already admits among the fields
every isolate may share in a global allocator (SPEC, *Global allocator*). The rest is an array frozen once it is built, for sizes known only at load. To
settle: how a frozen array is spelled and built, and whether freezing is a type or a state.

<a id="s2-infer-from-bound-arg"></a>

### An argument typed by a parameter another argument fixed (KR-285)

Found 2026-11-01 beside a generic reading a callee's type parameter as its own (fixed in `0.9.804`), and not the same
thing: it fails with the parameter renamed, and in plain code:

```kama
DynamicArray<int64> o = DynamicArray.empty();
DynamicArray<int64> t = replace(place: ref o, with: DynamicArray.empty());   // "cannot infer `T` — argument `with` is …"
```

`place` fixes `replace`'s `T` as `DynamicArray<int64>`, but the `with:` argument is not typed from that binding, so the
bare `DynamicArray.empty()` has no type arguments to build with. A literal is typed by its destination elsewhere; here
the destination is a type parameter another argument has already bound. Rust infers `mem::replace(&mut v,
Vec::new())`. A missing capability with a spelled workaround (`DynamicArray::<int64>.empty()`), so a feature row, not a
defect; unscoped — the order in which `inferGenericInst` binds and then types its arguments is the place to look.

<a id="s2-slot-default-leak"></a>

### A `slot` filled by an `out` argument leaks the defaults its declaration built (KR-525)

Found 2026-12-13 by KR-502's third review, outside any region. Measured on `0.9.1149` and on `0.9.440`:

```kama
type resource D { int32 id; public unsafe default ctor blank() { … made++ … } public unsafe ctor make(int32 id) { … made++ … } unsafe ~D() { dropped++; } }
type resource S { D a; D b; public unsafe ctor make() { this.a = D.make(id: 1); this.b = D.make(id: 2); } }
unsafe fn void fill(out S s) { s = S.make(); }
unsafe fn int32 plain() { slot S s; fill(s: out s); return 0; }   // made 6, dropped 4
```

A `slot` declaration with no value zeroes the local and then runs the type's field fill (`emitAggregateFill`), so that a
fill field by field reads and releases a valid value: here it builds `a` and `b` from `D`'s elected `default`. An `out`
argument then writes the whole value, and a `slot` is not live, so the write drops nothing: the two defaults are never
dropped. Either a `slot` is not filled at all (zero is its whole state until something writes it, which is what `out`
promises), or an `out` write over a filled `slot` drops what is there; the first is what a `slot` means, and it removes
the region case too (a fault part-way through the fill). Two tools disagree with the destructor count, so a defect.

**Size:** S.

<a id="s2-graph-half-node"></a>

### A graph read that fails inside a node drops fields it never read (KR-526)

Found 2026-12-13 while closing KR-502's third review. Measured on `0.9.1149`, with no region:

```kama
@generate(Serializable, Deserializable) type resource Node { @field int32 a; @field D p; … }
// {"root":1,"objects":[…,{"id":2,"type":"Node","value":{"a":"no"}},…]}: the read fails at `a`, and `~D` runs over `p`, a zero `D`
```

A graph's boundary drops every box through `__kama_graph_dropBox`, which runs the node's destructor over the whole node.
A record reader knows which fields it holds (`kama_seen`, `serDropHeld`) and drops only those; a graph node read in
place has no such record, so a read that stops part-way drops the fields after it as zero values. A destructor over a
value nobody built is a `close` on descriptor 0, a count decremented for nothing. A recovered panic inside a node's read
reaches the same drop, from any field, and from a `@field(default)` value whose constructor faults. The fix is the record
reader's: a node in the middle of its read drops what it holds field by field and marks its box as holding no value, so
the boundary frees the block without the destructor. M, for the box's mark (`kama_de_box` gains it, in
`kama_runtime.h`) and the per-node drop, in pass 1 and in its frame.

**Size:** M.

<a id="s2-probe-inner-calls"></a>

### The as-written probe solves a generic call inside a generic body (KR-286)

`checkTemplatesAsWritten` walks a generic nobody instantiates (a library's) with each type parameter bound to an opaque
type, so the body is checked without a type argument. A generic call inside it is solved there only when written with a
turbofish (`ident::<Optional<T>>(x: a)`, solved on demand by `explicitGenericInst`). An inferred one (`ident(x: a)`) is
never solved, so its arguments, its arity and the use of its result are checked only per instantiation. Since `0.9.804`
its result reads as an open type, a name nothing declares, and the probe defers on it. Before that, the callee's `T` was
read as the caller's (fixed in `0.9.804`). Since `0.9.1060` a `match` whose subject is such a call is deferred whole, arms
included, as a method call on the result is; through `0.9.1059` it was refused ("the subject's type could not be
resolved") in a body every instance compiled, so `fn count<T>` recursing over `match (split(v: v, …))` did not build. Rust and Swift check a generic body this way: the outer parameters are rigid
type variables, and `ident(x: a)` with `a: Optional<T>` types as `Optional<T>`.

**Measured 2026-11-01.** In `genericCallReturnNode`, solving the call on demand while probing (`inferGenericInst` over
`_localTypeNodes`, `explicitGenericInst` for a turbofish) raised two false errors at once, on
`tests/generic_param_name_capture.kama`. `Holder<T>.get()`'s `ident(x: this.o)` got "cannot infer generic type
parameter 'T' — argument 'x' is not a literal or a locally-typed value". The probe's emission walk types no `this.field`
(`_scanThisCls` is a discovery-walk table), and inference reports when it fails. Over the 1,165 top-level fixtures, the
`0.9.804` fix moved one probe site from resolved to deferred (that fixture's `viaMethod`) and no other template's tally.
So nothing in the corpus was being checked only through the capture.

**What it needs, in order:** an inference that stays silent when it cannot solve (the call then stays open, as now);
`this` and its fields typed in the probe walk; the solution recorded in `_callInst`, so emission routes the call and
checks its arguments as the turbofish arm does; then the gate: zero new diagnostics over the corpus on bodies that
compile, with `--probe-templates` counting the sites it moves from deferred to resolved.

**The direction both halves are on** (recorded `0.9.1043`, when the probe's type half began sharing its opaques). rustc and Swift check a generic body
once, with no instance. A parameter is identified by its position: rustc's `TyKind::Param` "index fully defines the
`Ty`", and Swift uses depth and index. Its bounds travel beside it, in rustc's `ParamEnv` and Swift's generic
signature. kama's probe registers a real instance over opaque stand-ins, and its type half now names them the same way:
by canonical signature and position, so templates with one signature share one family of instances. A generic
function's opaques are still its own. Checking with no instance at all would replace kama's instance-in-`_classes`
representation with type terms and on-demand member substitution. This row is where that would start: an inner call
solved over rigid parameters is exactly such a term.

<a id="s2-quoted-format"></a>

### A quoted, structural rendering — `${x:?}` (KR-222)

`Formattable` is kama's one to-text contract, and its derive renders a string raw: `Stat { name: a, b }` cannot be told
from two fields, and since collections render (`0.9.700`), `[a, b]` prints for both `["a", "b"]` and `["a, b"]`. Logs want a form that cannot
be misread. Rust has `{:?}` (`Debug`), Python `repr`, Swift `debugDescription`, Go `%q`/`%#v`; Java and Kotlin have
none. SPEC has called `${x:?}` "a possible additive future" since the derive shipped; today `${s:?}` is a lexical error.

Scheduled 2026-10-20 (the maintainer, ruling the collections' quoting a follow-up). Design first: whether it is a second
contract or a mode of the one sink (`Formatter` already carries the specifier), what a user type writes to take part,
how a string escapes (JSON's rules are the obvious candidate), and that structs, enums and every collection take it
together — never one at a time.

<a id="s2-file-embed"></a>

### Embedding a file at compile time (KR-345)

A file's bytes cannot become part of a kama program: no expression reads a file at build time. The general-purpose
languages around kama each have one:
- C23 has `#embed`, Zig `@embedFile` and Rust `include_bytes!`/`include_str!`, each giving a constant.
- Go's `//go:embed` gives a string, a `[]byte` or an `embed.FS` read by name.
- .NET has manifest resources, read by a case-sensitive name.

It is the answer for a small file that belongs to the program: a shader, a certificate, a template, a font, a
compression dictionary. Today it is written as a `comptime` literal, which is slow to build and large in source:
brotli's 122,784-byte dictionary measured +0.31 s a release build and 580 KB of source (§1, B2). It is not
`std::asset` (SPEC, *Application loop*), which reads large data the platform ships beside the program: an APK's
`assets/`, a directory beside the executable, the web's preloaded files.

Filed 2026-11-08, when step 3's assets brief found the gap. The maintainer: kama is a general-purpose systems
language, so the answer is measured against C, Rust, Go and Zig, not against engines. **Verdict: scheduled, design
first.** Questions for the design:
- the spelling: an expression, as Rust's and Zig's are, or a declaration, as Go's is;
- what a path is relative to: the source file, as in Rust and Zig, or the module's folder, as in Go;
- whether a directory embeds as a table read by name, as Go's `embed.FS` does;
- how a package's embedded file reaches its consumer;
- the type: a `ConstView<uint8>` over static bytes, or a `string` for text, validated as UTF-8.

### `drop` — SHIPPED `0.9.290`/`0.9.291`, kept here for the rule it established

`drop` takes an `UnsafePtr<T>` and destroys the pointee. The record, because the *rule* outlives the change:

**RAII covers a named local or by-value parameter in a lexical scope, and a bare block ends one** (measured).
`drop` exists for the places a scope structurally cannot reach — a heap pointee behind a raw pointer, and an
element in a hand-managed buffer — which is every legitimate use of it in the stdlib. It is one leg of the
manual-memory triad (`allocate` → place a value → **`drop`** → `deallocate`); without it you could free the
BYTES but never destroy what lived in them.

**Why the pointer form rather than "keep the place form, require `unsafe`":** the `unsafe` requirement comes
FREE (an `UnsafePtr` expression already requires an `unsafe fn`, so `drop` sits behind the same gate as its
two siblings), and a local is not a pointer — so the double drop is **unspellable** rather than diagnosed.

⚠️ **The evidence that the marker was the right gate, worth keeping because it generalizes:** of the 16
`drop()` sites in `lib/std` before the change, the **10 inside an `unsafe fn` were all correct**, and **6 of
the 7 in SAFE fns were the bugs** — a live crash in `SortedMap.put` replacing any owning key. Requiring the
marker then forced `DynamicArray.clear()` and `Deque.clear()` to be marked, which were the two remaining
legitimate sites hiding in safe functions, and surfaced two more latent double drops (`~Cell() { drop(value:
this.value); }` dropped a FIELD the owner's destructor already drops).

⚠️ **A field is auto-dropped by its owner's destructor** (measured) — so an explicit drop of `this.field` was
always a second one. ⚠️ **`addr(of: someLocal)` still launders a local into a pointer**, and that is accepted
on purpose: `addr(of: …)` requires an `unsafe fn`, so reaching it means the author took responsibility. What
the pointer form buys is that SAFE code cannot express the double drop at all.

**Parked, deliberately not folded in:** a safe type's containment of a raw pointer is invisible at its
declaration — `Owned`/`Shared`/`Weak` each hold private `UnsafePtr` fields (`Shared`/`Weak` two apiece:
pointee and control block). SPEC's decision table explicitly blesses the field (*"legal — every container and
every `type extern value` depends on it"*) and every member touching it is `unsafe`, so this is the sanctioned
pattern rather than a loophole. Making the containment visible would touch every container, not just the three
handles, so it is its own question.

### Three defects found while closing rows 9 and 10 (2026-09-11) — all PRE-EXISTING

Each was confirmed against a binary built before that session's first commit (`0.9.292+gfb4f9378`), so none
is a regression from the graph-delegate, element-store or `--no-heap` work.

**1. An early `return` from a `match` arm destructing the local that `match` is initializing — FIXED
`0.9.297`.** Kept for the rule: **a local is not live until its initializer completes**, and a
value-producing `match` is the one initializer that can leave without completing. The machinery already
existed — `slot` marks a hole `Moved` to mean "owns nothing right now" and scope cleanup skips a `Moved`
local — so the fix spells a mid-initializer local exactly that way. ⚠️ **Two things about how it hid**, both
general: every `deserialize` fixture in the corpus writes this shape and none ever FIRES the Err arm, since
a passing test deserializes something valid; and it can present as a clean WRONG EXIT CODE rather than a
crash when the stack happens to be zeroed, so **a green sanitizer leg was not evidence against it**.
`tests/match_init_early_return` exercises both arms and counts destructor runs through a static, which is
what makes it catch the defect (rc 241 against the pre-fix compiler) rather than merely survive it.

**2. ~~`friend` grants do not cross generics~~ — CLOSED `0.9.300`/`0.9.301`.** Kept for the rule and for
one correction. ⚠️ **The recorded diagnosis was wrong on a point, and the way it was wrong is the lesson:**
with BOTH sides generic the `unknown 'friend' accessor` refusal never appears at all. It cannot — a generic
owner's grant is never VISITED, because `resolveFriends` iterated `_classes` and a template lives in
`_genericTypes`, so the loud face and the silent face were never two bugs. That single omission also meant
the honesty checks (a typo'd member, a grant on an already-public one) never ran for a generic owner, which
was a third face nobody had noticed. **THE RULE: a grant crosses to the CORRESPONDING instance** —
`Tree<A,B>` reaches `Node<A,B>`, a sibling instance does not — because that is what plain `private` already
does between siblings (measured: `Node<int32>` reading `Node<int64>.secret` is refused), and a grant must
never be broader than the rule it relaxes. C++ agrees and makes it explicit (`friend struct Tree<K,V>;`
grants only the matching specialization; the bare spelling kama uses is a hard error there), so kama reads
its one spelling as the stricter meaning, leaving an explicit `friend Tree<K,A>[m];` additive if it is ever
wanted. ⚠️ **The `kama query` twin had drifted exactly as row 9's had** — a function or `Type::method`
accessor is recorded as a C name and the twin compared the KAMA name, so every non-class grant read as
invisible in completion while the compiler accepted it. Fixed together; the record is
[SPEC.md](SPEC.md#access-control-) and `tests/friend_generic`.

**3. ~~An `InlineArray` over a generic-instance element cannot share a program with `DynamicArray`~~ —
CLOSED `0.9.306`.** Kept for the rule: **a name is resolved where it was WRITTEN, never where a late
pass happens to be standing.** `registerFixed` stored the element unresolved, and `registerFixedViews` runs
once every unit is collected — under the context the LAST unit left, a stdlib module, where a user file's
private type resolves to nothing. ⚠️ **The row was narrower than the defect:** the filed shape
(`relocate(into:)` failing to infer) was the loud face, and probing found the plain one — `InlineArray<Point>`
for ANY user `Point` could not `viewMut()` at all, imports or no. `sorted_map.kama` escaped because its element
mentions the map's own parameters (no concrete instance at the first mint) and `BTreeFrame` lives in the one
namespace the late pass saw. The record is `tests/inline_array_user_elem_view`.

### Rows 9 and 10 CLOSED (`0.9.293`–`0.9.296`) — kept only for the rules they established

**`SortedMap` carries its graph (`0.9.293`).** ⚠️ **Row 9's recorded cause was WRONG, in this file and in
ROADMAP.md and in the campaign memory alike**, so the correction is the first thing worth keeping: it was
NOT that "graph discovery never reaches a nested helper". Discovery was fine — `seedField` already chained
`Owned<BTreeNode>` → type arguments → `Shared<V>`, so `V` was in the node set all along. The gap was that
the twin predicate keyed on the method **name** (`ci.methods.find("serialize")`), so `BTreeNode.serializeInto`
— a differently-named private helper, which is where a B-tree's element write actually lives — got no
graph-carrying copy and the object table died at the call.

**THE RULE: the graph's object table travels with the serializer, and nowhere else.** Three checks, and
the point of all three is that the closure cannot run away:

1. **Declaration gate** — a method carries the table only if it is the contract `serialize`/`deserialize`
   or is marked `@serializedGraphEdges` AND takes a `ref Serializer`/`Deserializer`. Taking the sink is
   already what makes a method a serialization method, so it is also what bounds this. ⚠️ **Measured blast
   radius:** all of `lib/std` outside the serde module has 8 `ref Serializer`-taking methods; 7 are the
   contract `serialize` and already carried the table, so the rule added exactly ONE.
2. **Call gate** — the table is threaded only when the call passes the enclosing copy's OWN sink. A body
   that builds a fresh `Serializer` is writing a different document, and stamping our ids onto it would be
   wrong. Enforced where the call is already emitted, so **no call-graph pre-pass exists**.
3. **Boundary refusal** — our sink handed to an unmarked, eligible method is a compile error naming both
   methods and the two fixes, because the failure it prevents is invisible at the site.

**One attribute, two roles**, told apart by the signature it sits on — no new language surface and no
grammar artifacts. A new attribute was considered and rejected: both roles answer one question ("the graph
routes through this member") and there is nothing for the author to choose between. See
[SPEC.md](SPEC.md) *Serialization* for the user-facing statement.

⚠️ **A delegate's body is emitted TWICE** — plain under its own C name (what a non-graph program calls) and
again under a `__graphTwin` suffix. `serialize` is the case that does NOT double up, because its plain name
is taken over by the synthesized root driver. The suffix is needed because the twin of a method named
`serializeInto` would otherwise BE that method's own C name.

**`SlotMap` (`0.9.296`) — the design question is answered: A HANDLE SURVIVES A ROUND TRIP.** A slot map
exists rather than an array plus indices precisely so a handle can outlive the value it names, so if a round
trip invalidated handles, serializing an entity or asset registry would be pointless. The compact
alternative was rejected for failing **silently**: a stale handle could coincidentally match a rebuilt slot
and alias the wrong value, which is the exact accident the generation check exists to prevent. The wire
preserves the slot layout; the format and its reasoning are in [SPEC.md](SPEC.md) with the code.

**Row 10 (`0.9.294`) — an assignment target and a `match` subject are PLACES.** The branch that claims a
statement on the RHS KIND spelled the LHS with `emitExpression`, which for an intrinsic-collection element
is the by-value `__get(…)`. ⚠️ **The row knew about ONE of four shapes**: a generic-instance ctor, a
qualified variant construction and an array literal all emitted unassignable C, while a `match` into a
PRIMITIVE element failed earlier and differently ("needs a typed assignment target") because `exprClass` of
an element access answers "" for a primitive element. ⚠️ **A second site was found by writing the fixture
rather than by reading the code**: a `match` borrows its subject by pointer and the emitter already
CLASSIFIED an element access as an lvalue, then took the address of the `__get(…)` rvalue — the same
classify-one-way/spell-the-other shape. ⚠️ **Blast radius was smaller than implied**: `InlineArray` is the
only type whose element store goes through `__set`; every kama-side container declares `ref T operator[]`
and took the place path all along.

⚠️ **`--no-heap` was relaxed to match its own sibling (`0.9.295`)**, because `Handle`'s hand-written serde
half exposed the difference: an attribute says "prove THIS body", but a **flag says "prove the PROGRAM",
and a program is what `main` reaches**. Rejecting an unprovable dispatch where it was EMITTED made the flag
mean "no body anywhere in the import closure may dispatch", so `import { std::collections::SlotMap };`
alone failed a `--no-heap` build. ⚠️ **Two sites were coupled**: the walk SKIPS a root holding its own
site, on the premise that the immediate gate reported it — so relaxing the gate alone left nobody
reporting, and the guard silently stopped firing until that skip was relaxed for indirect sites too.

- **`Fixed<B> comptime(int32 F)` does not implement `Real`.** A contract requires *every* method, so conformance
  means writing 21 fixed-point functions including `sin`/`cos`/`atan2`/`exp`/`log`/`cbrt` in Q-format —
  CORDIC and polynomial-approximation work, a numerical-methods project rather than a library chore. It is
  the obvious first customer of the exported `Real` contract (`lib/std/math/scalar.kama`).

- **Per-target primitive availability — considered, deliberately NOT built.** *If a target genuinely cannot
  supply a primitive, reject its uses with a kama diagnostic rather than a C-level assert.* The reasoning, so
  it is not re-derived: (1) it would not replace `kama_runtime.h`'s asserts, which answer "did the C compiler
  deliver my premise **on this build**, with this `--cc` and these flags" — the only mechanism that catches a
  wrong flag or a changed toolchain default, since kama accepts arbitrary triples and any `--cc`; a kama-side
  availability table is a second assumption about the toolchain, not a verification of it. (2) The motivating
  case is not real: AVR *has* `float64`, behind `-mdouble=64`. (3) The cost is a stdlib and source-language
  fork — `float64` appears in 8 `lib/std` files including `fmt/fmt.kama`, both serializers, `math/scalar`,
  `time` and `num/endian`, and a bare `1.0` **is** a `float64`, so banning the type makes `1.0` an error.
  (4) Rust, Zig and Go all guarantee a 64-bit IEEE float on every supported target; C guarantees `double`
  exists while permitting 32 bits — the exact hole the assert plugs. No mainstream language bans a float type
  per target. If a real case ever appears, the mechanism is the existing `@compileFor` decl-level prune plus a
  tag-type boundary, not a use-site predicate on primitives.

- **`fnptr` cannot take type parameters** — the only declaration form in kama that cannot
  (`type value X<T>`, `type contract C<T>`, `enum Result<T,E>` and `fn f<T>` all can). So a generic
  callback signature has no name: `fnptr Ordering Compare<T>(ref T a, ref T b);` does not parse
  ([kama.y](../src/kama.y), the `FNPTR` rule has no type-param slot). **Non-goal** (the consumer-driven audit, 2026-09-07; it used to read "deliberately deferred")
  — for the case it would serve, a generic **contract** is the better tool: it monomorphizes to a
  direct inlinable call where an `fnptr` is an indirect one, and a comparator object can carry state,
  which matters because kama has no capturing closures. `std::collections`' `Order<T>` is the worked
  example. A generic contract IS the generic callback, so nothing is missing. *(This used to defer itself "alongside
  the full specialization campaign", on the argument that a concrete-args specialization would cover the
  per-type-body case an `fnptr` gets reached for. That campaign is now a non-goal — see the entry below —
  and it changes nothing here: the generic-contract answer never depended on it.)*

- **Full generic specialization — a DECLARED NON-GOAL.** It was scheduled as campaign 2 of the contract
  model ("polymorphism for generic functions, across all types": a second body for a generic function,
  selected by fully-concrete type arguments, so any two are identical or disjoint). Scoping it against
  the tree killed it, on three counts:
  - **It re-opens the hole M6 closed, in a worse form.** Retro-impl (`implements C for T`) was deleted
    because it let ANY module reach into a type it does not own. (`type adapter`, `0.9.511`, brings that
    reach back for one module only — the one that declares the contract — and only as a conformance: named
    methods, reached solely through that contract. A specialization would still be a silent body swap.) A specialization lets a module reach into
    a *function* it does not own and change what that function does for a given type — program-wide,
    invisible at every call site, from any package that can see the generic. Retro-impl at least added a
    *named method* you could see on the type; a specialization silently replaces a body. Whole-program
    coherence catches a *duplicate* specialization and does nothing about a single one, which is the
    dangerous case.
  - **What is left over is contract design, which is the language's answer already.** `type contract`
    plus `type adapter` covers primitives, `string`, every type you own, and — from a contract's own module
    — every type you don't. That is exactly what
    `std::math`'s `Real` is, and [scalar.kama](../lib/std/math/scalar.kama) says so in prose. The
    genuine remainder is a second BODY for a generic function you do **not** own, chosen by its type
    arguments, and unlocking that is the thing we do not want.
  - **Nothing depends on it.** Comptime parameters' three blockers are all comptime-parameters-on-types issues;
    the view-escape check is independent; no site in `lib/`, `prelude/`, `tests/`, `examples/` or
    `bench/` needs it.

  Reopen only if a concrete case appears that a contract genuinely cannot express. Three real defects
  came out of scoping it and have shipped: a duplicate function declaration was silent (for a generic
  template the last body simply won), a function type parameter's `= Default` was parsed and dropped,
  and a type parameter shadowing a visible type said nothing. All three are pinned by `tests/xfail/`.

- **A `type adapter` outside its contract's module — deliberately NOT built (user ruling, 2026-10-01).** An
  adapter lives only in the module that declares its contract (SPEC § *`type adapter`*). kama would not need
  the rule for SOUNDNESS — the whole-program view sees two claims of one (type, contract) pair and refuses
  them — but seeing a conflict is not being able to fix it: two libraries that each adapt `Timestamp` to a
  driver's contract leave an application that owns neither unable to build, and a library that adds an
  adapter in a new release would break every consumer that had written its own. Swift is the measured
  precedent: it allowed retroactive conformance anywhere and, in Swift 5.10 (SE-0364), began warning on a
  conformance of a type you don't own to a protocol you don't own unless marked `@retroactive`. Starting
  strict is the reversible choice — loosening breaks no one, tightening breaks everyone. **The relaxation
  path, if the rule ever chafes:** let the build's ROOT package (an application, which nothing depends on)
  adapt a foreign type to a foreign contract, while a library still may not. No diamond can form through an
  app, and its owner can delete their adapter the day a library ships one. Until a real program needs that,
  the answer is the one Rust gives: wrap the type in one of your own.

- **The safety/unsafe boundary — SWEPT, and the seam has since been MOVED (findings 1, 2, 9 closed).**
  The intended guarantee is that danger is isolated behind `unsafe`: nothing in safe kama should be able
  to produce UB, and a bug inside an `unsafe fn` is library-author territory. Every claim below was
  produced by compiling and running a probe under ASan/UBSan, never by reading — repros in the commit
  that lands this.

  **The root cause, which subsumed most of the individual holes — now CLOSED by the unsafe seam
  (findings 1, 2 and 9).** GOALS §3a said the safe surface never sees a raw pointer and that `unsafe { }`
  + `UnsafePtr<T>` guard the FFI boundary. In fact **only the dereference operator `p[i]` was gated**.
  Safe kama could freely *produce* a raw pointer (`addr(of:)`, a public `dataPtr()`, `cast<UnsafePtr<T>>`
  of an integer), *store* it in a field, and **call arbitrary C with it** — `extern fn` calls were not
  gated at all. Both programs below compiled; both are now rejected at compile time, by four independent
  rules in the first case. What the seam IS now lives in [SPEC.md](SPEC.md) and [GOALS.md](GOALS.md);
  what is left below is findings 3–8, 10 and 11.

  ```kama
  extern "<stdlib.h>";
  extern fn UnsafePtr malloc(usize n);
  extern fn void free(UnsafePtr p);
  fn int32 main() {
      UnsafePtr q = malloc(n: cast<usize>(64));
      free(p: q); free(p: q);        // ASan: attempting double-free. NO `unsafe` in this program.
      return 0;
  }
  ```
  and, with the only `unsafe` being an idiomatic "unsafe core, safe API" accessor a library author would
  reasonably write:
  ```kama
  type value Cell { UnsafePtr<int32> p;
      public ctor make(UnsafePtr<int32> p) { this.p = p; }
      public unsafe fn int32 get() { return this.p[0]; }
  }
  Cell c = Cell.make(p: addr(of: seed));
  { int32 tmp = 1234; c = Cell.make(p: addr(of: tmp)); }
  return c.get();                     // ASan: stack-use-after-scope
  ```
  No `View` is involved in the second — the whole `type view` escape apparatus that GOALS §3c says makes
  a borrow unable to dangle is simply bypassed by a plain `type value` with a raw field.

  **The distinction that decides each remedy:** *could a library author have prevented it with the tools
  kama gives them?* If yes it is an stdlib defect — fix the library, add a fixture, the language design
  is fine. If no it is a language hole and needs a compiler rule before the tag.

  | # | finding | class | size |
  |---|---|---|---|
  | ~~1~~ | ~~`extern fn` calls are ungated — double-free, zero `unsafe`~~ — **CLOSED**: calling an `extern fn` needs an `unsafe fn`, no scalar exemption | language | — |
  | ~~2~~ | ~~`addr(of:)` + an `UnsafePtr` field = general dangling-pointer factory~~ — **CLOSED**: `UnsafePtr` is contained; producing, holding and propagating one all need an `unsafe fn` | language | — |
  | 3 | ~~**`View::<T>.make` is a `public ctor`**~~ — **RESTATED, not closed**: the ctor is private and minting needs a `@viewable` grant, so safe kama cannot forge one. The length is still *trusted* — a type that owns the memory can hand out a truthful pointer with a false length | both | — |
  | ~~4~~ | ~~**view reseat** — nested block, loop body, and through a `ref View<T>` parameter~~ — **CLOSED**: a view may not be a `ref`/`out` parameter at all (fn, method and contract member), and a view local must root in a window, so there is no intra-function form left either | language | — |
  | ~~5~~ | ~~**resize invalidation** — `View` over a `DynamicArray` that grows~~ — **CLOSED**: the window rule forces the mint into a `borrow`, and the window freezes its host, so the `add()` that reallocs is rejected | language | — |
  | ~~6~~ | ~~**aliasing** — `bad(d: ref d, v: d.view())`, then `d.reserve(...)`~~ — **CLOSED**: a view argument roots through its receiver and is compared against every mutable argument *and* the receiver, which is where the sibling form `b.eat(v: b.view())` was hiding | language | — |
  | ~~7~~ | ~~**`reserve()` reallocs without bumping `mods`**~~ — **CLOSED, twice.** The counter now bumps in `growTo`, where the buffer actually moves, so every caller is covered at once. And `foreach` became a WINDOW, so growing the container mid-loop is a **compile error**: the mistake is unnameable rather than trapped, and the four repros moved `tests/trap/` → `tests/xfail/`. The counter stays as depth for the `unsafe`/FFI paths no static rule sees | stdlib | — |
  | ~~8~~ | ~~**the compile-time foreach-invalidation guard is dead code**~~ — **RETIRED**: the guard is gone rather than revived; the borrow window is the mechanism that replaces it | language | — |
  | ~~9~~ | ~~one `unsafe { }` disables definite assignment for the whole function~~ — **CLOSED by construction**: `unsafe` IS the function now, so relaxing locals is correct, and `out` params stopped being relaxed at all | language | — |
  | 10 | **an uninstantiated generic body gets no analysis at all** — unsafe gate, escape check, moves, definite assignment all deferred to instantiation. A package author ships `check`-green code and consumers get the errors | language, not UB | M |
  | ~~11~~ | ~~narrowing `cast<int8>(300)` → 44, silently~~ — **CLOSED**: a CONSTANT that does not fit is rejected at compile time, and a RUNTIME one now traps in every build, with `truncate<T>` (low bits) and `try cast<T>` (`Optional<T>`) as the two escapes. Record in [SPEC.md](SPEC.md) | wart | — |

  **Confirmed defended, by probe not assumption:** every arithmetic class (div0, mod0, `INT_MIN/-1`,
  shift width, float-cast, signed overflow — trapped in *every* build, `-fwrapv` in release); bounds on
  array/list/string/substring/view-index/view-slice/negative-index; dangling place-returns; use-after-move
  in a loop; the `export` rule under nesting; `parallel_for`'s write-capture rule, which sees a write made
  through a captured raw pointer; and `unsafe` does **not** leak into a generic body.

  **`type view` was the unfinished design under 3–6, and it SHIPPED** — a view answers *which* container
  it windows (the mint: a private ctor plus a `@viewable` grant) and *how long* the window stays open (the
  `borrow` scope). See [SPEC.md](SPEC.md#slices--spans--viewt-). Finding ③ is restated rather than closed,
  in the Working order above; ⑧'s dead guard is retired.

  What the survey behind it found, kept because it is the cost basis and not a recap: of 59
  `.view()`/`.slice()` sites only **11** are outside `tests/`, there are **zero** long-lived views in
  `lib/`/`prelude/`/`examples/`/`bench/`, and `examples/webgpu` holds no kama `View` at all. Of Rust's four
  borrow abilities, three cost kama nothing it uses; the fourth — storing a borrow in a struct — is
  *already* forbidden and worked around with borrowed raw-pointer fields: **37** `UnsafePtr` fields across
  the **18** `type view` declarations, of which 11 are `modsp` mutation counters and **26** are borrowed
  data pointers. That is finding ②'s shape, and it is why containment had to key on the type.

  **The remedy shipped: `unsafe fn`.** `unsafe` now marks the BODY (C#'s meaning, not Rust's), calling one
  is unrestricted, `extern` is gated at the CALL, and any expression, declaration or binding whose TYPE is
  or contains `UnsafePtr` may only occur inside one. Findings 1, 2 and 9 are closed; the record is in
  [SPEC.md](SPEC.md#what-requires-an-unsafe-fn--the-decision-table) and [GOALS.md](GOALS.md) §3a.

- **The unsafe seam — no `null` in safe kama.** Its own campaign, agreed while the `slot` work was in
  flight (which is where its customers came from: eight buffer-realloc sites now carry `= null` field
  initializers). **Two thirds shipped**: the raw pointer is spelled `UnsafePtr<T>`, and `null` is now
  rejected for every safe type in the STORE direction (declaration, field default, assignment) as it always
  was for `== null` — which is what "no `null` in safe kama" was actually asking for.

  What is left: a compiler-emitted **debug null trap** at the two `_inUnsafe` deref gates
  (`src/kama.cemit.cpp`, the raw index read and store), and `Optional`-returning **FFI wrappers** in
  `lib/std/ptr/`, its natural home.

  **⚠️ Measured by the boundary sweep: there is no memory-safety justification left for going further,
  and specifically not for the `Optional<UnsafePtr<T>>` proposal.** Three things came back from probing:

  - **Nothing null-shaped reaches a binary.** Dereferencing an `UnsafePtr` already requires `unsafe`, so
    null-deref UB is already inside the region the guarantee concedes. The type-keyed rule leaves **six**
    positions uncovered — call argument, `return null`, `Optional::Some(value: null)`, a module static, a
    field lvalue, an element lvalue — and all six pass `kama check`, but **clang rejects every one**
    (`error: incompatible pointer to integer conversion … from 'void *'`). They are therefore an instance
    of the tracked *"`kama check` does not type-check expressions"* gap, landing on the LSP and on an AI
    agent verifying its work — not on a shipped program.
  - **`Optional` has no unwrap.** `match` is the only way to open it — there is no `?` operator. *(This said a
    generic enum "rejects members"; that stopped being true once enums took members, and the maintainer has ruled that `Optional`
    and `Result` gained yes/no queries only — `isSome()`, `isOk()`, `0.9.613` — while taking one apart stays `match`.)* `unwrapPtr` is monomorphic
    for the old reason, and the compiler emits calls to it directly into C at **nine** sites, so its
    signature is a hard dependency of the `new`/`try new` lowering. Pervasive absence without an
    ergonomic unwrap means a `match` at every one of ~30 stdlib sites.
  - **The niche optimization is not a layout tweak.** `Optional<T>` is tag-then-union
    (`emitVariantStruct`, `:14472`) with no layout special-casing anywhere; the tagged shape is
    constructed and destructured *literally, by field name*, at ~25 emission sites. (One genuine upside if
    it were ever done: `Some` is tag 0, which today forces an explicit reset of zero-initialized
    `Optional` fields at `:15387` — `NULL == None` would delete that.)

  **So: `UnsafePtr` containment, above, is the cheaper and more direct route to the same goal.** Every
  genuine `null` in the tree (75/75) targets an `UnsafePtr`; if `UnsafePtr` can only be handled inside
  `unsafe`, `null` is confined by construction — no `Optional`, no niche opt, no unwrap ergonomic, no
  token deletion, no `tree-sitter` change. What remained was the honest FFI surface — **shipped `0.9.255`** as
  `std::ptr::nonNull` (SPEC § *`unsafe fn` — raw pointer memory access*). The count was **7**, not the 8 the row said: `kama_channel_new`
  never returns null (`kama_channel.h` panics on allocation failure), so it is honest as declared, and making
  it fallible would be a `Channel.bounded` API decision, not a seam fix. Three of the seven were UNCHECKED
  before the row (`Shared.adopt` wrote through an unchecked `malloc`; the process argv/envp builders handed an
  unchecked `calloc` result to a writer) — the row's payoff. `fopen`/`dlopen`/`getenv`/`realloc`/`mmap` are
  not declared at all, since kama routes them through `kama_*` seams that already return `bool` + an
  out-param or a `Result`. ⚠️ `lib/std/memory/*` is EMBEDDED in the compiler as prelude modules and cannot
  import a disk module (`import { std::ptr::nonNull }` there reports "does not export"); `Shared.adopt` reads
  its null through the prelude's own `GlobalAllocator.allocate` instead.

  **The `unsafe UnsafePtr<T> p = null;` field modifier and the token-level `null` ban are dropped**, and the
  reason is worth keeping: both existed to force raw-pointer declarations to be greppable, and the rename
  already did that by the type's own name. The `null` rule that shipped is keyed on the **declared type**
  instead of on lexical context, which is strictly better — it needs no new grammar and no lexical region
  around a declaration, and its blast radius across `lib/` and `prelude/` was
  **zero**, because every real `null` in the tree already targets an `UnsafePtr`. Reopen only if a case
  appears that the type-keyed rule cannot express.
  - **It no longer owns iterator laundering — that shipped on its own.** The two were folded together on
    the argument that the honest fix *was* the seam, because making the iterators `type view` "is not a
    local fix": `Iterable<T>.iterator()` returns a *contract value*, so the iterator would box (heap
    ownership of a borrow), rejecting `View<T>`'s conformance and taking `sort` with it. **That premise was
    wrong.** `foreach` never dispatches through the contract — `emitForeachIterator` resolves
    `iterator()`/`iterMut()` structurally and emits direct monomorphized calls, and `sort` takes a `View<T>`
    directly, not an `Iterable`. Nothing boxes on that path, so all 17 borrowing iterators became `type view`
    with **zero compiler changes**. What is left for the seam is what it was always really about: saying that
    a raw pointer is raw.

- **`kama check` does not type-check expressions — so it reports OK on code that will not build.**
  `int32 x = "oops";` passes `check` and exits 0; only `kama build` rejects it, via the C compiler
  (correctly located, since the emitted C carries `#line`). What `check` *does* catch is name
  resolution, unknown functions/methods/types, named-argument mismatches, and ownership/move and
  serde analysis — a useful fast subset, but not the verdict its name suggests. It also owns the last
  residual of the `export { … }` rule: every position that *names* a type is checked, but an expression
  that never names one (`v.iterator().next()`, reaching a non-exported iterator through inference) is not a
  declaration at all, and catching it means knowing an expression's type. This matters most to
  the two consumers that surface `check`-class diagnostics and nothing else: an **AI agent** told to
  verify its work, and the **LSP**, which shows a clean buffer for a file that will fail to compile.
  Documented rather than hidden ([agents.md](agents.md), `usage()`, `agents/AGENTS.md`) and pinned by
  `tools/check-agents.sh`, which asserts the caveat still holds — so closing this gap will *fail* that
  guard and force the claim out of all three. Real expression type checking in the front end is a
  campaign, not a fix.

- **Unicode module (post-1.0).** The shipped `string` core is UTF-8 bytes + `.chars()` codepoints with
  **ASCII** casing/whitespace. `std::unicode` exists since `0.9.506` with NORMALIZATION (SCRAM's
  SASLprep needs NFKC), generated from one pinned UCD and held to its NormalizationTest.txt; what remains for it is
  Unicode-correct casing + whitespace, and an eager `DynamicArray<string>` collect for `split` (the lazy `Split`
  iterator ships today). Its tables reach only a program that imports it — a module's C is included by the TUs
  that call it — so a table in `std` costs an MCU build that does not import it nothing.
  **Grapheme-cluster segmentation belongs here too.** `substring` traps on a split *codepoint* and
  `floorCharBoundary`/`truncate` snap to one (SPEC § *Strings*), which guarantees valid UTF-8 but **not**
  visually intact text — a boundary cut can still split an `e` + combining accent, an emoji ZWJ sequence
  or a flag. Cluster boundaries are defined by UAX #29 and need the `Grapheme_Cluster_Break` property per
  codepoint, i.e. a data table — not a bit trick. A cheap partial version (range-checking the combining
  diacriticals) would be wrong for emoji, flags, Hangul and Indic while *looking* like a guarantee, so it
  is deliberately not shipped. Same stance as Zig, and utf8everywhere points at ICU for it. When it ships, it is
  `std::unicode`'s, generated from the same pinned UCD and tested against its GraphemeBreakTest.txt.
- **Stdlib layering — settled.** The prelude-vs-`std::`-vs-primitive split is principled and
  documented in [FLOOR.md](FLOOR.md) § "What is floor, and what is an `import`"; nothing is mis-placed. `Atomic`
  riding in `std::concurrent`, which needed pthread, is answered: std builds on bare metal since `0.9.881`
  (SPEC *Building*). Two decisions stand:
  - **No GPU module in std, by decision** (2026-10-16): a safe WebGPU binding and a window are first-party
    packages, `@kama/gpu` and `@kama/window` (KR-25, KR-26), and the C seam left std in `0.9.652` to become the
    WebGPU example's own platform layer (§8).

  Decided NOT to add a convenience-import of the common containers — explicit per-symbol imports stay.
- **Format/interpolation follow-ups (on the shipped `std::fmt` substrate).** Interpolation, format specifiers,
  `@generate(Formattable)`, and tagged strings all ship (SPEC), on every subject including a generic and an
  `enum` (0.9.246 — see *Derive follow-ons* above). Settled by the audit (2026-09-07). Shipped 0.9.226: combining a
  base marker with width/flags (`${n:08x}`). Not offered, by SPEC: a custom fill character and center-align. A
  quoted `${x:?}` rendering is KR-222 ([§2](#s2-quoted-format)); today `${x:?}` is a lexical error.
  Still open here: per-derive `@skip(Formattable)` / `@skip(Serializable)` for redaction (today `@skip` is one shared boolean —
  parameterize `FieldInfo::serSkip` to a per-derive set when a concrete case appears). Tagged-string *typed
  holes* (Model B) shipped at `0.9.512` as `Template<C>` (SPEC § *Tagged strings*). `html` returning a distinct
  `SafeHtml` instead of a `string` is **genuinely optional** for std: a tag may return any type, so a web
  framework that composes escaped fragments defines its own safe type, while std's `html` is the one-shot
  escaper. An **ORM in std is a NON-GOAL** (user, 2026-10-01): mapping a type to a row — fields to columns,
  generated `INSERT`/`SELECT`, rows decoded back — is a library's job above std, built from `@generate`'s field
  walk, the `SqlParam` contract and a driver's row decoding. std ships the parameter layer only. Regex is a separate campaign. `string + <number>` stays a compile error — a **non-goal**: `"${x}"` is the one way to render a value (SPEC § *Interpolation*), and the emitter's message says so.
- **Full `expose` (2.0).** The minimal `expose fn` free-function C-ABI boundary ships today (SPEC + §8
  hot-reload); the **full `expose`** — richer wasm module exports + the scripting host interface — stays 2.0 (§7).

  What is actually missing on the wasm half, measured 2026-08-23 rather than assumed. An `expose`d
  function **is** a real wasm export (`WebAssembly.Module.exports()` lists it), so an embedder that
  instantiates the `.wasm` directly can already call it — and never runs `main`. What does **not** work is
  reaching it off the generated JS as `Module._add`: that needs `-sEXPORTED_FUNCTIONS`/`-sMODULARIZE`,
  and kama emits a PROGRAM (shebang, runs `main`, exits), not a library. `tests/expose_basic.kama` claimed
  the `Module._add` form worked; it never did, and its comment now says so.

  ⚠️ **This row owns a constraint from `0.9.63`.** Every wasm build now sets `-sEXIT_RUNTIME=1`, because
  without it node's graceful teardown deadlocks against V8's background threads (see the comment at the
  flag in `kama.driver.cpp`, and `run_tests.sh`'s watchdog history). A *module* artifact must keep its
  runtime alive after `main`, so shipping this work means making that flag conditional again — on the
  artifact **kind** (program vs module), never on which library the program happens to use, which is the
  keying that was wrong before.
- **Derive follow-ons — SHIPPED `0.9.234`–`0.9.246`** (SPEC § *Derives* carries the surface; this entry keeps
  only the verdicts, which is what a shipped row leaves behind). Every subject derives now: a generic type
  **per instantiation** and **conditionally on its fields** (the implicit conditional conformance Rust writes
  as `impl<T: PartialEq>`; the use site names the field that disqualified an instance), a tagged `enum` and a
  payload-less one **per tag**, and a generic `enum` by both rules at once. The prelude's `Optional`/`Result`
  carry `@generate(Equatable, Hashable, Formattable)`.
  Four **non-goals** were settled on the way, each because something already answers the need:
  - `of`/`zero` on an `enum` — a variant IS its own memberwise constructor (`Shape::Circle(r:)`), and `zero`
    names no variant. Refused, with that as the message.
  - `Serializable` on the prelude's `Optional` — an `Optional` FIELD already has a wire form (the inline
    `null`/value case), so a derived `{"tag":"Some",…}` would be a second form for one type.
  - A `Copyable` derive — a value/view copies by kind, and a resource's `copy` ctor is an ownership decision
    no field walk can make (a memberwise copy of a raw handle double-frees).
  - A payload-less enum's wire form is a bare string (`"Green"`), not `{"tag":"Green"}` — it is a name, not a
    record, and the shape is fixed per TYPE so a schema still reads cleanly.
  ⚠️ Two lessons worth more than the feature. The refusal on an enum ("accepts only Serializable,
  Deserializable") was not a judgement about enums but a SECOND attribute parser holding a stale copy of the
  accept-list — the four newer derives were not unsupported there, they were unknown to a copy nobody grew.
  And the first shape a newly-legal feature opens is the one no fixture covers: `@generate` on a generic
  became legal at `0.9.239` and a derived template that *nobody instantiates* then failed to compile, because
  the uninstantiated-template probe asked an opaque `T` whether it conformed and three rules answered "no"
  (`0.9.240`).
- ~~**`INT32_MIN` has no direct spelling.**~~ **Fixed.** `-2147483648` folds the negation into the
  literal at parse time (Rust's rule): the magnitude is one past INT32_MAX so the literal alone is
  rejected, but under a unary minus it fits exactly. It previously did not work at all and for an
  unrelated reason — the emitter wrote `--2147483648`, which the C compiler reads as a pre-decrement.
  Guarded by `tests/int_literal_min.kama`.

  ~~**Same family: a SUFFIXED literal is not range-checked against its own suffix.**~~ **Fixed** as
  milestone 5b-C, the same rule at every width: a magnitude one past the maximum parks and the `MINUS`
  claims it, anything larger is rejected at the literal. The brief filed this as a latent hole because the
  corpus is clean — 885 suffixed literals, none out of range — and that was half right. `300i8` really was
  only latent. But the NEGATIVE boundary was a live bug: `-128i8` narrowed to -128 at parse time, the
  minus then negated an already-negative node, and the emitter wrote `(--128)`, which C reads as a
  pre-decrement. INT8_MIN/INT16_MIN/INT32_MIN/INT64_MIN had no suffixed spelling at all, and `kama check`
  passed the file — only clang objected. Guarded by `tests/int_literal_suffix_min.kama` and three
  `tests/xfail/int_literal_suffix_*` fixtures.

- **Unresolved type names — one residual: GENERIC ARGUMENTS.** Declared type names are now checked
  (`checkDeclaredTypes`, a single-visit walk at the tail of `collectProgram`), so a misspelled or unimported
  type in a parameter, return, field or variant payload is a kama-level error instead of a C-level
  `undeclared identifier` against generated code. What is still unchecked is a type name *inside* a generic
  argument — `DynamicArray<Bogos>` — because `checkTypeResolves` early-returns on `type->genericArg`.
  Recursing into `genericArgs` (as `addTypeRef` does in kama.query.cpp) is the natural phase 2, but it
  widens the surface onto comptime size expressions, defaulted allocator args and bounds, so it wants
  its own sweep. Guarded today by `tests/xfail/unknown_type_{local,param,return,field,method_param,
  variant_payload}` + `unimported_type_param`, and by `tests/decl_type_check_guards.kama` for the three
  shapes the pass must NOT reject (a generic free fn's own params, `This`, a `sig` used before its file).
- **Contract conformance now IS checked when a value is bound to a contract** (0.9.105) — recorded here
  only because the shape of the miss is worth not repeating. The argument hand-off skipped the KIND rule
  for a contract destination, correctly (a contract admits every kind by design, which is what makes
  `hashVia(h: 22)` over a primitive a shipped feature) — but nothing was put in its place, so the one
  position that skipped the kind check checked nothing at all. ⚠️ And the diagnostic that DID exist, in
  local-declaration position, was the emission cascade's fall-through `else`: it fired only for a value
  `exprClass` cannot type, so it caught a plain enum and let every non-conforming CLASS through to the
  branch above it, which emitted `Plain__as_Hashable` for clang to discover did not exist. **A check that
  only sees what its neighbours could not classify is not a check** — and it read as one for as long as
  nobody wrote the class case down. Pinned by three `tests/xfail/contract_*_nonconforming.kama`.
- **Class-to-class mismatches are a DIAGNOSTICS defect, not a soundness one.** `D d = c;`, `return c;`
  where `D` is declared, and `take(d: c)` all fail — but as a *C-level* message about mangled names, on a
  kama line. C never assigns between two struct types, so clang refuses them and nothing wrong-typed
  reaches a running program. Deliberately scoped OUT of the type-identity rule (0.9.103) for that reason.
  ⚠️ **`return this;` in a fallible ctor** (instead of `return Result::Ok(value: this);`) is the same
  defect reached from the ctor path: it emits `__ret_0 = self;`, a `G*` into a `Result<G,Err>`, caught
  only by clang.
- **`UnsafePtr<A>` into `UnsafePtr<B>` is unchecked by kama.** Probed 2026-08-28: `UnsafePtr<int32>` into
  `UnsafePtr<int64>` compiles with a clang *warning* and runs, which is a genuine width hole (eight bytes
  read from a four-byte allocation). It sits inside `unsafe fn`, which is the sanctioned trusted region,
  and the two C spellings differ so clang does see it — hence tracked here rather than in the identity
  rule, which covers only types that SHARE a spelling.
- **Capturing closures — sized, not scheduled (audit verdict, 2026-09-07).** The shape a UI event table wants
  today is a generic functor: `type contract Handler<E> { fn void call(E e); }`, one `type resource` per handler
  carrying its captures as fields, stored as `Owned<Handler<E>>` in the table — the comparator twin
  [SPEC.md](SPEC.md) shows under *Ordering comes from a contract*. A closure is SUGAR over exactly that: a lambda
  expression with an explicit capture list (`give`/`copy` per capture — no lifetime tracking, so by-move or
  by-`Shared` only) lowering to a synthesized resource plus the conformance, with the sink staying a contract
  (inlinable, monomorphized) rather than a function pointer. Size **L**: grammar, the capture-ownership rules,
  a synthesized type per lambda, and the diagnostics for a capture that escapes. The functor answers the need;
  the sugar is wanted when a real event table is written by hand and its boilerplate is measured — not before.
  **Measured (2026-09-07, `tests/functor_event_table` and `tests/functor_by_ref`):** both forms compile and
  dispatch today with nothing added — the stored table through `Owned<Handler<E>>`, and the lent visitor
  through a `<V: Visitor<T>> ref V` bound with its state read back after the call, which is the case Rust
  spends borrowed captures on. The boilerplate a closure would erase is four lines per handler (the type
  header, one ctor, the conformance, a field per capture) around one line of behaviour; what it would NOT
  add is a borrowed capture, since neither spelling has lifetime tracking. Two verdicts written with it:
  the prelude ships no `Callable` family (an arity ladder without variadic generics; a callback signature
  is the library's contract), and the sugar stays deferred by the maintainer's ruling — SPEC § *Ordering
  comes from a contract* carries the idiom.
  (The row that sat in NOW as "No capturing closures" is gone: this is its verdict.)
- **`int128` — non-goal; the wide product shipped (0.9.231).** `__int128` exists in clang and gcc on 64-bit
  targets only (not MSVC, not gcc on thumbv6m), so a kama `int128` would be a numeric type that exists on some
  targets, which the fixed-width position forbids. What reached for it — a `Fixed<int64>` backing's
  intermediate product, Lemire's unbiased range — needs the PRODUCT: `std::num::mulWideU64`/`mulHighU64`/
  `mulWideI64`, four 32-bit limb multiplies in plain unsigned arithmetic on every target. Both consumers are
  now *optional* follow-ons, recorded beside their code.
- **Explicit SIMD — SHIPPED 2026-08-31**, all three stages. The record of what the surface IS lives in
  [SPEC.md](SPEC.md) (*Explicit SIMD*); this entry keeps only the MEASUREMENTS behind it, because each one
  cost real time to obtain and every one of them contradicted an assumption someone held first.

  - ⚠️ **`std::math` already auto-vectorizes on native, and beats hand-written SIMD.** `fadd.4s` loops,
    and clang de-interleaving AoS to SoA so `dot` and `Mat4.transform` run four at a time. A hand-written
    explicit-SIMD cross product measured **65% SLOWER** than the scalar source for exactly that reason.
    So `Simd` is **not** "SIMD for a language that had none", rebuilding `std::math` on it is rejected on
    measurement, and the docs say so where an author would reach for it.
  - ⚠️ **`ext_vector_type` is a silent miscompile under gcc** — ignored with a warning, leaving a
    ONE-LANE scalar. `vector_size` is the only portable spelling; `__builtin_shufflevector` works on
    both, so only the type ever needed a seam.
  - ⚠️ **gcc has no `__builtin_elementwise_*`**, and treats the name as an *implicit function
    declaration* — a warning, the same shape as above. Elementwise ops are written as per-lane loops,
    which both backends fold to the branchless vector form.
  - ⚠️ **`-fno-math-errno` is what lets a per-lane libm loop vectorize.** With it, `sqrtf` per lane folds
    to `fsqrt v0.4s` on gcc and clang; without it neither folds. macOS defaults to it and Linux does not,
    which is how a host reading came to disagree with the container's. **The driver passes it on every C
    compile since `0.9.256`** (kama reads no `errno` after a libm call; results are bit-identical), and
    `check-simd-type.sh` mirrors it. `floor`/`ceil` fold (`frintm`/`frintp`) with or without it — only
    `sqrt` has the errno side effect. `sqrt`/`floor`/`ceil` are NOT in `kama_runtime.h` for a different
    reason — it is freestanding, and they need libm — so they are `KAMA_SIMD_MATH` in `kama_math.h`,
    emitted beside a FLOAT lane batch's `_FUNCS` (an integer batch has no such methods; SPEC § *Explicit
    SIMD*). Both guards assert the fold by opcode name: `fsqrt|frintm|frintp` / `sqrtps|roundps` on native,
    `f32x4.sqrt|floor|ceil` on wasm.
  - ⚠️ **UBSan does not instrument vector arithmetic.** Same build, same flags: a scalar `int32 MAX + 1`
    trapped and the identical addition in a lane wrapped. The overflow check for signed lanes is emitted
    by the compiler because nothing else supplies it.
  - ⚠️ **A mask must carry `T`.** A comparison's lane width follows its OPERAND's — f32x4 gives 4-byte
    lanes, i16x8 gives 2-byte — identically on gcc 13.3 and clang 18, so a bare `Mask#(N)` has no C type.
  - ⚠️ **Probe design, which went wrong three times across two sessions.** A SIMD claim is invisible to
    exit codes, so the instrument is everything: never measure at an ABI boundary (AAPCS64 passes
    `struct{float x,y,z,w}` in four separate registers), never let the kernel be constant-foldable or
    dead, keep every lane of the result live or the compiler deletes the others, and remember that Apple
    writes `fadd.4s v0, v0, v1` where GNU writes `fadd v0.4s`. The rules live in the headers of
    [tests/support/simd_probe.kama](../tests/support/simd_probe.kama) and
    [simd_type_probe.kama](../tests/support/simd_type_probe.kama), beside the probes they constrain.
  - ⚠️ **A guard's negative control depends on what it measures.** `check-simd-native.sh` can use `-O0`,
    because it measures AUTO-vectorization. `check-simd-type.sh` cannot: an explicit vector type emits
    vector instructions at every optimization level, so its control is a scalar-only program the pattern
    must not match.

  Not built, and each is a decision rather than an omission: **widths above 128 bits** wait for the
  CPU-tuning knob (§9) — no AOT language ships wider lanes without a build flag, so this is parity, not a
  gap; **per-ISA intrinsics** are a declared non-goal, being the half every surveyed language keeps
  `unsafe` or experimental. (**`sqrt`/`floor`/`ceil` on a lane batch** shipped `0.9.256` through the
  `kama_math.h` seam, with the wasm leg's opcode-level proof — the `-fno-math-errno` bullet above.)

  ⚠️ **On the 1.0 tag:** the row is done, so the question it raised is closed — nothing here was
  source-breaking, and the surface is additive.

- **UBSan's `function` check is disabled suite-wide, for a REASON — not an oversight** (`run_tests.sh:60`).
  It is a false-positive suppression, not a masked bug: kama's dispatch stores every slot as
  `Ret (*)(void* self, …)` and calls the concrete `Ret C__m(C* self, …)` through it. That type-erased
  `self` is ABI-identical — it is how essentially all C OO dispatch works — but the `function` sub-check
  enforces exact function-pointer type identity, so it would flag *every* contract call. Every other UBSan
  check (integer overflow, null, bounds, alignment, …) and all of ASan stay on. The residual risk is narrow
  and real: a genuine slot/signature mismatch is not caught *by UBSan* (the emitter builds both sides, so
  one usually fails to compile). If that coverage is ever wanted back, the route is emitting a per-slot
  typed thunk — `static Ret C__m__thunk(void* self, …)` that casts and calls — which makes the pointer
  types exact and lets the check be re-enabled — but that buys nothing (the emitter generates both sides
  of a slot from one declaration, so a real mismatch fails to compile) and adds an indirection to every
  dynamic call, which is the wrong trade for the embedded and hot-path targets. **DECIDED 2026-08-12: the
  exemption is permanent, and [SPEC.md](SPEC.md) now says so** in the numeric-safety/sanitizer section,
  including the guidance that a user building under `-fsanitize=undefined` should pass
  `-fno-sanitize=function`. Closed — kept here only so it is not re-diagnosed as a hole a third time. The one
  reason that would reopen it, noted 2026-10-30: the ruling weighed UBSan alone, and clang's CFI
  (`-fsanitize=cfi-icall`) would REFUSE these calls rather than report them, so a CFI build is where the typed thunk
  would earn its indirection.
- **Non-goal — function / constructor overloading.** Deliberately not planned: it conflicts with "one way to do
  a thing," and **named parameters** already cover the disambiguation overloading is usually reached for.
  **Operators are the sanctioned exception** — a type may carry several `operator*` distinguished by operand
  type (`mat*vec`, `mat*mat`), matching C++/C#/Rust. Reopen only if a concrete case shows named params can't
  express it.

- **The release tier's signed-overflow rule was toolchain-dependent — FIXED 0.9.125.** Kept here because
  the shape recurs: a flag interaction that two of three toolchains agree on reads as settled. The driver
  passed `-fsanitize=signed-integer-overflow` in BOTH tiers, keeping it in release only for
  `INT_MIN / -1` (which `-fwrapv` does not define), on the assumption that `-fwrapv` suppresses it for
  the ordinary ops. ⚠️ **Measured: that holds on Ubuntu clang 18.1.3 and gcc 13.3, and NOT on Apple clang
  21.** So a `--release` `int32 MAX + 1` trapped on macOS and wrapped on Linux from one source — and
  worse, every signed add carried `adds; b.vs; brk` and every multiply `smull; cmp; b.ne; brk`, against a
  bare `add`/`mul` on Linux. The performance invariant at the top of ROADMAP.md was false on macOS.
  Fixed by making the sanitizer debug-only and emitting the `TYPE_MIN / -1` check
  (`kama_sdiv_i32`/`_i64`, tested on the OPERANDS because `INT64_MIN / -1` overflows a result check).
  ⚠️ It went unnoticed because nothing could see it: `tests/trap/` builds debug only, and
  `tests/trap/intmin_div.kama` even STATED the release behaviour in its own comment without ever testing
  it. `tools/check-release-arith.sh` now asserts the semantics *and* the zero cost in a real release
  build.

- **Found by porting a game to kama** (2026-08-31). Six of these defects are now
  fixed: a multi-module library not being consumable as a dependency, the output being named after the
  alphabetically first source file, absolute dependency symlinks, three stale claims in the WebGPU
  example, and — in `0.9.128` — the two recorded below. They are kept together because how they were found
  is the point: every one was found by someone *using* the language rather than by the corpus, and not
  one of them had a fixture that could have caught it. ⚠️ **Two of the six turned out to be bigger than
  their report** (the `comptime` export was a whole unwired subsystem; the frame loop was a seam gap, not
  an example typo), which is the argument for probing a user's report rather than patching its sentence.

  - **A module-scope `comptime` constant could not be exported — FIXED 0.9.128.** Kept as a record
    because probing it found something much larger than the report, and the shape recurs. It was
    filed as "naming a `comptime` in `export { }` is rejected", and the plan was to decide between
    fixing the doc and fixing the compiler. ⚠️ **Neither resolution was available: the probe found the
    subsystem had never been wired at all, and returned FIVE different answers for one declaration.**
    Same file: works. Sibling file in the same module: `kama check` says OK, `kama build` emits invalid
    C. Another module, qualified: same — check OK, clang fails. `import`: "does not export". `export`:
    "no such top-level declaration".
    - **The cause.** `declFileOf` and the export/import membership tests consulted seven registries,
      none of which hold a module-scope declaration — so the file rung could not see a module variable
      and waved through every cross-file reference. And a `comptime` lowered to `static const` in its
      declaring unit's own `.c`, so no other translation unit had anything to link against. Both halves
      were invisible to `kama check`, which folds the program into one unit.
    - **The fix.** A module `comptime` is now emitted into the shared header (`static const` — one
      addressable copy per TU, which is right for an immutable value and violates no ODR), joins the
      export/import membership sets, and resolves through `resolveModuleVar` — the same alias/qualifier
      search `resolveFuncImpl` does — at all three of its use sites, so an imported or module-qualified
      constant can also size an `InlineArray` and be addressed. A mutable module `static` is now
      **rejected at the export list with its own sentence** and gets the file rung too, which turns the
      remaining silent miscompile into a diagnostic.
    - **One nuance left open, unprobed.** Only an *exported* constant moves to the header, so a private
      `comptime fn` table still lives in one unit — but an exported one is `static const` in every TU
      that includes the header. An ordinary constant is dead-stripped where unused; a `@section`-placed
      one on an MCU may not be. Genuinely optional, remedy decided (the audit, 2026-09-07): a `static const` per TU is what a `@section`
      placement needs anyway, and a single link-time copy — if ever wanted — is one definition plus `extern`
      declarations, not a retreat from the header.
    - ⚠️ **The lesson, which is the reason this entry stays.** The report named the narrowest visible
      symptom. Had it been taken at face value — add the name to one membership set — the export would
      have been accepted and the program would still have failed in the C compiler, and the fixture
      proving the fix would have been a single file, which is exactly the shape that could not catch
      any of this. **A cross-file claim needs a cross-file fixture** (`tests/mod_export_const.d/`).
  - **`examples/webgpu/triangle.kama` had an unbounded-allocation frame loop — FIXED 0.9.128.** The
    example now reads `surfTex.status`, treats `Occluded`/`Timeout` as skip-the-frame, reconfigures only
    once per `Outdated`/`Lost` invalidation, stops on a 600-frame failure streak, and **sleeps on every
    path that returns without presenting** — through a new `kama_gpu_sleep_ms` on the `std::gpu` seam
    (native sleep, web no-op, because the browser owns the rAF loop). The seam function is deliberately
    an unconditional sleep rather than `glfwWaitEventsTimeout`: a throttle that can return early on an
    event is not a throttle, and this function exists because a loop lost its only throttle. The record
    of what went wrong, kept because the shape is general: when
    `wgpuSurfaceGetCurrentTexture` yields no texture the example reconfigures the swapchain and returns
    **without presenting** — and vsync, its only throttle, applies only to a presented frame. So the path
    runs at unbounded rate, allocating a swapchain per iteration. ⚠️ The trigger is trivial and permanent:
    `Occluded` (a wgpu-native extension the example never consults, not one of `webgpu.h`'s six statuses)
    is returned with a NULL texture whenever the window is not visible — another window in front is
    enough. The program reached 15.6 GB resident and took a machine down through the kernel watchdog,
    twice. ⚠️ **The language half is the larger point, and it promoted a row** — see the safe `std::gpu`
    wrapper in [§8](#s8). Nothing in kama could have caught this: the allocation is inside wgpu-native,
    reached through `UnsafePtr` handles carrying no RAII, so there is no kama object, no destructor and
    nothing for `@noheap` to see. ⚠️ **But be precise about which half would have caught it** — the
    original framing, and this entry's first draft, both said RAII, and that is wrong. RAII would not
    have helped: the leak is wgpu-native's swapchain, triggered by ignoring an untyped `status` int. What
    prevents *this* bug is a **typed acquire result** whose error enum names `Occluded`. RAII prevents
    the *other* leak in the same file — five hand-written `wgpu*Release` calls per frame, all on the
    happy path, which any later early `return` would leak. Two halves, two different bugs, and a wrapper
    wants both.
  - **Build settings did not propagate from a dependency — FIXED `0.9.165`-`0.9.168`.** See the
    as-shipped record below (*The build-settings campaign*).
  - **The `std::gpu` seam is half-built.** `kama_gpu_pump` calls `glfwPollEvents()` and **discards the
    queue** (the web pump is `{ return 1; }`), so there is no keyboard, mouse, wheel, pointer-lock,
    resize, focus or gamepad on either target; and the surface is configured at a hardcoded 512×512 with
    no way to learn the drawable size. A size accessor is a few lines. Whether the input *library* above
    that seam is kama's or an engine's is the more arguable half, but a window seam that polls events and
    throws them away is not finished. **Now split across two rows** — the size accessor and the handle
    RAII ride the safe-wrapper row, and input is its own (`std::input`, a peer of `std::gpu`). ⚠️ The
    arguable half has an answer now: an engine built on kama **derives its own window** and
    duplicates ~60 lines of surface-derivation out of `kama_gpu.c` to get keyboard and mouse, which is
    the outcome a seam that throws its events away forces on everybody.

- **A second audit of kama in use (2026-09-01), triaged against this tree.** Everything below was
  REPRODUCED here before being scheduled — a report names the symptom, and three times running the
  shape underneath it has been different. Find an entry by its text, never by a remembered number.
  `@noheap` transitivity has also been verified by behaviour, on `0.9.132`, in a program built
  outside this tree.

  - **A contract member returning a type declared BESIDE the contract — FIXED `0.9.134`.** ⚠️ **It was
    FIVE sites doing the same partial swap, not one bug.** A contract's member signatures are rendered
    under the CONTRACT's own name-resolution scope — its imports, not the implementing unit's — and five
    places did that by hand, each moving three of `NsCtx`'s four fields and leaving `unitPath` pointing at
    the other file. That is not a cosmetic omission: `checkReach` decides the per-file import rung by
    comparing exactly that path against the file being walked, *precisely so it can tell "these imports
    belong to a different file"*. A stale path made the two agree, so `Thing` was judged against the
    contract's own imports — and a file does not import what it declares, so the implementer was told to
    `import { Thing };` a name its line 1 already imported. Only a member returning a USER type could
    reach it, which is what made it look like a type-system bug.
    - ⚠️ **Four of the five were found by fixing the first four.** The repro moved its diagnostic from
      `impl.kama` to `main.kama` twice as each site was closed — `contractSigOf`, `emitClassInterfaceVtables`,
      the refinement-thunk loop, `emitInterfaceTypes` (which had no reseat at all) and the
      contract-value return-type path. Each time the answer was to instrument `checkReach` and read
      `nsUnit` against `refFile`, never to guess the next one. They are one `ScopedContractNs` now, which
      also carries the diagnostic file — so a sixth site cannot get it wrong.
    - ⚠️ **The misattributed diagnostic was the same bug, not a second one.** It named one file's path
      with another's LINE (`impl.kama:9`, where line 9 of that file is a closing brace and line 9 of the
      contract's file is the member) — because the scope had moved and the diagnostic file had not. It
      cost a bisection to find; it cost one line to fix.
  - **A module `comptime` cannot be interpolated — FIXED `0.9.134`, and it was neither of those things.**
    Reported as comptime-specific and interpolation-specific; it is a MODULE-SCOPE name failing as a
    method RECEIVER. Interpolation only lowers `${X}` to a method call on the value, so a module `static`
    failed identically — the half nobody reported — and so did a direct `X.toString()`. One missing
    lookup: `receiverScalarCType` and `receiverTypeNode` consulted locals and bound `comptime` parameters
    but never `_moduleStatics`, though a module name resolves the way a module function does
    (`resolveModuleVar`). A module-scope name now behaves identically to a local at that site, verified by
    the two producing the same diagnostic for the same mistake.
    ⚠️ **The line number fixed itself.** "at line 1, column 0" was not a separate defect: resolution
    failed, so the error came from a node carrying the constant's declaration line. What was worth fixing
    on its own is the message, which was four words with no subject — it now names the receiver, which is
    the general rule that stops the next one costing forty minutes.
  - **A `fnptr` in a field or a module `static` cannot be CALLED — FIXED `0.9.134`.** ⚠️ Filed as four
    failures; two did not reproduce (binding into both places already worked), so it was one defect with
    two arms: `emitInvocation` recognised only a bare LOCAL of signature type, so a `static` call fell
    through to "call to unknown function", and a field call reached METHOD dispatch and was reported as a
    missing method. Both arms added; the field arm is checked last, after every real method has failed to
    resolve, so a field can never shadow a method. The callback registry — install now, dispatch later,
    re-bind in between — now has a spelling ([tests/fnptr_stored.kama](../tests/fnptr_stored.kama)), and
    SPEC's `fnptr` section says so.


  - **The real-time cluster stopped being an argument and became a number.** Because kama cannot run on
    the CoreAudio thread, a synth runs on the frame loop and feeds the device through a ring — so
    stall tolerance IS latency, and the two cannot be traded. A macOS session logged **326 underruns** at
    a 170 ms queue; deepening it to 683 ms fixed occlusion outright and still left **~290 during window
    drags**, because `glfwPollEvents` blocks inside a nested run loop for the whole drag while the
    producer never runs. The audio thread keeps running throughout — that is *how* the underruns were
    counted. Their conclusion, and it looks right: moving the synth into the device callback "fixes the
    case completely, and nothing else does", which needs the foreign-thread row to be safe at all, the
    `@noheap` transitivity that shipped for the guarantee to be real, and the panic-policy row before it
    can ship — a bounds miss in a mixer currently aborts the process from a thread nobody can see.
  - **Build settings — SHIPPED `0.9.165` through `0.9.168`.** Their two complaints and one more this
    campaign found, with the reasoning that is worth not re-deriving:
    - **A project tier had to come first.** `cflags`/`ldflags` existed only under `select.TARGET.<NAME>`,
      and a target is matched BY NAME — so `--target aarch64-linux-gnu`, an anonymous triple, matched no
      entry and got none of them. Decisively: a DEPENDENCY cannot know how its consumer spells the
      target, so propagation alone would have been half-dead on arrival.
    - **Per-manifest resolution, then concatenation.** Each manifest resolves under its own precedence
      and only then are the lists joined, because `link`-REPLACES applied globally would let a dependency
      delete the consumer's `-lm` — adding a dependency could break your link.
    - **Read from the `.kama/deps` VIEW, not from `kama.lock`**: the view is flat and already transitive,
      and `kama.local.json` `overrides` repoint it without touching the lock, so a lock-driven walk could
      read settings from a dependency other than the one being compiled.
    - **The negative half is the load-bearing one.** A rule that propagated everything would pass every
      positive test. A dependency cannot reach the consumer's `cc`/`ar`/`sysroot`/`runtime`/`subsystem`,
      cannot impose `no-heap` (it changes what compiles, program-wide), cannot demand a `webgpu` SDK
      download, and cannot contribute a RELATIVE `-I` (it would resolve against the consumer's working
      directory and silently find the consumer's own `include/`).
    - **`emSettings` is an object, and the value's SHAPE decides its kind** — an array unions, a scalar
      is last-wins with the project winning. An array of raw `-sFOO=1` strings would have been `cflags`
      with extra steps, and the merge is the entire point: emcc is last-wins, so kama's own
      `-sEXPORTED_RUNTIME_METHODS` (emitted after the project's `cflags`) silently beat any project that
      set the same key — while simply moving the project later would have dropped the two names the
      stdlib's JS glue needs. ⚠️ Two dependencies disagreeing on a scalar must be recorded and reported
      AFTER the project merges: reporting during the walk refuses a manifest that had already settled it.
    - ⚠️ **`OUTPUT=OBJECT` with more than one translation unit was UNREACHABLE**, found writing the
      guard. The arity check sat in the single-invocation arm and counted `cFiles`, but two inputs mean
      `nJobs > 1`, so such a build took the per-TU path, compiled each input, and "joined" them with a
      command still carrying `-c`. No diagnostic, and an artifact nobody can use. Reachable before this
      campaign, via `needsGpu`.
    - ⚠️ **The reproducible-float fixture would have been VACUOUS.** It reproduces only under
      `--release`: in debug, `a * b + c` is emitted as `KAMA_ADD(KAMA_MUL(a, b), c)` and the
      overflow-checking macros already break the expression clang would have contracted. `run_tests.sh`
      builds every fixture in debug, so the planned `tests/*.d` fixture would have passed identically
      with and without the key. The oracle lives in `tools/check-buildsettings.sh` instead, and detects
      its own vacuity on a host with no FMA.
    - **The window/framework sub-complaint is answered by the project tier, not by hoisting kama's
      list.** A project with its OWN window seam now writes its own `link` + per-target `ldflags`, which
      is the right outcome: kama's hardcoded GLFW/framework list exists for a program that externs
      `kama_gpu.h`, and a project that does not is not entitled to track it.
  - **Declared NOT ours** — the audio backend, WebGPU binding breadth, an engine's RFC6455
    framing, module statics being per-isolate (correct behaviour), and a PATH entry that is a directory
    breaking `make` in the emscripten image. Each belongs to the engine, not to kama.

- **The docs taught a `@compileFor` spelling that silently deleted code — FIXED 2026-09-01.** Kept as a
  record because it is the house rule's own failure mode, caught by a user rather than by us.
  [SPEC.md](SPEC.md) and [KEYWORDS.md](KEYWORDS.md) both taught `@compileFor(NATIVE)` / `(WASM)` /
  `(EMBEDDED)` / `(WINDOWS)` — **four sites, one more than was reported** — and not one of those is a
  flag: a built-in target NAME deliberately does not become one, because gating on it would gate on how
  the build was *spelled*. A manifest build rejects the name; a **loose** build reads no manifest and
  treats an undeclared flag as inactive, so the documented spelling compiles clean and the declaration
  is **gone**, with the only symptom a missing symbol somewhere else — or nothing at all if both sides
  were gated. ⚠️ **`tools/check-compilefor.sh` §4b already proved the COMPILER rejects such a name,
  which is precisely why the docs drifting was invisible**; the guard now greps the docs too (§7, and
  it was arming-tested against an unfixed doc before being believed). Same commit dropped
  `a.byteLen()`, documented twice beside `dataPtr()` and — verified across every commit in the repo —
  **never implemented at all**; write `cast<usize>(a.length()) * sizeof(T)`.

- **The audio-seam cluster — 2026-09-01.** Ten gaps hit designing
  one audio device seam, recorded together because they are one story and because every citation was
  re-read against this tree before it was filed. The stake: the engine design that hit them says *"the
  platform split is one mechanism throughout — a `type contract` with `@compileFor`-gated
  implementations"*, and **that is not true today and cannot be made true** — the first two below are
  exactly why, and a shipped platform seam had to push its split down into C `#ifdef`s instead.
  ⚠️ **Every claim here was verified against the compiler, and two of the three "small wins" are
  small while the third is not** — sizing a user's report is our job, not theirs.

  - **THE PLATFORM SEAM (`@compileFor` on `extern`; attributes on members; `InlineArray` bridges) — SHIPPED `0.9.131`.** `@compileFor` gates `extern "<h>";`, `extern fn` and `fnptr`;
    `@noheap` marks a method, `ctor`, destructor or operator; `InlineArray<T>#(N)` has `dataPtr()` and
    `view()`. Record in [SPEC.md](SPEC.md) (*Conditional compilation*, *No-heap subset*, the container
    section). Three findings worth keeping, none of them in the row as written:
    - ⚠️ **The row was a GRAMMAR-SHAPE problem, not eleven missing features.** `attribute_list` had
      exactly two arms — a twin of the `fn … block` free function and a twin of `field_declaration` —
      so every other form simply had no attributed twin. Hoisting the prefix to one arm each
      (`attribute_list plain_function_declaration`, `attribute_list plain_class_member`) gave all
      eleven forms attributes at once and DELETED both duplicated twins. Bison still reports exactly
      the one dangling-`else` conflict `%expect 1` accounts for.
    - ⚠️ **The `InlineArray` bridges were mis-sized here as "S … a plain consistency hole rather than a design question".**
      `dataPtr()` was one line; `view()` was not. It needed the `View<T>` instance force-registered, C
      emitted from the emitter (a runtime macro cannot name the program-specific `View_<T>`), the
      `Viewable<View<T>>` grant on the synthetic ClassInfo, and — the part no reading predicted — a
      PASS rather than a line in `registerFixed`, because whether `std::collections::View` existed yet
      depended on the user's unrelated imports. It also exposed `mintReturnTypeNode` having no route to
      an intrinsic receiver, so a `borrow` alias over an `InlineArray` came out untyped.
    - ⚠️ **The trap that would have made the `extern` gate a silent no-op:** `CEmitter::emit` (the single-TU
      `transpile` path) ran `emitIncludes` BEFORE `collectProgram`, i.e. before `pruneInactiveDecls`,
      while `emitProgram` had the order right. Reproduced before fixing; `check-compilefor.sh` now
      asserts it on that same path, and the guard was confirmed to FAIL against the unfixed compiler.

  - **`@noheap` IS TRANSITIVE — SHIPPED `0.9.132`.** A `@noheap` body may not call anything that
    allocates, at any depth; the diagnostic names the chain. The rule is one sentence: **infer where the
    compiler can see the callee, require a declaration where it cannot.** So an ordinary un-annotated
    helper is fine exactly when it is allocation-free (nothing in `lib/std` needed marking, and nothing
    was marked), while a `fnptr`, a bound function pointer, a contract member and a `virtual` slot are
    blind seams that must carry `@noheap` on the DECLARATION — checked against every implementation, the
    way `const fn` already is. Record in [SPEC.md](SPEC.md) *No-heap subset*. Four findings worth keeping:
    - ⚠️ **The detector is the gate, not a walker.** Allocation facts are recorded by `rejectIfNoHeap`
      itself and call edges by `emitReorderedCall` — the one function every resolved call funnels
      through — so detection cannot drift from the gate, because it IS the gate. A separate AST pass was
      the obvious design and is wrong twice: two of the seven allocation sites (boxing a primitive / an
      error into an owning contract handle) are TYPE-directed and invisible to any walker over source,
      and a second walker obliged to know every allocating node kind is exactly how `scanExprForGenerics`
      drifted by three node kinds and began failing open.
    - ⚠️ **The leaf decides everything, and `GlobalAllocator` is it.** Every chain ends at an `extern fn`,
      so propagation alone would have proven only "reaches no `new`" — and a container does not allocate
      with `new`, it goes through its `A: Allocator`. Naming that one leaf is what makes `list.add(x)` in
      an audio callback an error. It needs no annotation to stay precise: `A` is a type parameter, so
      `DynamicArray<T, BumpAllocator>` is a different monomorph reaching a different `allocate`, and the
      arena idiom real-time code actually uses stays legal for free. `deallocate` counts too — `free` can
      block on the allocator lock exactly as `malloc` can, which is what makes merely OWNING a container
      in the region a defect.
    - ⚠️ **The destructor edge is recorded from OWNERSHIP, not from the call.** RAII is what runs at the
      end of a real-time scope, and a `T__dtor(&x)` is emitted from ~20 places (scope cleanup, condition
      temps, assignment drops, match subjects, unwind paths). An edge duplicated across twenty sites fails
      open the moment one is missed, so the edge is taken in `recordDestructibleLocal` instead: declaring
      a destructible local IS the fact, and where the emitter chooses to run the destructor is a lowering
      detail the proof does not model. `emitDtorDefinition` also never set `_currentFunc` — harmless for
      the friend-accessor match it was written for, a silent mis-attribution for anything keyed on it.
    - ⚠️ **An intrinsic is invisible to the walk, and `string` is the one that mints.** A `string` method
      has no AST body, so it contributes neither an edge nor a fact — `"${a}${b}"` was rejected in a
      no-heap region while `a + b` was accepted, the same allocation with two answers. Derived from the
      RETURN TYPE (an intrinsic string method returning a new owned value allocates) rather than a list of
      names, so a method added later is covered the day it is added. ⚠️ Scoped to `String` deliberately:
      the smart-pointer intrinsics also return an owning value — `Shared.downgrade` hands back a `Weak<T>`
      — and allocate NOTHING, so a bare `ownsByValue(return)` rule would have rejected them.
    - ⚠️ **`T__copy(&(x))` was spelled at TWELVE sites; it is one `copyCall` now.** A deep copy of an owning
      type allocates by definition, and `foreach (string s in xs)` allocates once per element with nothing
      in the body that looks like an allocation (the iterator deep-copies to yield by value; `foreach (ref
      string …)` borrows and is legal). ⚠️ The refactor was proved codegen-neutral by diffing the emitted
      `.c` of every fixture across it — 680 files, zero differences — rather than by reading it.
    - ⚠️ **A prelude body can fail a `--no-heap` build the author never wrote.** Gating the string copy
      program-wide broke a program that sorts three integers, because `Template.part`/`hole` in the PRELUDE
      do `return copy this._parts[at]` and every prelude body is emitted. The stdlib's escape for exactly
      this (`@compileFor(!NOHEAP)`, as on `sort`) **cannot be spelled on a member**. So the copy fact is
      recorded for the analysis but rejected only under the ATTRIBUTE — a second concrete instance of why
      the flag half below is not a one-line change.
    - ⚠️ **A dead special case, caught by writing the fixture.** Smart-pointer drops were given a
      hand-written fact on the assumption their destructors are runtime C. They are not: `Owned<T>__dtor`
      is EMITTED and calls `GlobalAllocator.deallocate`, so the ordinary edge already reached the leaf and
      gave the better diagnostic. The real bug was elsewhere — a by-value smart-ptr PARAMETER is pushed
      onto the root scope through `_pendingParamDtors` and never reached `recordDestructibleLocal`, so
      `@noheap fn consume(Owned<Node> o)` compiled while a `DynamicArray` local one line away did not.
    - ⚠️ **The claim that motivated the whole row was invisible to the claim guard.**
      `check-doc-claims.sh` matched "IS a compile error" and the SPEC sentence said "MAKE every … a
      compile error", so the strongest promise in the section carried no fixture and went unpinned long
      enough to become false. The pattern is widened and the claim is marked. A claim regex that
      recognises one grammatical voice has a blind spot the size of the other.

    **THE FLAG HALF SHIPPED `0.9.147`, and the design question it was parked on had a wrong premise.**
    "A user-code/library distinction the emitter does not have" was true of `diagFile()`, which is what
    had been looked at, and false of the emitter: `declFile` is recorded at COLLECT time and carries the
    `<`-sentinel `checkReach` already reads. ⚠️ **Neither half of the test works alone, and each covers
    exactly the other's blind spot** — the sentinel says nothing about `lib/std`, which is parsed off disk
    under its real path, while the module-path test (collision-proof, since `std` and `core` are reserved
    segments) calls the PRELUDE user code, because the prelude has an empty namespace scope and
    `GlobalAllocator::allocate` renders bare. ⚠️ And `declFileOf` answers "" for a mangled
    `Class__method`, so a member must be judged by its OWNER's file or every method seeds nothing.
    The diagnostic anchors on the innermost user body — the frame holding the call the author can change —
    which also kept the message count at one per defect instead of one per stack frame.

  - **SHIPPED `0.9.160`/`0.9.161` — no `-fsanitize` flag remains, on any target or tier.** The
    finding was that kama's unconditional `-fsanitize=integer-divide-by-zero,shift-exponent,
    float-cast-overflow` (with `-fsanitize-trap`, so no sanitizer runtime) made emscripten refuse
    `-sWASM_WORKERS`, and with it AudioWorklet — no audio thread in the browser at all — and that the
    refusal was over-broad for trap-only mode. The answer taken was the second of the three proposed,
    on every target rather than wasm alone: the four faults are now the compiler's own checks in the
    emitted C (`KAMA_DIV`/`MOD`/`SHL`/`SHR`, `kama_f2i_chk`, and in debug `KAMA_ADD`/`SUB`/`MUL`/`NEG`
    plus the place operators for `+=`/`++`), which cost the branch the sanitizer already cost, print a
    message where `ud2` printed nothing, run the panic hook, and are what an `@onPanic` region can recover
    from. Release codegen parity is asserted by `tools/check-release-arith.sh`. (Wasm Workers also need
    SharedArrayBuffer and therefore COOP/COEP headers — a hosting constraint, not kama's.)
- **The defects building a game on kama turned up, and what each one cost to find.** All
  reproduced against the shipped compiler before anything was written; two were fixed in `0.9.148` and
  `0.9.149`, one in `0.9.150`, `0.9.170`–`0.9.175` closed the raw-seam triage (three reported defects and
  three found here — the git log has each), and the residue below is what is left. The spurious import
  error (triaged 2026-09-04 against `0.9.164`) is the first open bullet.

  - **A module `static` cannot own a destructible resource — considered, deliberately DEFERRED, not a
    row (2026-09-04).** `static World g = World.make();` is refused, and the diagnostic states this stance.
    It surfaced as the ROOT of a game's calloc'd `World` (on the web `main`'s frame is unwound
    while the rAF callback lives), which is what made it look like the fix. It is not, and the reasoning
    is kept here so it is not re-derived. (The seam it was mistaken for — a local `UnsafePtr<T>` element
    is deliberately untyped to ownership so `nd[i] = od[i]` stays a bitwise relocate; widening `exprClass`
    fixes the reported case and breaks 45 fixtures — became DIAGNOSTICS in `0.9.174`, and then the audit found the
    narrower fix: a CALL is not a store, so `0.9.227` types the RECEIVER alone through `ptrLocalElemType`
    and `p[0].m()` resolves on a local as it always did on a field, `exprClass` untouched; `drop` through a
    raw element stays refused, the SPEC has *The raw seam*.)
    - **kama's `static` is a fenced MCU tool, not a general global.** Per-isolate (`KAMA_ISOLATE_LOCAL`),
      compile-time initializer only (no init order, no hidden constructor before `main`), unreadable in a
      `@foreignEntry` region unless assigned there, and typed to the MCU shapes — value, `UnsafePtr`,
      `InlineArray`, `Simd`. "Support it in full" means removing fences that exist for the MCU shape (no teardown on bare metal, per-isolate on a host); a host driver object is `Owned<T>.release()` — so this is genuinely optional, not "nobody asked".
    - **The need it was mistaken for is answered at the foreign boundary instead — SHIPPED `0.9.175`.**
      `HeapOwner<T>` had `adopt` (Rust's `Box::from_raw`) and no twin, so ownership could enter kama from
      a foreign API but not leave it. `Owned<T>.release()` lets the foreign API's own `userdata` slot hold
      the lifetime, as every ownership language does at its foreign boundary: hand it over in one
      `unsafe fn`, borrow through it in the callback via a `ref T` parameter, `adopt` it back to destroy.
      That is GOALS §3a/§3e verbatim — persistence is ownership, and the boundary is where ownership
      crosses. ⚠️ **Say "foreign", never "C", on this surface** — the vocabulary is already
      `@foreignEntry`/`extern`, and the rule `@linkName` was named by applies: the host is C today
      and a VM or another backend tomorrow (GOALS §10). The diagnostic, the SPEC section and the method's
      comment all name the concept.
    - **What it would cost if a real case ever pulls it**: a dtor seam at both teardown sites (the
      synthesized `main` after `kama_main`, cemit ~21365, and the isolate trampoline ~5153, since statics
      are per-isolate), and `isConstInitExpr` accepting `Optional::None` so the static starts absent in the
      TYPE (§3b) rather than through a runtime initializer. (The generic-resource reassignment leak that
      assigning such a static would have hit is fixed, `0.9.173`.) A pulling case would be an
      isolate-local driver object with a destructor; on an MCU nothing exits, so even there the gap is
      the initializer. If a case arrives, this entry is the design; reopen it as a row then.
  - **A reported check/build split on `Mat4 * Vec4` is stale**: it is caught by `kama check` today ("the right-hand
    operand expects a `Mat4`, so it cannot be given a `Vec4`"), and check and build agree.

  - **SHIPPED `0.9.176`–`0.9.181` — the two wrong-file rows, and three more defects the first one was
    hiding.** Both ROADMAP rows are deleted; what follows is the record, then the original filing.
    - **The wrong-file import row was not a message bug.** The filing (and this section) described a spurious import
      error. It is that, but the same read-site resolution MISSES across a module boundary rather than
      firing: the consumer's scope prefix differs, `_classes.find` comes up empty, and the field is
      silently dropped from the analysis. **Measured, one program written twice**: `slot Box b;` inside
      `Box`'s own module emits the field-default fill `b.c = Counter__start();`; one module over it emits
      nothing and the field keeps its `{0}`. Identical source, different C, decided by the reader's
      imports. ⚠️ It has **no kama-level observable** — the only legal way to fill a `slot` is an `out`
      argument, which overwrites the whole value — so it is pinned by `tools/check-module-emit-parity.sh`,
      which writes one program twice and diffs the emitted C, not by a fixture.
    - **The prescribed fix point was wrong, and the note below still says so.** "Bake at collect time as
      `bakeConstSizes` did" cannot work: `resolveUserNameImpl`'s `known()` predicate requires the target to
      be in `_classes` *at that instant*, so every forward reference would bake to a bare, permanently
      wrong spelling, and generic instances do not exist yet. `bakeFieldCTypes()` is a whole-program pass
      beside `computeDestructible`, which already performs this exact resolution with the declaring class's
      scope installed. It is reach- and xref-silent for a CHECKED reason: `_refUnit` is null throughout
      `collectProgram`, so `checkReach` and `recordRef` both return at their first line.
    - **The `diagFile()` row reproduced far harder than filed.** Not "an 8-line repro blamed at line 69":
      a **four-line** program built with `--strict-numeric` produced **26 rows, every one naming that
      program, not one of them at a line it has**, the highest claiming line 531. Five header-pass blocks
      now install their owner the way `emitStruct` already did. ⚠️ `--strict-numeric` is the only
      observable this class has, and that is why no fixture drove it: the defect needs a position raised
      while a prelude BODY is emitted, and the prelude compiles clean, so no error fixture can reach it
      without breaking the prelude itself. `check-diag-file.sh` case 9.
    - **A position that leaves the compiler now names a real file, and that path is VERIFIED.** The
      prelude and the triad are compiled from text embedded in the binary while `builtinSourcePath`
      resolves a file on disk, and it checked only that the file existed. Measured: insert five lines at
      the top of a copy's `prelude/global.kama` without rebuilding, and go-to-definition on `Optional`
      still answered `global.kama:8`, where line 8 had become a comment and `Optional` had moved to 13 —
      a bug the query layer already had, which the diagnostic consumer would have inherited. The embedded
      text is in the binary, so it is compared against; a mismatch yields "" and every consumer degrades
      to the `<prelude>` sentinel. Go, Zig and C compile their stdlib from disk and cannot have this;
      Rust (`/rustc/<hash>/…`) and the JVM ("source does not match the bytecode") make it detectable
      instead. `tools/check-builtin-path.sh`.
    - **Every class member was reported at the previous construct's line.** Found while trying to assert a
      line for the conformance fix. Each member rule starts with the nullable `modifiers_opt`, so on the
      empty derivation `YYLLOC_DEFAULT`'s `N == 0` branch gave it the end of whatever preceded it — the
      same skew `STAMP_START` was written for at top level and never applied to members. A member without
      `public`/`static` is the common case, not the corner one. Five `DIAGNOSTIC_LINES` rows moved, all
      corrections; the sharpest is `ser_unmarked_field`, which blamed the `@field`-MARKED field for the
      unmarked one. ⚠️ The test is `$1->empty()`, not `!$1`: `modifiers_opt` reduces to an empty list,
      never to null, and written the other way it compiles, runs, changes nothing and reads like a fix.
    - **A conformance defect was reported as the contract's file at the implementer's line.** Rendering a
      contract's vtable slots reseats the emitter onto the contract's file (correctly — its imports are
      what the signatures resolve through) and the six conformance reports rode along. **The rule, now
      written at the site: the file must come from whichever declaration the LINE came from.** That
      pairing is the whole class: `Diagnostic.file` and `srcLine` are assembled from independent sources
      and nothing checks they agree. The three existing fixtures could not see it because contract and
      implementer share a file; `tests/xfail/contract_public_cross_file.d/` is the cross-file one.
    - What the fix unmasked (an unresolved name or member left to clang) shipped in `0.9.182`–`0.9.184`;
      the surface claim is in SPEC "Scope resolution uses `::`", the residue is the enum-initializer row below.

  - **A file must import a type it never names — the original filing.** Twelve lines, two files in one module:
    `decl.kama` exports `type enum Kind` and a `type value Holder { public int32 n; public Kind k; … }`;
    `main.kama` imports `Holder` and `makeHolder` only and declares `Holder h = makeHolder();`. Result:
    "`Kind` is declared in `src/decl.kama` and this file does not import it", against a file that never
    spells `Kind`. Located with a backtrace, not read: `checkDefiniteAssignment` classifies a local's
    fields as owning or not by calling `cType(f.type)` on each field of the class, `cType` resolves the
    field's type through `resolveUserName` with the FIELD's own identifier node as the site, and
    `checkReach` judges that node — text from the declaring file — against `refFilePath()`, the consumer
    being emitted. Measured shapes: a `type value` and a `type resource` holder both fire, an enum field
    and a `type value` field both fire, a resource holder fires **three** times (so at least two more
    read sites of the same shape exist); a discarded `makeHolder();` and an inline `makeHolder().n` do
    not, and a primitive-only holder does not. ⚠️ **This is the fixed `InlineArray`-size bug's family
    exactly** — a member's declared type resolved wherever it is READ — and that bug's record above says
    which fix is right: bake the answer at collect time, where the declaring file's scope is installed;
    the read-site scope swap is the measured wrong one (30 fixtures, 17 agreement pairs). "Is this field
    owning" is a fact about the class, not about the reader. **The position is a second wrong-file
    mechanism**: `site->line` is the field's line in `decl.kama` (7 in the repro, 5 with a value field)
    stamped with `main.kama`'s path — a 6-line file blamed at `7:0`. `run_tests.sh`'s
    `diag_position_faults` would flag it, in a `.d/` fixture that exercises it. Their cost statement is
    the one to keep: adding a typed field to a widely-held `type value` is a breaking change to every
    file that merely holds one, invisible from the type's own definition.

  - **That filing's RESIDUAL — a field PASSED ALONG still demanded the import — FIXED `0.9.189`.** Re-audited
    2026-09-05 against `0.9.188`: `f489d19` closed the declaration (`Holder h = makeHolder();` built with
    `Kind` unimported), and the one shape left was handing the field to a function that declares the type
    itself — `takesKind(k: h.k)` in a file that imports `Holder`, `makeHolder` and `takesKind` and never
    spells `Kind`. Same family, same rule: `typeOfExpr` took the first non-empty of four resolvers and
    three of them re-resolved the field's type NODE under the reader's scope; every field-type read now
    goes through `fieldCType()`, the bake. Across a MODULE boundary that resolution used to MISS rather
    than fire, and what went quiet with it was the enum-identity rule — a `Kind` handed to an `Other`
    parameter was accepted; it is refused again. ⚠️ The measured wrong fix still applies — do not install
    the owner's scope at the read site (the five-site `NsCtx` partial-swap hazard).

  - **A diagnostic can name the USER's file at a line that does not exist in it — the original filing.** `diagFile()` prefers
    `_collectingUnitPath`, then `_emitDeclFile`, then the file being compiled — and for a prelude or
    stdlib body emitted in the HEADER pass the first two are empty, so the error is stamped with the
    user's path and the library's line number. An 8-line repro was blamed at line 69. ⚠️ **It has been
    worked around twice already rather than fixed**: the `GlobalAllocator` leaf stores no position at all
    (`AllocSite{…, 0, ""}`) and `CEmitter::line()` is deliberately NARROWER than `diagFile()` for the same
    reason, with a comment saying it must not be widened to it. `run_tests.sh`'s `diag_position_faults`
    would catch the class, but only where a fixture drives it, and none does.

  - **No way to ask for reproducible floating point — SHIPPED `0.9.169`** as the manifest key
    `reproducible-float`. Measured here rather than taken from the report: **13** of 64 random `a*b + c`
    triples differ on aarch64-macos, 0 with `-ffp-contract=off` — and ONLY in a release build, which is
    the finding worth keeping (see the vacuous-fixture note above).

  - **An `InlineArray` field's SIZE had to be imported with the type — FIXED `0.9.150`.**
    Indexing `b.cells[0]` across a package boundary needed `geom::N` in the reader's import block; the
    same shape inside one package always compiled. ⚠️ **The diagnostic named the wrong problem
    entirely** — "raw pointer access requires an `unsafe fn`" for a missing-import bug, pointing the
    reader at `unsafe`. The mechanism is a SILENT SKIP: a member's declared type is resolved wherever it
    is READ, and `registerFixed` returns quietly when the size will not fold, so the field stopped being
    a container. The LAYOUT was never wrong — a consumer calling a method that indexes the field
    internally built and returned the right value. Fixed by BAKING the size at collect time, where the
    declaring file's scope is still installed. ⚠️ **The read-site fix was tried first and is wrong:**
    installing the owner's scope in `cTypeInInstance` for a non-generic class broke **30 fixtures and 17
    analysis-agreement pairs** — the five-site NsCtx partial-swap hazard, and the same seam the
    class-identity rule's generic-body gate sat on until `0.9.185`.

  **⚠️ What these reports are worth reading for.** `Mat4 * Vec4` was filed as "ergonomic friction" and was a
  check/build divergence reaching four positions, not one; another was filed as an `InlineArray` problem and
  was `isConcreteTypeArg` not recognising a raw pointer, which broke EVERY generic inference over a
  pointer element; the field-size row was filed as an import problem and was a silent skip plus a size resolved
  in the wrong scope; the wrong-file import was filed as an import-rule problem and is that read-site resolution
  again, at three or more sites. **All four were bigger than the report, in the same direction: a
  user describes the shape they hit, not the rule that is wrong.** Re-derive the rule before sizing
  the fix. One report is the exception that proves it from the other side: filed as "emit a terminator after
  the match", it is the statement-form half of a fix that already exists, and the right change is the
  sibling's, not the one suggested.

  - **This bucket is EMPTY**, and what emptied it is worth keeping, because both items were parked on a
    dependency rather than on a judgement. The bucket said they waited on `@noheap` transitivity and the
    foreign-thread entry; transitivity shipped, which discharged half of that immediately.
    **`@noheap` on a `fnptr` type** then went from nice-to-have to needed by the very campaign that
    unblocked it — a `fnptr` is a blind seam the proof cannot cross, so the call became a HARD ERROR in a
    no-heap region with nothing an author could write to permit it — and it **SHIPPED `0.9.146`**:
    `@noheap` on the signature, every bind checked against it, the call then provable
    ([SPEC.md](SPEC.md) *No-heap subset*). ⚠️ **It was not the grammar change everyone assumed**, which is
    the reusable part: `attribute_list plain_function_declaration` already covered the `fnptr` arm and
    tree-sitter already had `optional(attribute_list)` on it, so the attribute PARSED and was rejected
    semantically — no bison edit, no regenerated `grammar.bnf`, no Zed pin. ⚠️ **And it exposed that the
    bind was checked in ONE position out of six:** `emitFnPtrBind` is the only caller of `sigMatches` and
    a local declaration is its only caller, so an assignment, an argument, a return, a field and a module
    `static` bound through `emitExpression`'s bare-name arm, which checked nothing — a shape-mismatched
    function bound there compiled, and the call passed the wrong argument count. **A per-region panic
    policy** was promoted by measurement rather than by argument — see the underrun numbers
    above — and **shipped in `0.9.162` as `@onPanic(recover: <literal>)`** (SPEC *Recoverable regions*):
    `setjmp`/`longjmp`, gated on `@noheap` plus a transitive no-destructible-local walk, the hook not
    run for a recovered panic. ⚠️ `__builtin_setjmp` is not supported on arm64 macOS, so `<setjmp.h>` is
    included only by a program that declares a region. ⚠️ **A "not scheduled" bucket whose reason is a
    dependency needs re-reading every time that dependency ships**, or it silently becomes a list of
    things nobody will look at again.

- **A METHOD and a CTOR cannot take type or `comptime` parameters** — only a free function can. The
  `type_params_opt` slot appears in exactly three grammar rules ([kama.y](../src/kama.y), the
  `function_declaration` arms); `method_declaration`'s four `FN` arms and both `CTOR` arms have none, so
  `fn T widen<T>()` inside a type is a *parse error*, not a diagnosed restriction. A generic **type**'s
  members are unaffected — they monomorphize per the enclosing type's parameters, which is the common case.
  What is out of reach is a member introducing a parameter the receiver does not have.

  **The idiom is a free function with bounds**, and the stdlib uses it throughout:
  `fn void sortWith<T, C: Order<T>>(View<T> items, ref C by)`
  ([lib/std/collections/sort.kama](../lib/std/collections/sort.kama)) is a free function precisely because
  `C` is a second parameter `View<T>` cannot introduce. The method form *is* expressible — take
  `ref Order<T> by`, a contract borrow — at the cost of dynamic dispatch where the free function
  monomorphizes to a direct inlinable call. So this costs **ergonomics, not capability or performance**,
  which is the same profile as the `fnptr` entry above and the same reason it waits. Note also that the
  turbofish's absence on a method is *not* an extra restriction: `3c9b441` removed the one receiver
  turbofish (`r.deserialize::<T>()`, sugar for a `__kamaDeserialize<T>` free trampoline), and with no
  generic methods a method turbofish has nothing to name. Verdict (audit, 2026-09-07): a **non-goal** — a method's own type parameter would need a second turbofish grammar on a receiver call, and the free-function spelling above is the idiom. Reaffirmed by the maintainer 2026-09-30 when a database client asked for `row.get::<int32>(index: 0)`: beside `column::<int32>(row: r, index: 0)` it would be two ways to do one thing, and it buys a spelling, not a capability.

- **A `comptime` parameter's type is an integer, `bool` or `char`** ([kama.y](../src/kama.y),
  `comptime_param_type`) — no compile-time float, array or struct parameter. This is where a
  user-writable "this argument must be compile-time constant" would come from. Compile-time values now
  live in their own list — `comptime(int32 N)` at a definition, `#(4)` at a use — so widening the set
  further is purely additive; see [SPEC.md](SPEC.md) *Generics*.
  ⚠️ **Rust has shipped comptime parameters since 2021 and still restricts them to integers, `bool` and `char`**,
  because a composite value in a parameter list has to be encoded into a mangled symbol name. That is the
  constraint, not an oversight to fix. The compiler can still *require* a constant argument for its own
  intrinsics — `Simd`'s `shuffle(pattern:)` does — the same by-name knowledge it has of `InlineArray`'s
  `get`/`set`/`length`.

- **A non-constant turbofish argument reports the wrong thing.** `shifted(x: 2)#(runtime)`, where
  `shifted` *is* a generic function, says *"turbofish type arguments are only valid on a generic function"*
  — which is false and points away from the real problem, that `runtime` is not a compile-time constant.
  A bad diagnostic rather than a hazard (the program does not build), but "the error names the wrong cause"
  is exactly what kama's diagnostics exist to prevent. Wants an `xfail` fixture in the same commit as the fix.

- ~~**A `foreach`/`match` binder named like a FIELD.**~~ **ANSWERED and SHIPPED `0.9.253` — kama has no
  shadowing, and the ban now reaches every binder.** The row asked whether to extend the field check to
  binders; the right question was why binders were outside the ban at all, and the answer is that they
  never were by decision. The check simply lived in `emitDeclarator` and nothing else called it. Its
  absence was rationalized once in a source comment (*"the consumer-driven audit answered it: the
  exemption STAYS"*) that no row, SPEC sentence or fixture ever backed, and `0.9.248` had made the
  shadow WORK while fixing a local-scope leak — a language decision taken inside a bug fix, in the wrong
  direction. `checkBinderShadow` now refuses a `for` counter, a `foreach` variable and a `match` payload
  binding that takes the name of a parameter, an enclosing-scope local or an in-scope field, with the
  same three messages the declarator gives. Sibling-scope reuse is untouched (`0.9.247`), which is the
  half of that fix that was a real bug. Six `tests/xfail/binder_shadow_*` fixtures, one per binder × message.
  ⚠️ **The corpus had exactly one instance and it is the argument for the rule**: `tests/net_addr_ctor`
  wrote `case V4(a: a, b: b, …)` while two `SocketAddr` locals named `a` and `b` were live — and the
  match SUBJECT was the outer `a`. It read as destructuring `a` into itself.

<a id="s2-ref-through-call"></a>

### A returned place is refused when a call in the middle of its chain returns a place (KR-428)

**Filed 2026-11-20, found building the sorted map's no-room pair (`0.9.1012`).** A `fn ref T` may return a place-returning method call whose receiver roots
at `this` (SPEC *Writing a collection in kama*, place-returning methods), so `return this.kids[i].getRef(key: key)`
builds. The same chain with an accessor in its middle does not: `return this.kidsConst()[i].getRef(key: key)`, where
`kidsConst()` is a `const fn const ref …` handing out `this`'s own storage, is refused with "a `ref T` result must
borrow `this`, a `ref` parameter, or static storage". The program is sound. Every link is a place-returning call, and
each callee's own `return` is held to the same rule, so each result borrows its receiver, and the chain roots at `this`.

*Measured on `0.9.1005`.* `CEmitter::refReturnRoot` (`kama.cemit.cpp`) takes the outermost call's receiver and asks
`rootBinding` for its root. `rootBinding` walks fields and indexes but stops at any call and answers no root. The one
call it looks through is one returning a raw pointer (`this.items.dataPtrMut()[i]`).

*What others do.* Rust accepts the chain: elided lifetimes tie `self.kids()`'s result to `&self`, and
`self.kids()[i].get_ref(k)` borrows `self`. C++ has no check to fail.

*The shape of a fix.* Walk a returned place's chain through any call whose callee returns a place (`ref` or
`const ref`) to that call's receiver: the rule the outermost call already gets, applied at every link. It is a missing
capability, not a defect, since it refuses a sound program and accepts no unsound one. *The workaround `SortedMap`
took:* descend through a borrowing `match` on the field, and let the type that owns the storage return its element's
place itself (`BTreeEdges.getRefIn`), so every link is one the checker already traces.

<a id="s4"></a>

## 4. Reflection + serialization — remaining follow-ups (1.x)

<a id="s4-json-comments"></a>

### A JSON reader that takes comments, for hand-written files (KR-339)

**Ruled 2026-11-07:** `kama.json` and `kama.local.json` stay strict JSON, so every JSON tool reads them, and a comment
there is refused naming its line (`0.9.867`); the docs' examples that showed `//` notes were corrected to match. The
other half of the report that led there is std's: a game engine on kama reads its hand-written records through
`JsonDeserializer`, and a designer annotating a record (why a tuning value is what it is) has nowhere to write it.
**Measured `0.9.860`:** a `//` line or a trailing comma in input to `deserializeJsonBuffer` fails "malformed input".

**What others do.** VS Code's settings and `tsconfig.json` are JSONC: `//` and `/* */` comments, and trailing commas
accepted in practice. JSON5 adds unquoted keys, single-quoted strings, hex numbers and more. Rust has separate crates
(`json5`, `jsonc-parser`); Go's `encoding/json` has none and `hujson` (Tailscale) normalizes JSONC to JSON first;
.NET's `System.Text.Json` takes `JsonCommentHandling.Skip` and `AllowTrailingCommas` as reader options, which is the
shape kama's reader already has for strictness.

**The shape, to design:** a second required setting beside `strict:` on `JsonDeserializer.make` and the JSON entry
points, since the 2026-11-09 ruling (`0.9.905`) that settings are parameters and that two which combine stay one call (a hand-written file
wants comments and strictness together). So the READ decides, as it does for unknown keys. The open question is the
dialect, and with it whether the setting is a `bool` or an enum: comments only (the smallest, and all the report asks),
trailing commas too, which hand-editing invites, or full JSON5. Writing keeps emitting strict JSON either way. Wanted by the owner beside the
`kama.json` ruling.

<a id="s4-fixed-array-serde"></a>

### A fixed-size array in a record (KR-342)

**Measured `0.9.871`:** a `@generate(Serializable, Deserializable)` record with an `InlineArray<Vec3>#(3)` field is refused at
the field, "`InlineArray` has none", in both directions, and `FixedArray<T, A>` writes a JSON array but has no `deserialize`
(its own note: the length is unknown until read, and moving a temporary's buffer in needs a buffer-steal ctor). Found
deriving serde for `std::math` (`0.9.872`): the vectors and the quaternion derive, but the matrices hold their columns in an
`InlineArray` and cannot, and neither can any record holding a fixed array, such as KR-329's `Clip { InlineArray<float32>#(64)
keys }`. `InlineDynamicArray<T>#(N)` already reads and writes, failing `TooMany` past `N` (since `0.9.856`).

**The shape:** an `InlineArray<T>#(N)` is a JSON array of exactly `N`, written and read element by element through `T`'s
own serde, so a matrix reads as `{"cols": [{"x":1,…}, …]}`. `InlineArray` is a compiler intrinsic with no kama body, so the
compiler writes its serde per instantiation, as it writes a record's. **The design question:** what a short array reports.
`TooMany` exists for a long one; a short one is either a new kind (`TooFew`, "expected 3 elements at `m.cols`, got 2"), or a
`MissingField` naming the first absent index (`m.cols[2]`), which needs no new kind and says where. And whether a merge
may write a prefix. `FixedArray`'s read lands with it, since the length question is the same.

<a id="s4-derive-through-handles"></a>

### A value derive does not reach through a handle, nor hash through a list or a map (KR-426)

**Found 2026-11-19, building the class-hierarchy serde test** (`tests/inherit_serde_holders`). The maintainer asked it to cross every derive with every holder.
Serialization crosses them all since `0.9.1008`, but equality, hashing and display reach fewer holders, for every type
and not only a hierarchy. Measured on `0.9.1008` (`@generate(D)` on a type holding one field of the holder, `P` a
type that derives all three):

| holder | `Equatable` | `Hashable` | `Formattable` |
|---|---|---|---|
| `Optional<int32>` | ✅ | ✅ | ✅ |
| `DynamicArray<int32>` | ✅ | refused | ✅ |
| `Map<string, int32>` | refused | refused | ✅ |
| `Owned<P>`, `Shared<P>` | refused | refused | refused |
| `Optional<Owned<P>>`, `DynamicArray<Owned<P>>` | refused | refused | refused |

**What others do.** Rust's `Box<T>` and `Rc<T>` implement `PartialEq`, `Hash`, `Debug` and `Display` by the pointee's,
so a derive walks through them; `Vec<T>` hashes; `HashMap` compares but does not hash, its order being unspecified (a
`BTreeMap` hashes). C# records compare reference fields by reference, which is what a handle's identity would mean.

**The direction:** a derive reaches through `Owned<T>` by the pointee, as serialization does, since a box is its
pointee's sole owner; `Hashable` on `DynamicArray` as on its elements; `Equatable` on `Map` as on its entries, order
not counted; `Hashable` on an unordered `Map` is the question Rust answered no to, and an ordered map can answer yes.
Then that test widens to these three derives across every holder. The one open question was `Shared<T>`: equal
handles to different objects are equal by the pointee (Rust) and unequal by identity (two handles to one object).

**Ruled 2026-11-20, as recommended: a `Shared<T>` compares, hashes and prints by its pointee, and identity is a named
call.** Measured first on `0.9.1011`: `==` on two `Shared<P>` is refused today ("`==` on `std::memory::Shared<P>`
needs `Equatable`"), and neither the prelude nor std has an identity test, so the ruling changes the meaning of no
program.

```kama
@generate(Equatable)
type value P { public int32 x; public ctor make(int32 x) { this.x = x; } }

Shared<P> a = new P.make(x: 1);
Shared<P> b = new P.make(x: 1);    // a second object with the same value
Shared<P> c = a;                   // a second handle to the same object

a == b                 // true: the pointees are equal
a == c                 // true
a.isSame(other: b)     // false: two objects
a.isSame(other: c)     // true
```

| language | `==` on a shared handle | identity |
|---|---|---|
| Rust `Rc`/`Arc` | the pointee's `PartialEq` | `Rc::ptr_eq` |
| Swift class reference | whatever its `Equatable` says | `===` |
| Java record component | the component's `equals` | `==` |
| C++ `shared_ptr` | identity (`get()`) | — (the value is `*a == *b`) |

1. **By the pointee, for three reasons.** (a) A value that derives `Equatable` and is serialized and read back
   should `==` the original. By identity it never could, since reading back builds new objects: a serialization
   round trip could not be asserted with `==` once the holder test widens to these derives. (b) One meaning across
   holders: `Owned<T>` goes by the pointee, and serialization writes a `Shared<T>`'s pointee (once per object, in
   the graph table), so changing a field from `Owned<P>` to `Shared<P>` must not silently change what `==` means on
   the type that holds it. (c) Identity is the rarer question, and a named call says it where it is asked. An `==`
   that sometimes means "the same object" is the one C++ programmers trip on.
2. **Identity is `isSame(other:)`** on `Shared<T>` and on `Weak<T>`, never `==`. The spelling was offered as a
   placeholder with the ruling; the build checks it against std's names before it lands.
3. **`Weak<T>` stays refused** by all three derives, as Rust's `Weak` implements none of them: it can be expired,
   and following a back-edge by its pointee would not end on a cycle.
4. **No pointer short-circuit until measured.** Comparing two handles costs comparing their pointees, not one
   pointer compare. Rust skips the pointee when both handles point at one object, but only for `Eq` types, since a
   NaN inside is unequal to itself. kama takes that shortcut only if a measurement asks for it, and then on the
   same condition.
5. **`Hashable` through a `Shared` hashes the pointee.** A shared object mutated while it is a map key breaks that
   map, the hazard every mutable key already carries; it adds no new one.
6. `Formattable` had no question: it prints the pointee either way.

<a id="s4-view-deserialize"></a>

### Zero-copy deserialization into a view struct (KR-231)

**Ruled 2026-10-22.** A type that holds a view is a view since `0.9.725` (SPEC *Views compose*), so
`@generate(Deserializable)` can target a `type view` record whose `ConstView<uint8>` fields point into the input.
Parsing JSON then copies no string, as serde's `#[serde(borrow)]` does in Rust. The record is bounded by the window
over the input, under every existing view rule. A field that needs unescaping (`\n`, `\u00e9`) cannot point into the
input. The design must say what happens there: Rust uses `Cow<str>`, and the alternatives are refusing the record or
choosing a per-field owned fallback. Unscoped; nothing blocks it.

**Ruled 2026-11-19: simdjson's model.** The read owns one side buffer, drawn at the first escaped string and never
larger than the input (an unescaped string is never longer than its escaped form). A field with no escape is a view
into the input, one with escapes a view into the side buffer, and the record borrows the reader value that owns both, so
every field stays a plain view. Rust's borrowed `&str` refuses an escape at run time, `Cow` allocates per escaped field
and makes every reader branch, and RapidJSON's in-situ parse writes over the input. *Sacrifice:* one allocation per
document that has an escape, none for one that has none.

### The architecture review, and what it settled — SHIPPED `0.9.270`–`0.9.274`

The 2026-09-09 review judged the shipped serde layering over-engineered and blocked the container work on
an architecture decision. That decision is now made and executed. The four verdicts, and the evidence:

| commit | what it did | verdict |
|---|---|---|
| `43dd3dd` **mechanism** | `Owned<T> implements Serializable` in the triad's own file | **REVERTED.** Handles auto-deref, so a domain method on one shadows the pointee's — and it was already biting: `this.o.serialize(w)` bound `Owned_T__serialize` while `this.s.serialize(w)` bound `T__serialize(Shared_T__deref(…))`. The outputs agreed only because `Owned`'s serialize happened to write the pointee inline |
| `43dd3dd` **outcome** | an `Owned` subtree written inline; reach walks *through* `Owned` | **KEPT**, re-implemented as recognition by identity (`ownedPointeeOf`). Bonus the maintainer named: `Owned<T>` and bare `T` produce identical bytes, so a field may change between them and still read the other's data |
| `fab2c89` **decision A** | the envelope became ordinary tokens | **KEPT** — and it *is* the maintainer's original design: references map into an ARRAY of entries with first-come-first-serve ids. The pre-`fab2c89` code framed that table as an id-KEYED OBJECT, which is the implementation detail that diverged, and exactly why a positional backend could never carry a graph (`beginObject`'s count is compile-time shape and never rides the wire; `beginArray`'s length does) |
| `fab2c89` **decision B** | the algorithm moved to the library | **REVERTED.** It alone produced `ObjectGraph<T>`, 5 prelude contracts and 7 public synthesized members per node type. It also made the COMPILER bigger: `fab2c89` was +503/−317 in `kama.cemit.cpp` |

**What a node type is now:** the same two members a by-value type has. No wrapper — what you hand a backend
IS the root — and only the READ changes shape, giving back `Shared<T>`, because a cycle cannot be returned
by value. The walk is four internal C functions plus a pure-C id table in `kama_runtime.h`; that substrate
is load-bearing rather than incidental (identity dedup and a heterogeneous node list are the two things
tokens cannot express, and it cannot be a kama type because a collection is itself serializable).

**The spelling for "T is Serializable OR a pointer" already existed: `T: Serializable`.** All three handles
satisfy the serde bounds through a DERIVED arm in `satisfiesBound`/`classSatisfiesBound`, beside
`Immutable`, `Sendable` and `Copyable` — the same shape, a property the compiler knows by nature with no
declaration site, made nameable in a bound. It stays derived rather than a method on the handle for the
reason the triad is method-free at all; a bound has no shadowing hazard, because nothing calls it by name.

⚠️ **A bound cannot answer a graph question.** Measured twice: bounds are judged while a generic instance is
registered, DURING collection, and every graph fact (`reachesPointer`, `graphDeserialize`) is a
whole-program result settled afterwards. Requiring one at the bound made every real graph fixture fail.
This is why two refusals land at the lowering and report against stdlib source — see the attribution row.

**Three `kama check`-green / clang-red holes surfaced, two closed:** a node reached only inline kept a
by-value `deserialize` whose `Shared<Leaf>` field called a symbol nothing defines; `deserializeJsonBuffer::<Node>`
for a graph node type-checked and mismatched in C (this restores, in new terms, the guard
`graph_root_unwrapped` used to give). The third — boxing a `string` into a contract — has its own row.

**The container seam is NOT what the review predicted.** §4 said "no language ruling gates the walk" on the
strength of `xs[0].m()` compiling. That is true concretely and false where it matters: `this[i].serialize(w)`
does not resolve for a GENERIC element, which is why `dynamic_array.kama` hops through a `const ref T`
helper — verified by deleting the helper and watching it fail. And a `ref` parameter may not name a smart
pointer. One language rule therefore gates every container-of-pointer shape, `Owned` and `Shared` alike.

### The graph channel — SHIPPED `0.9.276`–`0.9.278`

The maintainer ruled the container row GENERAL on 2026-09-10: **one rule for every `Serializable`** (any type
reaching a `Shared`/`Weak` takes part, hand-written or derived alike — no second-class `Serializable`), and
**any serde type may be a root** ("the reader must know what they are trying to read regardless"). What
`@generate` buys is a FIELD WALK, nothing else; the walker existing only as a synthesized body was the
accident, not the design.

⚠️ **This was not a missing feature, it was a live correctness bug.** Measured at `0.9.275`: a hand-written
`serialize` over a type holding two `Shared<Leaf>` handles to ONE leaf compiled clean and wrote
`{"a":{"v":9},"b":{"v":9}}` — the pointee inline, twice, identity gone with no diagnostic — and the same
body over a cycle was a **SIGSEGV**. It now writes `{"root":{"a":1,"b":1},"objects":[{"id":1,…}]}`, and a
hand-written cycle is a compile error naming the pointee that must be `@generate`.

**The mechanism is a PARAMETER, not ambient state.** A `KAMA_ISOLATE_LOCAL` "current graph" was proposed and
rejected: the graph is ALREADY a per-invocation stack local in the driver, and every call below it is a
direct monomorphized call whose signature the emitter owns. A participant's body is emitted once under a
second name that carries it (`X__serializeInto(self, w, g)` / `X__deserializeFrom(r, g)`), with
`X__serialize` / `X__deserialize` synthesized as root drivers over it.

⚠️ **Never widen `X__serialize`.** The `Serializable` vtbl slot is filled by CASTING `&X__serialize` to the
slot's function-pointer type, so a changed arity compiles silently and then reads an argument nobody pushed
— the one failure mode here that clang cannot catch. The twin is a separate symbol for exactly that reason.
(`Deserializable.deserialize` is declared `ctor` and the vtbl builder skips ctors, so there is no read slot
anywhere and the read side is always statically resolved.)

**Identity decides the `root` slot**, and that is the whole of the root ruling: a node can be pointed at, so
the root carries an **id** and reads back as `Shared<T>`; a collection or a hand-written holder cannot be
pointed at, so the root carries its **value** inline and reads back **by value** — there is no cycle through
it to close. Existing node wires are unchanged.

Things the build corrected, each measured rather than reasoned:
- The edge retarget must fire BEFORE the auto-deref fallback. The triad is method-free, so `serialize` is
  not on the handle, and resolving it on the pointee is exactly the inline write this removes.
- The node closure walks edge FIELDS; a container's edges are type ARGUMENTS. Without recursing through
  them the owner was a node, its field was walked, and every element was still written inline.
- A participant reached as a ROOT is reached from nowhere, so its edges are seeded by a pass of their own —
  **without** marking it `isGraphNode`, which would make `typeHasGraphAdapters` answer true for a container.
- Pass 2 must walk a participant's FIELDS as well as iterate its ELEMENTS. Doing only the latter left a
  hand-written holder's own edges unwired: correct write, stashed ids in the fields, SIGSEGV on first deref.
- "Hand-written" is exactly "has an AST body" — not the synth flags. The `Shared<X>.deserialize` forward
  `computeGraphNodeTypes` installs is neither, so asking the flags gave the TRIAD a twin.
- ⚠️ `DynamicArray<Shared<X>>` had never had a read half for ANY `X`, graph or not: the
  `Result<Shared<X>, Owned<Error>>` its element read binds is minted only by `computeGraphNodeTypes`, which
  runs AFTER the destructibility fixpoint, so the monomorph existed unjudged and the container's own
  `match (give __er)` was refused as "a plain value, copied on assignment". The `Owned` box read hit the
  identical trap at `0.9.276`. Both are minted pre-fixpoint now.

**Discovery runs the body against an emitted discard sink.** A derive's edges can be walked field by field
and a hand-written body's cannot, so it is RUN, with every token thrown away; the edges intern on the way
through, which is what keeps the table's length exact before `beginArray` — the positional and numbered
backends have nothing else to bound a read with. One body therefore serves both passes with no mode flag.

**Reading back needs mutable iteration**, because a container's elements are not fields: `IterableMut<T>`,
the protocol `foreach (ref T x in c)` already requires, so a third-party container gets this by implementing
what it would implement anyway. ⚠️ Pass 2 must NOT instead record each element's address during pass 1 —
`DynamicArray.deserialize` grows via `add`, so the buffer reallocs mid-build and every recorded address
dangles; the stash survives because it rides IN the element and moves with it.

Fixtures: `ser_coll_of_owned` (the `Owned` element and root), `ser_graph_coll_write` (both write shapes,
byte-for-byte), `ser_graph_coll` (round trip on json AND positional — **the check is the re-encode**:
`kids` is `[2,3,2]`, and a read that rebuilt two copies instead of sharing one node would come back
`[2,3,4]`), `ser_graph_handwritten` (the hand-written holder, round trip), `ser_graph_handwritten_node` (a
hand-written NODE with a `Weak` back-edge — a cycle, round-tripped and leak-free).

**A hand-written type as a NODE shipped too (`0.9.279`)**, which is what makes the rule general rather than
nearly-general: its four walk helpers are its twin, and the one thing that could NOT follow the derive is
the root spelling — a node's `deserialize` must hand back `Result<Shared<This>, …>`, which
`computeGraphNodeTypes` rewrites in place for a derive, and there is no rewriting a body whose `return`
constructs a `This` (that by-value body is exactly what fills a SHELL). So the author's signature is left
alone and the handle root is a synthesized second entry point. ⚠️ A predicate that decides whether to emit a
walk must stay the MIRROR of what that walk acts on: `graphPartIsEdge` did not unwrap `Optional` while
`emitGraphFieldWire` does, and an `Optional<Shared<X>>` field went unwired. ⚠️ And the SANITIZER caught what
the compiler could not: a cycle of two STRONG handles leaks by construction, so the fixture wants the `Weak`
back-edge — the leak was the fixture's, not the emitter's.

**Nothing is left of this arc.** The `copy`-marker defect that made `Map<K, Shared<V>>` uncompilable shipped
in `0.9.283`–`0.9.285`, and the two containers still short of a graph closed in `0.9.293`/`0.9.296`.
`Set`/`SortedSet` of edges is refused BY BOUND — the triad is not `Hashable`/`Equatable` — so edges only
ever arise in the sequence containers and `Map`/`SortedMap`/`SlotMap` values.


Serialization ships today (by-value + object-graph + polymorphic contracts) with **two backends — `json` (text)
and `binary` (KBIN)** — see [SPEC.md](SPEC.md) "Serialization". What remains is additive library + hardening:

- **Deserialize breadth** — `FixedArray<E>`/`InlineArray<T>#(N)` read, now its own row, KR-342; a bare `serializeJsonBuffer`/`deserializeJsonBuffer` of an
  intrinsic value. (A `const` field is a separate general language gap — doesn't parse today.)
  ✅ The enum half of this bullet SHIPPED with the derives: a bare `serializeJsonBuffer`/`deserializeJsonBuffer` of an enum value works
  (the cause was the missing `<Enum>__as_Serializable` vtbl, not a missing wire form), and so do
  generic enums, per instantiation. See *Derive follow-ons* in §2.
- **Binary backend follow-on.** Delta/snapshot replication stays ENGINE-level (above serde); generic byte
  compression is an io-adapter layer (§1 transform adapters), not a serde concern. The schema-locked
  positional mode is no longer deferred: it is the *Positional binary backend* row, built on the design below.
- **Field addressing — SHIPPED `0.9.257`–`0.9.262`.** Where it came from: a six-field
  frame measured 24 bytes of data and 91 on the wire under KBIN, because every object carries every field NAME. A
  per-stream name-interning scheme (the `encoding/gob` shape) was BUILT, measured at 226 bytes where 338 was,
  and **reverted before commit** — kama's serialization sits behind contracts precisely so there can be several
  serializers, and a size knob on the self-describing one hard-codes one consumer's problem into the stdlib
  while making KBIN stateful. ⚠️ **Do not re-propose interning.** The size need is answered by the positional
  back end, which is a different ADDRESSING rather than a cheaper spelling of names.
  What the language surface now is lives in [SPEC.md](SPEC.md) § *Serialization*; the reasoning is in the git
  log. Five things worth keeping here because they were learned by BUILDING, against a design that said
  otherwise:
  - **A generic `Serializable<K>` cannot exist** (measured): a type conforming to `Emit<string>` and
    `Emit<int32>` at once needs two `emit` bodies differing only in a parameter type, and kama refuses that as
    overloading. That is why the key carries every form and the backend keeps the one it is — not a query.
  - **`FieldKey` needed a third case, `Position(rank)`.** The design said a positional reader answers
    `Id(counter++)`. It cannot: the derive looks an `Id` up by VALUE and a positional reader never sees one, so
    `@field(id: 30/20/10)` reported 0,1,2 against a switch labelled 10,20,30 and every field missed. Rank and
    id value also cannot share a switch — with ids `(5, 1)` the label 1 means slot 0 as an id and slot 1 as a
    rank. One case per addressing.
  - **`variant(name, index)` had to join the contract.** The derive spelled a tagged enum's discriminant
    `writeString(variantName)`, so no addressing change could reach it — the name rode through as the *payload*
    of the `"tag"` field. The value vocabulary had one member per scalar shape and none for a discriminant.
  - **`writeSome()` and the reader's `endObject()` likewise.** An `Optional`'s `Some` arm carried no presence
    marker (a self-describing reader recognises presence by the bytes; a positional one has nothing to look
    at), and `moreFields` alone cannot tell a counting reader when to pop a frame, because the derive calls it
    several times on one frame and ignores the result. Without `endObject` a positional reader is not
    implementable at all.
  - **`beginObject(count)` is asymmetric with `beginArray(count)` on purpose:** an array's length is RUNTIME
    data so it goes on the wire and the reader reads it back; an object's field count is COMPILE-TIME shape, so
    the reader is told instead. A corollary that has to be stated: a positional backend cannot carry a GRAPH,
    because a table's size and an entry's field count are runtime facts no positional writer states either.
- **`@bits(n)` per-field bit-packing — NON-GOAL, and now deleted** (it went with the field-addressing row).
  It was never implemented: its whole body set the "field is marked" flag and it never read its arguments, so
  `@bits(4)` and `@bits(banana)` were equally accepted, it appeared in no SPEC text, and it was used in zero
  files — while silently standing in for `@field`. **What answers the need instead:** a packing BACKEND may
  spend one bit on a `bool` inside its own `writeBool` and flush at `endObject` — that is Cap'n Proto's win, it
  needs no attribute and no contract member, and it stays available. An author who wants bit-exact integer
  fields packs them into the smallest integer carrier in their own type, or hand-writes `serialize`. Measured
  on a `bool`+`uint8`+`uint8` record: hand-packing into a `uint16` costs 2 positional bytes, exactly what
  `@bits(1)/(3)/(7)` would have cost, against 3 for the natural fields. ⚠️ The carrier must be the SMALLEST
  that fits — the same record in a `uint32` costs 4, *worse* than not packing. The deciding argument was not
  size though: `@bits(4)` would mean four bits positionally, a whole byte in KBIN and a JSON number in text —
  one declaration with a wire form chosen elsewhere and never visible at the declaration, which is a hint, and
  GOALS favors explicit over implicit. It would also have cost two permanent contract members only one backend
  could honor.
- **Serde layering — SHIPPED `0.9.267`–`0.9.269` (2026-09-09).** The graph algorithm is
  `std::serialization::graph::ObjectGraph<T>`, a library type over the ordinary token protocol; the compiler
  emits per-node ADAPTERS against five prelude contracts (`GraphSerializable`/`GraphDeserializable`/`GraphRoot`,
  `GraphSerializer`/`GraphDeserializer`); the 8 envelope members left `Serializer`/`Deserializer`; the C
  substrate left `kama_runtime.h`; `Owned<X>` serializes inline (the triad's own conformance); the envelope is
  ordinary tokens, so **every backend carries a graph** (`ser_pos_graph`, `ser_num_graph`); the root is spelled
  `ObjectGraph<T>`. What the language surface now is lives in [SPEC.md](SPEC.md) § *Serialization*; the
  reasoning in the git log. Verdicts on what the design surfaced, each measured while building:
  - **A tagged-enum payload holding `Shared`/`Weak`** — *scheduled*: extend the enum derive with the adapter
    form (`writeNode`/`readInto`/`wireEdges` over the live variant's payload); mechanical now that the node
    adapters exist. Today refused with "`Shared` has none" (probed 2026-09-09).
  - **A collection OF graph nodes / edges** (`DynamicArray<Shared<X>>`) — ✅ **SHIPPED `0.9.277`/`0.9.278`**,
    and NOT the way this bullet predicted: it needs no edge protocol and no conformance on the collections
    at all. See *The graph channel* above. (`DynamicArray<Node>`, a collection of nodes BY VALUE, is a
    different thing and remains out — a node has identity, so it belongs in the table, not inline.)
  - **A collection OF `Owned<X>`** (`DynamicArray<Owned<X>>`) — ✅ **SHIPPED `0.9.276`**, and the language
    question this bullet posed was answered by `0.9.275` instead: nothing hops through a `const ref T` any
    more, so nothing asks whether one may name a smart pointer. What was actually missing was a
    `deserialize` for `Owned<X>` that is not a method on the triad.
  - **A fat `Owned<Contract>` field** — ✅ **SHIPPED `0.9.1008`** with SPEC *Serialization*'s one rule for a value whose
    declared type does not fix its concrete one: written
    `{"type":"Rect","value":{…}}` by the class it holds, read back over the program's implementors, as a field, an
    element and a box handed to a back end; walked inline when it is part of a graph (`tests/contract_owned_serde`).
  - **Stable explicit type indices for graph nodes** — ✅ **answered `0.9.1006`** another way: an entry names its type
    on every back end, so adding a node type renumbers nothing (`tests/ser_graph_type_name`).
  - **`ObjectGraph` over an `Owned<T>` root** — *non-goal*: an `Owned` tree is a by-value tree now.
  - **The stdlib `Weak<Contract>` does not monomorphize** (`weak.kama:36`, `tryUpgrade`'s `Shared.make` cannot
    infer its arguments over a contract element; no fixture ever used it) — a *bug*, its own row.
  - **A temporary passed to a contract-typed parameter** (`serializeJsonBuffer(v: ObjectGraph::<T>.of(…))`)
    takes the address of an rvalue in the emitted C — a *bug*, its own row; bind a local meanwhile.
  - **A generic ctor in argument position does not infer its type argument from the ctor's own arguments**
    (`f(v: ObjectGraph.of(root: r))` needs `ObjectGraph::<T>`) — the known "inference reads the destination"
    limit; recorded, not scheduled.
  - **A fat→concrete downcast** (`cast<Shared<T>>(fat)`) — a language question the design surfaced; not
    needed (root recovery is the synthesized `takeRoot`).
- **⛔ ARCHITECTURE REVIEW — 2026-09-09, and it blocks the graph-gaps row.** Work on a collection of edges
  stopped when the maintainer judged the shipped layering over-engineered. Everything below was **measured**
  against `0.9.269`; nothing was built. **It wants its own row — the maintainer should place it above the
  graph-gaps row.**
  - **The docs are wrong about reach.** `DynamicArray<Shared<Leaf>>` fails on the **by-value** path — *"field
    `kids` has type `DynamicArray`, which cannot be serialized … `DynamicArray` has none. Give it
    `@generate(Serializable)`"* — advice that cannot be followed, blaming the container when the ELEMENT is
    the cause. `computeReachesPointer` does not walk a LIBRARY collection's type arguments, so the owner is
    never a graph node. [SPEC.md](SPEC.md) § *Serialization* and the `computeReachesPointer` header comment
    both claim it does. Both are wrong, and the comment has claimed it since Phase A.
  - **The "collection OF nodes is not walked yet" message has nothing to do with collections.** It fires only
    for `Owned<Shared<X>>`, reporting the subject as `std::memory::Shared<Leaf>` — it calls a smart pointer a
    collection. `InlineArray<Shared<X>>` is refused earlier (an element must be a `value`), so no intrinsic
    collection of edges can exist at all.
  - **The adapters POLLUTE the user's type.** `head.typeName()` and `head.typeIndex()` compile from user code
    on a user's own `@generate` node type: 7 synthesized public members + 3 conformances, because a contract
    member must be `public`. Nothing in `tests/ examples/ bench/ lib/ prelude/ seed/` calls them outside
    `graph.kama`, so removing them is **not** a source break.
  - **`43dd3dd`'s outcome is right; its mechanism is not.** An `Owned` subtree IS a subtree rather than a
    table entry — keep that. But `Owned.serialize` is the first **domain** method ever put on the triad
    (`Owned`'s whole surface at `6dac7f0` was ctors + `deref`/`derefMut` + `release`), and the emitted C shows
    it **shadows** the pointee through the deref fallback — harmless today only because both write the pointee
    inline byte-for-byte. [SPEC.md](SPEC.md) bans shadowing at every binder; the deref fallback is not covered
    by that check. The compiler can walk through an `Owned` inline on its own (`graphNestOf` already answers
    `{"owned", X}`), so the conformance is unnecessary.
  - **`fab2c89` bundled two separable decisions.** **A** — the envelope became ordinary tokens, which is what
    bought positional/numbered graphs and simpler backends. **B** — the algorithm moved to the library, which
    alone produced the 5 contracts, the 7 public members and the `ObjectGraph<T>` ceremony. **A does not
    require B**, and the benefit that justified B — a library author writing a different driver — was measured
    at ONE consumer, a fixture deliberately forging a corrupt wire.
  - **The container seam is small.** `foreach` is lowered structurally (`iterator()`/`iterMut()` by name,
    direct monomorphized calls, no vtable) and `iterMut()` is ungated on `DynamicArray`/`Deque`/`FixedArray`/
    `View`, so the write and wire passes need **no contract**. Only read/**build** does — you cannot iterate a
    container into existence. Element receivers are proven: `xs[0].m()` and `foreach (ref T e in xs)` both
    compile, so **no language ruling gates the walk**.
  - **Restricted-private contract members are a NON-GOAL** (decided 2026-10-16, shipped `0.9.646`). A contract
    member is public by definition and takes no visibility word; who may call it is said by a parameter only that
    caller can build (a key type whose `ctor` it alone is granted). SPEC § *Contracts* records it beside the refusal.
  - **Open questions, ANSWERED 2026-09-09 by probe:**
    - **Is `ObjectGraph<T>` load-bearing after `43dd3dd`? NO.** A pure-`Owned` tree round-trips **by value**
      today with no `ObjectGraph` anywhere, re-encoding byte-identically — which is the case that originally
      motivated the wrapper. What remains is only the graph-root spelling, and `Shared<T>` as a root is
      refused **by choice** (`tests/xfail/graph_root_shared`, *"a graph root is `ObjectGraph<T>`"*), having
      been the working spelling at `6dac7f0`. So the ceremony is revertible.
    - **Can a compiler-owned driver emit the token envelope with no `Serializer` graph members? YES, by
      construction.** `graph.kama` already writes the whole envelope in ordinary tokens
      (`beginObject`/`field`/`writeU64`/`beginArray`/`variant`/`endObject`) from library code, so emitted C
      can make the same calls. **Decision A survives a compiler-owned walker.**
    - **Does `Map` expose a mutable VALUE iterator? YES, and ungated** — `valuesMut()`
      (`map.kama:266`), exactly like `iterMut()` on the sequence containers. Value-position edges are
      walkable; key position stays impossible by bound.
    - **Does the wire walk compose for nested containers? YES** — a nested mutable `foreach`
      (`foreach (ref DynamicArray<int32> inner in outer) { foreach (ref int32 x in inner) … }`) compiles and
      runs, so a compiler-emitted wire pass can nest.
    - **Can a synthesized conformance attach to the intrinsic fat `Shared<Contract>`? MOOT** — the corrected
      design keeps the triad method-free and recognizes edges by identity, so nothing is attached to it.
- **More back ends (library, no compiler change)** — YAML; **XML**/**HTML**. Each is a `Serializer`/`Deserializer`
  impl + its own `serialize<Format>Buffer`/`deserialize<Format>Buffer` pair. (`std::encoding::base64` shipped `0.9.197` as its own small module, with
  `::hex` beside it — SPEC § *Encoding*.)
- **A back end's ENTRY POINTS are a convention, not a contract** — the defect the line above quietly
  describes. `Serializer`/`Deserializer`/`Serializable`/`Deserializable` are real contracts
  ([prelude/global.kama:207](../prelude/global.kama)), but each back end's `serialize…Buffer`/`deserialize…Buffer`/`…Stream` are **bare free
  functions**, duplicated per back end (`text/json/json.kama`, `binary/kbin/*.kama`) with nothing
  checking that a back end supplies them or that their signatures agree. "A drop-in twin of the JSON back
  end" is true only by discipline. Wants a `Format` (or `Codec`) contract carrying the three, so a back end
  is a checked implementation. It is also the source of the **one** name collision in the flattened-stdlib
  measurement (json vs binary, before `0.9.265` put the format in every entry-point name). Take it with the std-lib cleanup pass, not before.
- **Serde naming — SHIPPED `0.9.292`.** Every level is one axis now and every leaf is a format:
  `std::serialization::text::json` and `std::serialization::binary::kbin`, with
  `KbinNamedSerializer`/`KbinNumberedSerializer`/`KbinPositionalSerializer` beside `JsonSerializer`.
  Addressing qualifies a name only where there IS a choice — `kbin` has three, JSON's is inherently named.
  ⚠️ The rule it establishes, for whoever adds the next back end: **a module names a FORMAT; the medium is
  the level above it.** `binary` was squatting on the medium name because kama's binary format had none,
  which is also why the type names mixed axes. `…Writer`/`…Reader` had gone earlier for colliding with the
  `std::io::Writer` sink the type owns.
  **Successors the maintainer has in view:** `text::yaml` (addressing inherently named, so `YamlSerializer`
  with no qualifier, exactly like Json) and `text::csv` — ⚠️ **csv is not shaped like the others and needs a
  decision before it is built, not during**: it is flat and tabular, so a `Serializable` with a composite
  field has no CSV representation at all. The maintainer's steer is to *limit it to the shape it is* — a
  backend typed to a row shape it takes and returns, rather than a general `Serializable` backend that
  refuses most types. It also has an addressing axis of its own (header row = named, none = positional), so
  it would take the `{Addressing}{Format}` form `kbin` uses rather than the bare one.
- **`@deprecated` as a general declaration marker — NON-GOAL** (maintainer, 2026-09-11). The FIELD meaning
  is shipped and is the whole of what was wanted: read when present, never written, name and id still
  reserved for duplicate detection (verified — an old stream's field reads back, a new write omits it).
  A general marker on a method or type was the other half, and it is refused on two counts. The
  maintainer's: *"that is what comments or the delete key is for."* And a structural one — it was specified
  as a **use-site warning**, and kama deliberately has no stderr warning channel: a soft `warning()` was
  REMOVED, with `run_tests.sh` failing any fixture whose stderr matches /warning/i, "because a warning is
  the compiler saying it does not believe its own output". Building it as specified would trip the harness
  by design. (`DiagSeverity::Warning` survives for LSP-only diagnostics, so an editor-only deprecation hint
  remains possible if it is ever wanted — but it is not this row.)
- **Optional/default *function/constructor* parameters (language, adjacent)** — the "options struct with
  optionals" ctor pattern. A **non-goal**, settled by the audit: one way to do a thing (GOALS 4) — named static factories + named params cover it, and SPEC § *Generics* says the same.
  (Distinct from **default *type* parameters**, which shipped.)

<a id="s5"></a>

## 5. 1.x — systems & runtime (post-1.0)

Capabilities built on the finished language — the substrate the engine needs (asset I/O, scene serialization,
networking). The MCU/embedded language surface and the const-eval ladder are done ([SPEC.md](SPEC.md),
[MCU_READINESS.md](MCU_READINESS.md)). Remaining forward work:

### The allocation campaign — opened 2026-09-12, COMPLETE 2026-09-20

What it did, in one paragraph: `kama_alloc`/`kama_free` became the only way heap memory is obtained or
released, delegating to a global allocator that defaults to `malloc`/`free` and that a program can
replace; every raw site in emitted C, the runtime headers, the OS seam and the prelude moved onto them,
which also ended the ~20 blocks allocated by one family and freed by another (correct before only because
every family was libc); error boxing draws from an allocator like every other box; and `--no-heap` judges
what the program REACHES, consistently, rather than every imported body. A provable callee behind a
contract slot was left open, turned from theoretical into measured — see the serde note under *Non-goals*
below — and shipped in `0.9.659`: a slot is an edge to every implementer the program defines (SPEC
*No-heap subset*).

⚠️ **`docs/design/allocation.md` was DELETED when the last row shipped** (`0.9.412`), by the maintenance
rule for `docs/design/`. This section and SPEC are its record; the reasoning behind each step is in the
git log, and the verdicts it was the only home for are kept below rather than lost with it.

**Step 1 shipped** (`0.9.347`–`0.9.348`). `--no-heap` judges what the entry points reach, over a call graph
read from the emitted C, and C the compiler cannot read declares itself with `@heap extern fn`. Its record is
SPEC *No-heap subset*, docs/targets.md (the section-GC contract).

**Step 2 shipped** (`0.9.366`–`0.9.369`). One funnel, `kama_alloc(n, align)`/`kama_free(p, n, align)`,
carrying each block's LAYOUT because the `Allocator` contract promises it (`allocate(bytes, align)`/`deallocate(pointer,
bytes, align)`); `tools/check-alloc-funnel.sh` keeps the C allocator inside it, and the san leg's `KAMA_ALLOC_CHECK`
proves every release hands back its exact layout. The record is SPEC (*Allocator*, `sizeof(ptr:)`/`alignof(ptr:)`).
Verified on Linux, wasm and Windows (2026-09-17: the Windows branch of `kama_os.h` needed no
change; two guards did, for msys2's gawk and its missing python3).

**Step 3 shipped** (`0.9.377`–`0.9.378`). `@globalAllocator type resource Pool implements GlobalHeap`
replaces the funnel's default: one instance, `= {0}` in the entry TU, shared by every isolate. With a declaration
every funnel fact in the no-heap walk is an edge into the pool, so its body decides. `Shared.adopt` and the
`SortedMap` root now draw from `A`, and a bare `new` needs `A == GlobalAllocator`. The record is SPEC *Global
allocator*.

**Reaching the instance — SHIPPED `0.9.411`.** `globalHeap::<Pool>()` gives the one instance as a place
(`ref Pool`), checked against the declared `@globalAllocator`. The record is SPEC *Global allocator* (*Reaching the
instance*); `tests/global_allocator_reach{,_units}.kama` assert a live count directly, which
is what the fixtures had to prove by exhaustion before it.

Three things it turned up, none of them in the plan it was picked up with:
- **The forward declaration is not a multi-TU concern.** The instance is emitted where the ENTRY function is, i.e.
  AFTER every body in that TU — in the emitted C of `tests/global_allocator_serde.kama` the definition sat at line
  7497, below `kama_main` at 7422 — so nothing could name it, the declaring file included. One `extern` in
  `emitHeaderContent` covers both builds, because the single-file path inlines that content into the same stream.
- **`invocationReturnsPlace` resolves a bare call through `_funcs`**, so an intrinsic with no entry there answers
  FALSE and `ref Pool` would not bind: the place would be copied, which for a `resource` is refused. Three sites
  had to agree, not one.
- **The escape rule refused the intrinsic and a plain module `static` by the same line, for the same wrong reason.**
  The maintainer's call (2026-09-20) was one predicate over both rather than a carve-out for the builtin: static
  storage outlives every frame unconditionally, so it is the least conditional of the three roots, and every
  comparable language treats it as the easy case (Rust's `&'static`, a Meyers singleton, a Go package-level var).
  `static Counters g; fn ref Counters counters() { return g; }` is now legal for everyone
  (`tests/reffn_static.kama`); a local that merely shares a static's name is still refused
  (`tests/xfail/reffn_static_local.kama`), which is why the root resolves as a SYMBOL and not as a bare name.

**The Windows path seam shipped** (`0.9.416`), and closed the campaign. `kama__wpath` converts into a
caller-owned `kama__wpathbuf` on the stack, so the ten `std::fs` path externs allocate on no target and a
`--no-heap` program may `stat`, `rename`, `remove`, `createDir`, `removeDir` and `File.open`. The record
is SPEC *No-heap subset*; the measurements and the ⚠️ `KAMA_NOINLINE` stack rule are in
[docs/platforms/windows.md](platforms/windows.md), because they are Windows facts rather than language
ones. `readDir`, `readFile`, `createDirAll` and `removeDirAll` stay heap on every target, for reasons of
their own, and `tests/xfail/noheap_flag_fs_readdir.d` pins that boundary.

**Non-goals the campaign settled** — kept here because the design doc that decided them is gone:

- **A per-call error allocator is a NON-GOAL.** The question was whether `Serializable`/`Deserializable`
  should carry `Result<T, Owned<Error, A>>` so a caller can put errors in the same arena as the values.
  It should not: the error box already follows the program's DECLARED allocator, so the case this serves
  is narrower than it looks — a program wanting its errors in a different arena from its global pool,
  when `@globalAllocator` exists precisely so one pool answers for everything. Against that, the contract
  change is source-breaking for every hand-written serde in every consumer, and it puts an allocator
  parameter in the signature of the most-implemented contract kama has. If a per-arena error is ever
  wanted, it is wanted for fallible APIs in general and belongs to a design for those, not to serde.
  What that left unproven shipped in `0.9.659`: dropping a boxed error dispatches a destructor
  through a contract, and the walk now resolves the slot to every implementer's destructor, so the same
  serde program builds under `--no-heap` with a pool (`tests/noheap_pool_serde.d`).
- **A per-isolate override of the DEFAULT allocator is a NON-GOAL.** What it would redirect is exactly
  what crosses isolates by construction — a spawn bundle allocated in the parent is freed in the child,
  strings and boxes travel over channels, a channel's ring is shared by both ends — so each would be
  freed into the wrong allocator, which is the hazard the singleton exists to prevent; and it would make
  allocation implicit (GOALS #5). What remains outside explicit per-isolate allocation is what has no
  `A` at all (`string`, `Formatter`, `Owned<Error>`, runtime internals); if that ever matters, the answer
  is giving those an `A`, not an implicit override.

- **Reflection + declarative serialization** — see §4; back ends follow as modules. Rides on the shipped
  `std::fs`/`std::io` for asset + scene load.
- **Container / data-structure reach — honest non-goals.** The core containers ship (`DynamicArray`/`FixedArray`/
  `InlineArray`/`string`, `Map`/`Set`, `Deque`, `PriorityQueue`, `SlotMap`, `BitSet`, `SortedMap`/`SortedSet`,
  `OrderedMap`/`OrderedSet`, `View<T>` — see SPEC). Shipped `0.9.689`: a bounded inline vector, `InlineDynamicArray<T>#(N)`. **Not** planned as stdlib: general **linked lists** (mostly a cache anti-pattern in
  data-oriented engines — the useful form is an intrusive free-list / LRU); raw **BSTs** (subsumed by the sorted
  map); **spatial trees** (quadtree/octree/BVH/k-d — engine-specific); **a multimap or multiset** (decided
  2026-10-16: `Map<K, DynamicArray<V>>` answers it, and only C++ ships one); **an LRU cache** (decided 2026-10-16:
  `OrderedMap` plus its move-to-end is the whole of it, Java's `LinkedHashMap` precedent). A concurrent map is §6's
  question, not this list's.

<a id="s5-borrowed-entry"></a>

### A map's entries are copies (KR-429)

**Filed 2026-11-20, when the sorted map came to list as `Map` does** (`0.9.1013`, SPEC's `SortedMap`: `foreach`,
`values()`, `entries()` and `range()` walk the tree in place). Every kama map's `entries()` yields an `Entry<K, V>`, a
`resource` owning a copy of the key and of the value, so it exists only when both are `Copyable`, and the sorted map's
`range(from:, to:)` yields keys alone, reaching a value through `getRef` at O(log n) each. Rust's `BTreeMap::iter`/
`range` and `HashMap::iter` yield `(&K, &V)`: a borrowed pair, no copy, any value type; C++'s and Abseil's iterators
reach a `pair<const K, V>&`.

**Why kama has none yet.** kama has no lifetimes (GOALS 3e), so a borrow handed out per step is a view: stack-only and
minted only by the view itself or by the type it views, through a `@viewable` contract (SPEC, *A view is minted by the
type it views*). A pair of places minted per step by the map's iterator, not by the map, is a mint the rule does not
grant today. `Optional` of a view is already a view, so `Iterator<EntryView<K, V>>` is shaped like `Tokens.next()`.
**Verdict: scheduled, brief first.** The brief decides who may mint the pair (a grant the iterator inherits from the
map that minted it, or the pair as a view that holds no raw pointer, only places the iterator lends), whether
`entries()` moves to it for every map or keeps its copies beside it, and whether `range()` then yields pairs.

<a id="s5-erased-allocator"></a>

### Std's erased allocator (KR-425)

**Filed 2026-11-19, the third decision of the ruling that made a generic instance a function value.** Since
`0.9.1004`–`0.9.1005` a generic function's instance and a generic or prelude type's member are function values with
one address (SPEC *Function pointers*), so an allocator erased into a pointer and its functions is library code:
`GlobalAllocator::allocate` binds an `fnptr Optional<UnsafePtr> Alloc(ref GlobalAllocator self, usize bytes, usize
align)`, and an instance of a generic `fn … alloc<A: Allocator>(…)` is the thunk for any `A`. A library that holds the
program's memory can then take the program's allocator without a type parameter in every type's name
(`GainNode<BumpAllocator>`), which a make does not infer.

**Why std's own is its own verdict.** The erased form holds a pointer to the allocator it names, so a safe surface has
to keep that allocator alive as long as any handle does: counted (`Shared`/`Weak`), borrowed for a scope (a view), or
the arena's own lifetime. Rust's `allocator_api` makes the allocator a type parameter (`Vec<T, A>`) and never erases
it; Zig's `std.mem.Allocator` is a by-value `{ptr, vtable}` whose lifetime is the programmer's; C++'s `pmr` holds a raw
`memory_resource*` with the same caveat. Verdict: scheduled, brief first — where it lives, its lifetime rule, and
whether an `Allocator`-generic collection takes it as one more `A`.

<a id="s5-mcu-fibers"></a>

### Fibers on bare metal (KR-233)

**Ruled 2026-10-22, as KR-3's decision 15.** A microcontroller has no `Poller`. A fiber there needs:
- a Cortex-M switch, about ten instructions;
- stacks drawn from a static pool, sized at build time, so `--no-heap` holds;
- wakes from an interrupt handler through an ISR-safe ready queue.

Parking already allocates nothing, because the waiter record lives on the fiber's stack. This comes after KR-3's
native scheduler, beside KR-19's MCU packaging, and wants hardware to verify on.

<a id="s5-second-core"></a>

### A second core on a multicore MCU (KR-346)

Filed 2026-11-07, when std came to bare metal (`0.9.879`, SPEC *Building*). An RP2040, an STM32H7, an nRF5340, an ESP32 and an ESP32-S3 have two cores, and embassy-rp's `spawn_core1`
runs code on the second. kama refuses `spawn` on bare metal, because a `static` there is one plain C global (`KAMA_ISOLATE_LOCAL` is empty), so two
cores running isolates would share every isolate's statics. The order is per-core statics first (a section per core, or the core's id
selecting a block), then a spawn onto a core, with a hand-off that crosses cores. **Verdict: scheduled, design first, with KR-19** and
after KR-233, whose fibers already give one core concurrency. **It inherits a premise of `Atomic` on bare metal** (shipped
`0.9.883`; SPEC's `Atomic<T>`, [mcu.md](mcu.md#atomic-on-a-chip-without-the-instruction)): it masks interrupts for a width or
read-modify-write the chip lacks, which is sound on one core only, so this row replaces that mask with a cross-core lock (an RP2040's
SIO spinlocks, as the Pico SDK's `pico_atomic` does; on an ESP32 or S3, a spinlock on `s32c1i` with interrupts off, as
ESP-IDF's `stdatomic.c` and TinyGo's two-core scheduler do) or refuses those widths on a second core.

<a id="s5-arm-pre-v6"></a>

### `Atomic` on an Arm core older than v6 (KR-355)

Filed 2026-11-09, when Xtensa got its mask (`0.9.887`, [mcu.md](mcu.md#atomic-on-a-chip-without-the-instruction)). An ARMv4T or
ARMv5TE core (an ARM7TDMI, an ARM926; a GBA, a Nintendo DS) has no `ldrex`/`strex`, so the C compiler reports no width lock-free
(`__GCC_ATOMIC_INT_LOCK_FREE` is 1 for `thumbv4t-none-eabi` and `armv5te-none-eabi`), and `kama_atomic.h` writes a mask only for
M-profile, RISC-V and Xtensa. Every `Atomic` and `Locked` there stops the build at the C compiler, naming the cell, which
`tools/check-embedded.sh` holds. `portable-atomic` masks such a core by setting CPSR's I bit (and F, with its `disable-fiq` feature).
**Verdict: scheduled**, as the same rule as every other bare-metal core: a width the chip lacks masks. The one design question is
Thumb-1, which has no `mrs`/`msr`, so the mask must run in ARM state (an `arm` function, or a `bx` into an ARM stub). QEMU's
`-cpu arm926` on `-M versatilepb` runs an ARMv5TE, and `arm-none-eabi-gcc` in the `kama-mcu` image builds for it.

<a id="s5-board-entropy"></a>

### Board entropy for `std::random` (KR-347)

Filed 2026-11-07, when std came to bare metal (`0.9.880`, SPEC *Building*). `std::random`'s OS entropy (`getrandom`, `BCryptGenRandom`) has no counterpart on bare metal, so
its OS half is refused there, and so is `std::uuid`'s random version 4. A board with a true random peripheral (an STM32's RNG, an
nRF's RNG, an RP2040's ring oscillator) supplies it the way a board's clock is (`@monotonicClock`): a declaration on a type implementing an entropy
contract, emitted as the symbol the seam calls, and a compile error naming the chain when a program reaches entropy with none
declared. Rust's `getrandom` crate takes a `register_custom_getrandom!` symbol for the same need. **Verdict: scheduled**, built on
the clocks' machinery.

<a id="s5-isr-shared-cell"></a>

### `main` and an interrupt handler share a cell only through `unsafe` (KR-340)

Filed 2026-11-07, while ruling `Atomic.wait` (KR-3 step 2, W5). An `@interrupt` handler takes no parameters, so whatever it
shares with `main` is a module `static`, and on bare metal a `static` is one plain C global. A `static` holds no
`resource`, though, and `Atomic<T>` is one, so the safe spelling is refused: *"`Atomic<bool>` is a `resource`, though it owns
nothing"*. Through `0.9.869` that message said "owns memory", which was false. What compiles today is
`static UnsafePtr<Atomic<bool>>`, set from `main` in an `unsafe fn` and read the same way in the handler (probed
`--target embedded`). A plain `static bool` is accepted, and C may hoist its load out of `main`'s loop, so a flag the handler
sets is never seen.

| | an interrupt handler's flag |
|---|---|
| C | `volatile sig_atomic_t`, or a C11 `_Atomic` global |
| Rust | a `static AtomicBool`, which needs no `unsafe` since an atomic is `Sync` |
| Zig | a global `std.atomic.Value(bool)` |

On a hosted target a `static` is per isolate (`_Thread_local`), and a foreign thread's callback reaches a cell through the
pointer its C API hands it, so the case is bare metal, and a signal handler on the thread that installed it. **Verdict:
scheduled, design first, with KR-233**, whose fibers wake from an interrupt handler through the same kind of cell. The
question to rule is whether `Atomic<T>` alone is admitted as a `static`, or whether a `static` gains an atomic kind of its
own. `Atomic<T>` owns nothing and has no teardown. What admitting it would still need is a rule that nothing moves it out
of the `static`; no `static` has held a `resource` yet, so that rule has never been needed or probed.

**Two constraints from std on bare metal (`0.9.881`).** A board hook's instance (`@monotonicClock`) is a zero-initialized C global
whose fields may be `Atomic`, as a `@globalAllocator` pool's are, so a clock's tick count already has a safe home; whatever this
row rules should agree with that shape rather than add a second one. And `Locked<T>` on bare metal takes no lock,
which is sound only while nothing but `main` can reach it: an answer here that lets an interrupt handler reach a `Locked` must
make it an interrupt-masking critical section there (Rust's `critical-section`, `cortex_m::interrupt::Mutex`), not leave it a
no-op, since a handler spinning on a lock `main` holds never returns on one core.

<a id="s5-file-watch-macos"></a>

### `std::fs::Watcher` on macOS (KR-393)

**The Mac's: FSEvents runs only on Apple hardware.** Filed 2026-11-14, when the watcher shipped for Linux, Android
and Windows (`0.9.955`; SPEC's *Watching for a change* has the surface and its reasons). macOS does not derive
`FILE_WATCH`, so `Watcher` is refused there by name, as on wasm.

**What is fixed, and what is the Mac's.** The surface (`Watcher`, `WatchEvent`, `WatchError`) and the seven
`tests/fs_watch_*` fixtures are the same on every OS. Each fixture asserts what an event promises (its path arrives, and a
rename pairs where the OS pairs it), never a whole sequence, so each should pass on macOS unchanged. The Mac's work:
- `macos` in the driver's `FILE_WATCH` list (`derivedTargetFlags`), and `Darwin` out of `run_tests.sh`'s
  `target_refused`, which SKIPs the watcher fixtures on a macOS leg until then (CI #493 failed them there as refused);
- a third `Watcher` twin in `lib/std/fs/watch.kama`, gated `OS_MACOS`, beside the Linux and Windows ones;
- its C in `kama_os.h`.

**The brief's expected shape**, written before anything was measured on a Mac:
- An FSEvents stream with `kFSEventStreamCreateFlagFileEvents` and `WatchRoot`, one per `Watcher`, with its dispatch
  queue waking the isolate's `Poller`, so `next()` parks a fiber as a socket's read does.
- `MustScanSubDirs` is `Rescan(root)`, and `RootChanged` is `RootGone(root)`.
- FSEvents watches a tree, not one directory, so a non-recursive root filters out deeper paths.
- A watched file is watched through its directory, filtered to its name, as on the others.
- Whether FSEvents pairs a rename is undocumented. A rename is two events unless the Mac measures otherwise.
  `notify` does not pair them on FSEvents; .NET pairs them by event id.

**The peers on macOS** (read 2026-11-14 for the watcher's brief):
- .NET's `FileSystemWatcher`: FSEvents.
- Node's `fs.watch`: FSEvents for a directory, kqueue for a file, and an overflow passes in silence.
- Dart: FSEvents.
- Rust's `notify`: FSEvents by default, kqueue opt-in.
- Python's `watchdog`: FSEvents, then kqueue, then polling with only a warning.
- Java's `WatchService`: polling, its only macOS implementation; an FSEvents pull request closed unmerged in 2023.

**Measure first.** `bench/watch/` has probes for ReadDirectoryChangesExW and inotify only (`run.sh` refuses other hosts),
so an FSEvents probe in their shape comes first. It should cover the same scenarios:
- a rename, an editor's save, a recursive tree made at once;
- an overflow, the root removed and the root renamed;
- the latency from a change to a waiting thread.

The results go beside `docs/benchmarks/watch-windows.tsv` and `watch-linux.tsv`.

**Elsewhere.**
- iOS has no FSEvents. Its watcher is kqueue's, a directory read again to name what changed in it (KR-281 decision 15, `0.9.1037`); macOS keeps FSEvents beside it.
- FreeBSD's kqueue backend goes with KR-227's leg.

<a id="s5-repro-math-cr"></a>

### `reproducible-float`'s math, correctly rounded (KR-335)

Under the key, `std::math`'s 14 functions that IEEE 754 does not require correctly rounded come from musl 1.2.6 compiled into
the program (`include/kama_libm.h`, generated by `tools/gen-libm`; targets.md has what the key covers and costs). That gives
the same bits on every target, but not the correct ones, and so the bits are only as fixed as the vendored version: a musl
bump that changes a function changes what every replay recorded before it computes.

**The next step, ruled 2026-11-05 as "later, once measured": CORE-MATH** (MIT), correctly rounded throughout. A correctly
rounded answer is unique, so it is the same on every target by definition, it cannot change when the library is bumped, and
each platform could keep a fast FMA path and still agree. What is known without running it: it changes wasm's bits too (to
the correct ones); it leans on `fma`, which baseline x86-64 and wasm compute in software; glibc and CORE-MATH have been
converging on correctly rounded `float32` functions. It was downloaded on 2026-11-05 and not built: compiling and running
downloaded source needs the maintainer's leave. Measure it on wasm before anything else, against musl, per function.

**The fixture changes with it.** `tests/repro_math.d` holds the vendored copy to emscripten's own musl (its expected hashes
come from a C probe built for wasm, independent of kama), so a correctly rounded library needs a new oracle for the same
inputs: MPFR, or CORE-MATH's own results compared across two targets.

**The alternative, for speed only: swap single functions.** Measured on a quiet x86-64 Windows box (`0.9.857`, ns per call,
musl against UCRT with FMA3), the 28 sum to about the same, but musl's `log10` takes 1.9 times as long (`log10f` 2.4), `powf`
1.8 and `tan` 1.4, while its `cbrt` runs twice as fast and `hypotf` 3.7 times. Arm's optimized-routines (where musl's `exp`,
`log` and `pow` already come from) has faster versions of some; a swap changes the bits on every target at once, which the
key permits as long as every target compiles the same copy. Unmeasured.

<a id="s5-shared-libs"></a>

### Prebuilt shared libraries outside an APK (KR-350)

Filed 2026-11-08. The Android app's last step (`0.9.886`) ruled that an APK carries every library its program links
that the device lacks: kama reads the program's `DT_NEEDED`, finds each library where the link found it, and refuses an
APK that could not load. Two cases that ruling left out are scheduled, design first:
- **A native program's prebuilt libraries.** A program linking a prebuilt shared library natively finds it at run time
  only where the system's loader looks. Nothing copies it beside the executable, and nothing records where it is.
  - Each OS has its own answer: an rpath of `$ORIGIN` on Linux; `@executable_path` and the library's own install name
    on macOS, which a prebuilt `.dylib` may need rewritten (`install_name_tool`); the executable's directory, searched
    first, on Windows.
  - kama's own `--webgpu` build reaches wgpu-native through an rpath into the SDK's directory, which a shipped program
    does not have.
  - To survey before designing: Cargo's handling (and `build.rs` copies), .NET's `runtimes/<rid>/native/`, and Go
    with cgo.
- **A library a program opens by name.** `dlopen("libplugin.so")` (a plugin, an optional back end) appears in no
  `DT_NEEDED`, so the walk cannot find it, on Android or anywhere else.

The design must settle three things:
- whether one key names what ships on every host (an APK's `lib/<abi>/`, the directory beside an executable);
- how a native build finds its libraries, as the Android walk does;
- macOS's install names.

<a id="s5-ios"></a>

### An iOS target (KR-281)

Filed 2026-11-01 from the same engine's platform plan, which lists iOS. Probed on `0.9.803` by transpiling only,
since building needs a Mac (Apple licenses its SDK only on Apple hardware). **The iOS work is done on the Mac.**

- **Where kama is.** `--target IOS` is refused. `aarch64-ios-none` derives `OS_IOS`, so std's `OS_MACOS` declarations
  (`std::net`'s `ListenOptions`, for one) fall to their generic branch. A triple's components are its only flags, so
  nothing names the Darwin half that macOS and iOS share. Xcode's spelling, `arm64-apple-ios`, is refused, naming
  `aarch64-ios-none` (`0.9.808`).
- **What it needs beyond the triple.** Apple's clang and the iOS SDK. An app whose loop the OS owns: it runs
  `UIApplicationMain` and drives frames from `CADisplayLink`, the inverted loop wasm already has. And a `.app` signed
  with a provisioning profile. `dlopen` is barred, so KR-24's hot reload stays desktop-only.
- **The verdict: scheduled, not yet designed.** It is a target of a general-purpose systems language, so it is not
  optional. Android's principle carries over, kama runs the platform's own tools, and `main` stays the entry. Also to
  decide: how std spells the Darwin family.
- **Corrected 2026-11-05: on iOS the platform's tool is Xcode itself, so kama drives `xcodebuild` and never builds
  around it.** This page said `kama build` would make the signed `.app` as it makes an APK. App Store Connect validates
  the build environment Xcode writes into `Info.plist` (`DTXcode`, `DTXcodeBuild`, `DTSDKName`, `DTSDKBuild`): a beta
  Xcode's values fail the upload (ITMS-90111, ITMS-90534), and since 2026-04-28 an upload must be built with the iOS 26
  SDK or later. Every other language that ships iOS apps goes through Xcode: gomobile runs `xcrun xcodebuild` on a project
  it generates; Tauri's cargo-mobile2 generates one with XcodeGen and builds it with `xcodebuild`; a Flutter app is an
  Xcode workspace (`ios/Runner.xcworkspace`), where signing is set; Unity and Godot export an Xcode project. **The
  expected shape, to rule on the Mac:** kama builds the program as a static library for `aarch64-ios-none`, generates an
  Xcode project around it from `kama.json`'s `app` block (§ Android, decision 2, one id for both), and `kama build` runs
  `xcodebuild`, which compiles the asset catalog and launch screen, signs with the provisioning profile and exports the
  `.ipa` (`-exportArchive`). kama writes no `Info.plist` build keys, signs nothing and assembles no `.app` itself.
- **Ordered 2026-11-08: next on the Mac after KR-3 step 2 (the pool), before `spawn job`.** The maintainer: *"windows is working on
  android now so we will want to support iOS for games and apps soon as well."* This puts one iOS session inside the ruling of 2026-11-04,
  which had the Mac build all of KR-3 first. Nothing in KR-3 blocks it: the one dependency, a wait with no private Apple symbol, shipped in
  `0.9.871`. **The brief, with rulings owed, covers:**
  - how std names the Darwin family that macOS and iOS share;
  - `std::app`'s iOS half, shaped like the owned `App` and `lifecycle` Android shipped in `0.9.876`: `UIApplicationMain`, frames from
    `CADisplayLink`, and iOS's own lifecycle events (background, foreground, a memory warning);
  - the Xcode project generated from `kama.json`'s `app` block, then `xcodebuild` and signing;
  - the app's icon: whether one image serves every platform (`app.icon`, scheduled here 2026-11-11), actool's 1024-px
    input here, where on Android it would mean images at each density, which kama would have to write. Android names its
    icon by reference today (`android.icon`, `0.9.920`);
  - what CI can run: the simulator on the macOS runner, with a device left to the maintainer;
  - for games, what the engine's packages need underneath them: Metal under `@kama/gpu` (KR-25) and touch under `@kama/window` (KR-26);
  - the pool on a phone's P and E cores, and its 50 µs spin against the battery, both unmeasured (`s6-pools`);
  - the standard directories (std's `temporaryDirectory`, `configDirectory`, `cacheDirectory`, shipped `0.9.923` with iOS
    left here): the sandbox's home is `NSHomeDirectory()`, and whether `$HOME` equals it is unconfirmed. Today `OS_IOS`
    takes the XDG branch (`~/.config`, `~/.cache`) where macOS's `~/Library/Application Support` and `~/Library/Caches`
    are what an iOS app is given, and `temporaryDirectory` reads `$TMPDIR`, else `/tmp`.
- **Research for the brief (2026-11-10; sources read at golang/mobile@1977704, winit@b31115a, cargo-mobile2@6033cb1,
  bevy@6a91165, flutter@fffd8c2, SDL@8b6ae5d, sokol@f3a4229, godot@e6e2a87, dotnet/macios@9eaad50, kotlin@f00c1ad).**
  The probes below are still owed, so none of it is measured on kama yet.
  - *Frames.* Every project drives them from `CADisplayLink` (sokol, Flutter's `DisplayLinkManager.swift`, Godot's
    `godot_view_apple_embedded.mm`, SDL's main callbacks) or from a `CFRunLoop` before-waiting observer (winit). None uses
    `CAMetalDisplayLink` or `MTKView`.
  - *Who owns the loop.* `UIApplicationMain` never returns: winit's `run_app_never_return -> !`, sokol calls it from its
    own `main`. SDL3 runs the program's `main` on the main thread from inside `didFinishLaunching` and pumps
    `CFRunLoopRunInMode`; gomobile runs the program in a goroutine and keeps the main thread in `UIApplicationMain`.
  - *Glue.* Objective-C source compiled by Apple's clang (gomobile's `.m`, sokol "must be compiled as Objective-C", SDL,
    Godot, cargo-mobile2's `main.mm`), or runtime calls (winit through `objc2`, .NET through `objc_msgSend`). kama
    compiles through clang, so a `.m` is open to it.
  - *The Xcode project.* gomobile writes `project.pbxproj` from a template and runs `xcodebuild -allowProvisioningUpdates
    DEVELOPMENT_TEAM=…`; cargo-mobile2 generates one with XcodeGen and passes `-authenticationKeyID`, `-authenticationKeyPath`
    and `-authenticationKeyIssuerID` (an App Store Connect API key, which Tauri reads from `APPLE_API_*`); Godot fills a
    template, then `xcodebuild archive` and `-exportArchive`. Flutter, Kotlin and Bevy check a project in; .NET runs
    actool, ibtool and codesign itself with none.
  - *Signing.* The team id comes from the keychain's Apple Development certificate (gomobile, cargo-mobile2, Flutter) or a
    config key (Godot, Unity, Kotlin). Only cargo-mobile2 and Tauri sign with an API key, the route that keeps an Apple ID
    off the build machine.
  - *Running from the command line.* `xcrun simctl install` and `simctl launch --console` on the simulator;
    `xcrun devicectl device install app` and `device process launch --console` on a device (iOS 17 on). Kotlin's tests and
    rustc's run a bare executable with `xcrun simctl spawn` and read its exit status; whether that status comes back
    reliably is unproven (probe P2).
  - *Lifecycle.* SDL: events "must be handled in an event callback because the OS may not give you processing time".
    winit, SDL and Godot surface a memory warning. .NET MAUI's docs: apps built with the Xcode 27 SDKs must use the UIKit
    scene lifecycle, so the glue is a scene delegate from the start.
  - *Surface.* A `CAMetalLayer` as the view's `layerClass` (SDL, sokol, Godot, Flutter, Compose); winit hands out the
    `UIView` and its view controller.
  - *Minimum iOS.* gomobile and cargo-mobile2 13, Bevy 12, SDL 11, Flutter, Godot, Unity, .NET, Kotlin and Zig 15. The
    simulator's triple is `arm64-apple-ios-simulator` (Rust `aarch64-apple-ios-sim`). Apple: since 2026-04-28 an upload
    needs Xcode 26 and the iOS 26 SDK, and since 2026-09-09 an app must target iOS 13 or later. `DTXcode` and
    `DTSDKBuild` are not documented by Apple (probe P8). `GENERATE_INFOPLIST_FILE` with `INFOPLIST_KEY_*` and the
    `UILaunchScreen` dictionary (iOS 14 on) need no storyboard.
- **Xcode on this Mac without an Apple ID** (the maintainer's step, 2026-11-10). macOS updates through Software Update
  with none. Xcode comes as a `.xip` from developer.apple.com/download/all, downloaded through a browser sign-in or on
  another machine, then `xip -x`, `xcode-select -s`, `xcodebuild -runFirstLaunch` and `xcodebuild -downloadPlatform iOS`.
  No Apple ID goes into Xcode either (signing is in the next item); the iPad needs Developer Mode on and this Mac
  trusted.
- **Signing set up by hand (the maintainer's step, begun 2026-11-11; the maintainer is in the Developer Program).** An
  API key that can sign has to be an Admin's, by every report found (Apple documents no lower role), and a file
  any process on the Mac can read. So development signing is done by hand. The certificate's private key is made by
  Keychain Access's certificate request and never leaves the login keychain. The portal gets an Apple Development
  certificate, a wildcard App ID, the iPad's UDID and an iOS App Development profile joining them. The team is Cosmic
  Canopy LLC's, which signs more than kama, so each piece is made once for all of it:
  - The certificate is the maintainer's, not an app's: it signs every app the team makes. Each Mac that signs gets its
    own.
  - The App ID is `com.cosmiccanopy.*`, so one profile installs any of the team's development builds. An app that uses
    a capability a wildcard cannot carry (Game Center, In-App Purchase and push notifications among them) gets an
    explicit App ID and a profile of its own, and so does every app that ships.

  The Team ID (text) and the `.cer` and `.mobileprovision` files land in `~/kama-signing` (mode 700, since VS Code
  cannot read `~/Downloads`). The iPad is an iPad Pro 12.9-inch (5th generation) on iPadOS 26.4.1, paired with this Mac
  on 2026-11-11. This setup lets the Mac sign, and nothing more: it cannot change the account. Uploads to TestFlight
  come later, with a Distribution certificate made the same way and an upload key of the narrowest role Apple's table
  allows.

  **In place on 2026-11-12, and both halves expire on 2027-11-12.** `security find-identity -v -p codesigning` lists
  the Apple Development identity (team `6AVT82T734`), and a `codesign` with it carries the chain to Apple Root CA. The
  profile is `Cosmic Canopy Development`, UUID `ac848bd0-8897-4a89-9c3a-59f2ebb8d055`, with
  `application-identifier` `6AVT82T734.com.cosmiccanopy.*`, `get-task-allow` and the one iPad. A copy named by its
  UUID sits in `~/Library/Developer/Xcode/UserData/Provisioning Profiles/`, where `xcodebuild` looks.
  - **Trap: the identity was not valid at first.** It matched its key but did not count as valid, because the Mac
    lacked Apple's WWDR **G3** intermediate. Installing Xcode did not add it, and no account manages signing here. The
    fix was `AppleWWDRCAG3.cer` from apple.com/certificateauthority, checked with `security verify-cert`
    against the system's Apple Root CA, then imported into the login keychain.
  - **Renewal**, a year on: a new request, certificate and profile, made the same way.
- **The probes the brief waits on** (each a log under the session's scratch directory, summarized here when run): P1 std
  compiled for `arm64-apple-ios17.4` and its simulator; P2 the fixture corpus through `simctl spawn`; P3 a minimal UIKit
  app (static library, Objective-C glue, `CADisplayLink` calling a kama `tick`, a generated project, `xcodebuild`); P4 a
  fiber socket under UIKit's run loop; P5 a `CAMetalLayer` handed out; P6 the iPad (signing by hand, `devicectl`
  install and launch, the console, the exit status); P7 the pool on the iPad's P and E cores and the CPU its spin burns;
  P8 `archive` and `-exportArchive`, then the `DT*` keys read back. The decisions to rule on afterwards: the target
  spelling and Darwin family flag, what iOS refuses at compile time (`fork`, `execvp`), `std::app`'s iOS half, fibers
  under the run loop, Objective-C glue against runtime calls, the `app` block's iOS keys, the generated project, signing
  and export, `kama run`, the CI and device legs, what std hands `@kama/gpu` and `@kama/window`, and the pool on a phone.
- **Xcode installed, no Apple ID on the Mac (2026-11-11).** Xcode 27.2 needs macOS 26.6 or later; the Mac moved to 26.7.3,
  not 27, so it stays on the major CI's `macos-26` runner is on. The `.xip` came from developer.apple.com in a private
  browser window; then `pkgutil --check-signature` (signed Apple Software), `xip -x` (a minute), `/Applications/Xcode-27.2.app`,
  and, as root, `xcode-select -s`, `xcodebuild -license accept` and `-runFirstLaunch`. `xcodebuild -downloadPlatform iOS`
  fetched the 8.3 GB simulator runtime with no sign-in. `xcode-select` now makes Xcode's clang (Apple clang 21.0.0, build
  2100.4.1.1, against the Command Line Tools' 2100.1.1.101) and the macOS 27.2 SDK every local build's. `./dev test`
  under it passed 3,312 of 3,313, and the one, the debugger guard, failed on macOS's authorization dialog, which the
  guard now skips in a moment (CI, where it must run, fails instead).
- **P1, run 2026-11-11 (kama `0.9.917`, iOS 27.2 SDKs): std builds for iOS but for one header.** Today's driver reaches
  iOS with no change. A `select.TARGET` entry, or a `--cc` wrapper, pairs kama's triple, `aarch64-ios-none` or
  `aarch64-ios-simulator`, with `xcrun --sdk iphoneos|iphonesimulator clang` given `-target arm64-apple-ios17.4[-simulator]`
  and `-isysroot`. The Apple triple has to come later on the line, because the driver hands clang kama's own triple
  (`-target aarch64-ios-none`), which Apple's clang reads as bare metal: part of the target-spelling decision. Hello-world
  links with `LC_BUILD_VERSION` platform 2 (iOS) and 7 (simulator), minimum 17.4, SDK 27.2. Of the 1,243 single-file
  fixtures with an `.expect`, 1,225 compile and link for both SDKs unchanged. Seven are the browser transports, which
  fail the same way for the Mac. Eleven fail on one line: `kama_random.h` includes `<sys/random.h>`, which the iOS SDK
  does not ship. It declares no `getentropy` at all, since that is not public API on iOS, so the header's comment listing
  iOS among the `getentropy` systems is wrong. Since `0.9.923` std::fs includes the header too (a `TempDir`'s name), so
  the line stopped every std::fs program on iOS. Decided and fixed in `0.9.933` (decision 1, below).
- **P2, run 2026-11-11: the corpus passes on the simulator but for its process and user-database fixtures.**
  `xcrun simctl spawn <device> <exe>` returns the program's exit status (42 came back as 42) with its stdout and stderr
  apart, and passes the harness's environment as `SIMCTL_CHILD_<NAME>`, so the corpus runs as the native leg runs it.
  On an iPhone 17 simulator, 1,218 of the 1,225 fixtures that build pass. Of the seven that fail, `process_home` and
  `net_unix_peer` look up the user, and the simulator's user database has no entry for the host's (no home, no name).
  `fs_file_kind` runs `mkfifo`, which is not on the simulator's path, and `proc_env` starts a child with a cleared
  environment. `proc_group`, `proc_no_inherit` and `archive_tar_extract` are not yet diagnosed. All but the last start a
  process or read the user database, which an app on a device cannot do or sees differently, so they are expected to be
  the simulator leg's skips or the device's refusals rather than kama defects. That is to be confirmed when the leg is
  built: `run_tests.sh`'s Android leg (`ATARGET`, `device_run` over `adb`) is the shape an iOS simulator leg takes beside it.
- **Decision 1, ruled 2026-11-12 and shipped `0.9.933`: OS entropy on Apple comes from `CCRandomGenerateBytes`,
  one branch for macOS, iOS and the simulator.** Sources were read the same day. Rust's std uses it on every Apple
  target ("proven to be App Store-compatible"). `getrandom` and BoringSSL use it on iOS ("Unlike macOS, iOS and
  similar hide away getentropy()") and `getentropy` on macOS. Go 1.24, Swift, Zig and libc++ use `arc4random_buf`.
  Apple's own `arc4random_buf` draws from the same corecrypto generator but discards `ccrng_generate`'s status, so a
  failed draw would hand back an unfilled buffer. `CCRandomGenerateBytes` returns `kCCRNGFailure`, which keeps
  `kama_entropy`'s `-1` contract. One branch means every macOS build tests what iOS runs. It is also faster,
  measured interleaved on an M4: 59 ns against `getentropy`'s 505 for 8 bytes, 13 times at 4 KiB.
- **P1 and P2 rerun with decision 1 built (2026-11-12).** 1,238 of 1,245 fixtures build for each SDK; the seven that
  do not are the browser transports. On the simulator 1,231 of the 1,238 pass, with the same seven failing as before
  (the user database, `mkfifo`, the process fixtures). `random_shuffle_entropy`, `fs_tempdir` and `fs_random_access`
  pass there.
- **P3, run 2026-11-12: a UIKit app built by `xcodebuild` around a kama static library runs on the simulator.**
  `--select OUTPUT=STATIC` writes `lib<name>.a` and `<name>.kama.h`, the C interface of its `expose fn`s. Two shapes:
  - *kama's `main` stays the entry* (Android's principle, sokol's shape). kama's `main` calls an Objective-C
    `run` that calls `UIApplicationMain`. The archive holds `main`, and the linker pulls it from there; the glue
    has none. The glue's app delegate hands out a scene delegate (the Xcode 27 SDKs require the scene lifecycle),
    whose `CADisplayLink` calls the exposed tick on the main thread: 300 frames in 5.16 s from the scene's
    connection. kama's `println` reaches `simctl launch --console-pty`, and ending that session ends the app.
  - *The glue owns `main`, and the library has none.* It failed to link: the runtime's slots were defined
    only beside `main`, on macOS too. Fixed in `0.9.934` for STATIC and OBJECT (`docs/targets.md`, *Output kinds*).
  - *The project*: a hand-written `project.pbxproj` of about 60 lines (one target, one `.m`). It sets
    `GENERATE_INFOPLIST_FILE` and `INFOPLIST_KEY_UIApplicationSceneManifest_Generation` and
    `INFOPLIST_KEY_UILaunchScreen_Generation`, so it needs no plist or storyboard. UIKit links only with
    `CLANG_ENABLE_MODULES` (autolinking). The archive comes in through `LIBRARY_SEARCH_PATHS =
    $(PROJECT_DIR)/lib/$(PLATFORM_NAME)` and `-lapp`, one directory per SDK. `xcodebuild -target … -sdk
    iphonesimulator CODE_SIGNING_ALLOWED=NO` builds it, and Xcode writes `DTXcode` (2720), `DTXcodeBuild` (27B52)
    and `DTSDKName` itself.
- **P4, run 2026-11-12: sockets under UIKit work today on an isolate of their own; on the main thread they need a
  scheduler turn that does not block.**
  - *On another isolate.* Spawned before `UIApplicationMain`, in a `scope` whose brace is never reached, an
    isolate ran a loopback echo as two fibers (50 rounds of 1,000 bytes). The tick drained its channel with
    `tryRecv` and never blocked.
  - *The tick's state.* A module `static` refuses a resource, and the compiler names the way: an `Owned<State>`
    `release()`d into the glue's userdata slot, then a `ref State` parameter on the exposed callback (SPEC's foreign
    boundary). kama's header gives the glue an opaque `app_State*` for it.
  - *On the main thread.* A scheduler turn waits in `kevent` when nothing is ready (`kama__sched_turn` →
    `kama__sched_wait(s, -1)`). Under a loop the OS owns, that wait has to become a pump that does not block: a
    zero-timeout turn per tick, or the poller's descriptor as a run-loop source. The browser asks the same of KR-3
    step 10, so the brief decides it for both.
- **P5, run 2026-11-12: the surface.** A view whose `layerClass` is `CAMetalLayer` hands kama the layer and its size
  in pixels (1206 × 2622 on an iPhone 17), which is what a WebGPU binding's `WGPUSurfaceSourceMetalLayer` takes. Each
  frame kama answers with a colour, and the glue clears a drawable to it and presents; the screenshot shows kama's
  colour. A raw-pointer field makes each declaration that touches it `unsafe`, as Android's `window()` is.
- **P6, run 2026-11-12 on the iPad (iPad Pro 12.9-inch, 5th generation, iPadOS 26.4.1).** The P5 app built with
  `xcodebuild -sdk iphoneos DEVELOPMENT_TEAM=6AVT82T734 CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY="Apple
  Development" PROVISIONING_PROFILE_SPECIFIER="Cosmic Canopy Development"` was signed with no dialog. `codesign`
  shows the chain to Apple Root CA. `xcrun devicectl device install app` installed it, and `devicectl device
  process launch --console` ran it with kama's stdout. The device has to be unlocked: a locked one refuses the
  launch ("Locked"). kama was handed the layer at 2048 × 2732, and `CADisplayLink` drove it at **120 Hz** (1,200
  frames in about 10 s), ProMotion with no opt-in.
  - *The exit status does not come back.* A `main` that returned 42, and one that called libc's `exit(42)`, both
    came back as "terminated with the exit code 0". A signal does come back (`devicectl` reports one by number). So
    a device leg cannot judge a fixture by its status, as `simctl spawn` and `adb` let the other legs do: the
    program reports its result on the console. That goes to the decision on the CI and device legs.
- **P7, run 2026-11-13: the job pool on the iPad's four performance and four efficiency cores.**
  - *Conditions.* The iPad (M1, 4P+4E, iPadOS 26.4.1) with a `CADisplayLink` at 120 Hz on the main thread, whose
    QoS is `user-interactive`. Each tick runs 12 `parallel_for` phases back to back over 1,024 `uint32`s, with
    `bench/jobs/jobs.kama`'s work at two sizes. The short phase is 70 rounds, `s6-pools`' 59 µs phase on the M4's P
    core. The long phase is 750 rounds, 1 ms there. The arms are `chunks: 1` (serial), 4, 8 and 16. Each arm runs a
    block of 240 ticks, the order rotates every round, and a launch runs 7 rounds. Launches alternate four builds,
    three launches each, so every row is the median of 21 blocks. The four builds are the pool at 8 threads
    (`cpuCount()`) and at 4 (the P cores), each with its workers at the QoS kama gives them today and at the
    caller's (a patch to `kama_pool.h` in a scratch install, not committed).
  - *What was read.* CPU comes from `getrusage`; time on the P cores from `task_info(TASK_POWER_INFO_V2)`'s
    `task_ptime`; energy from its `task_energy`, the kernel's estimate for the process's CPUs, not a meter. The
    checksum agreed in all 672 blocks, and the thermal state stayed nominal throughout. The same app ran on the M4
    (4P+6E) on a 120 Hz sleep, for a row of the same shape.
  - *The results.* Per tick (all 12 phases), p50, with energy per block of 240 ticks. The pool's column is 16 chunks.

    | phase, machine | serial | pool today | pool, workers at the caller's QoS | pool, 4 threads |
    |---|---|---|---|---|
    | short, iPad | 2.91 ms, 0.12 J | 2.21 ms, 0.05 J | **1.04 ms**, 0.09 J | 2.20 ms (either QoS), 0.05 J |
    | long, iPad | 19.3 ms, 5.70 J | **4.12 ms**, 3.85 J | 4.30 ms, 3.98 J | 5.17 ms, 5.15 J |
    | short, M4 (10 threads) | 2.22–2.58 ms, 0.07 J | 0.88 ms, 0.08 J | 0.89 ms, 0.07 J | 1.15 ms, 0.05 J |
    | long, M4 (10 threads) | 12.05 ms, 7.9 J | 3.00 ms, 2.1 J | 3.01 ms, 2.1 J | 4.13–4.34 ms, 4.4–4.6 J |

  - *Five things it says.*
  1. **On the iPad the pool runs a light frame at half the speed it could, because its workers run at `default`
     QoS.** kama starts them with none, so Darwin gives them `default`, below the main thread's `user-interactive`.
     On the short phase that is 2.21 ms a tick against 2.91 serial. Started at the caller's QoS it is 1.04 ms, 2.8
     times serial, and it burns less CPU beyond the caller's core (0.18 cores against 0.66). Why the gain shows with 8
     threads and not with 4 (2.20 ms at either QoS) was not measured. On the M4 the QoS changes nothing either way.
     This goes to decision 13.
  2. **A light frame runs on the E cores, serial or not.** P-core time is 17% of the serial frame's CPU and 0–6% of
     the pool's, and the M4's 59 µs phase takes 242 µs here. The scheduler keeps a frame that leaves most of its
     tick idle on the efficiency cluster (inferred). So a phase's cost on a phone cannot be compared with a
     desktop's without saying which cores ran it.
  3. **A heavy frame needs the pool to hold 120 Hz, and gets the P cores whatever its QoS.** Serially a tick takes
     19.3 ms, so the display updates on every third refresh. The pool holds 120 Hz: 4.12 ms at 8 threads, 5.17 at 4,
     with no tick missed (one a block at 4 chunks). Its work is 61–100% on the P cores at either QoS.
  4. **The pool spends less energy than serial for the same work, in every arm, by the kernel's estimate.** The long
     phase takes 3.85 J a block at 8 threads against 5.70 serial, 32% less. With 4 threads, which keeps the work on
     the P cores, it takes 5.15 J. The serial frame runs one P core at a high clock, and the pool spreads the same work
     onto E cores, which do it for less (inferred from the P-core share). On the M4 the long phase goes from 7.9 J to
     2.1 J. The 50 µs spin is inside these numbers, and the frame it replaces costs the battery more.
  5. **`cpuCount()` beats the P-core count.** At the long phase all 8 threads are faster than 4 (4.12 against 5.17
     ms) and spend less energy (3.85 against 5.15 J); at the short phase they tie. Nothing here argues for sizing a
     phone's pool to its P cores.

  For decision 13: the 50 µs spin and `cpuCount()` hold on a phone. The one change P7 argues for is the workers' QoS
  on Apple: a worker should run at the QoS of the work it is running. How to do that is the decision: at the QoS of
  the thread that starts the pool, at the caller's for each hand-out, or `user-interactive`. It is weighed with
  KR-320's priorities.
- **P8, run 2026-11-12: `archive` and `-exportArchive`.** `xcodebuild archive -scheme P3` (the scheme is derived
  from the target; the project has no scheme file), then `-exportArchive` with `method` `debugging`, manual signing
  and the profile named per bundle id. That gives a 25,775-byte development `.ipa`. Its `Info.plist` carries what
  Xcode wrote: `DTXcode` 2720, `DTXcodeBuild` 27B52, `DTSDKName` iphoneos27.2, `DTSDKBuild` and `DTPlatformBuild`
  24B8118, `DTPlatformVersion` 27.2, `DTCompiler`, `BuildMachineOSBuild` 25G342. kama writes none of them, which is
  the shape ruled on 2026-11-05.
- **Decision 2, ruled 2026-11-13: iOS is spelled with its minimum in the triple, and `DARWIN` names the Apple family.**
  - *The triple.* A device is `aarch64-ios17.0-none` and the simulator `aarch64-ios17.0-simulator` (or `x86_64-…`).
    The version sits on the OS, as clang spells it, and an iOS triple without one is refused with a message naming
    the versioned spelling. That is Android's rule (`docs/targets.md`, *Built-in targets*). Without a version, Apple's clang writes a minimum of iOS
    7.0 into the legacy `LC_VERSION_MIN_IPHONEOS` without a word (14.0 for the simulator), a floor nobody chose. The
    flags are `ARCH_AARCH64`, `OS_IOS`, `ABI_NONE` or `ABI_SIMULATOR`, `HOSTED`, `SIMD128` and `DARWIN`, with none per
    version. kama hands clang `arm64-apple-ios<v>[-simulator]` with `-isysroot`, and the generated project's
    `IPHONEOS_DEPLOYMENT_TARGET` comes from the triple, so the minimum is written once. Clang and Swift carry it in
    the triple, Rust in `IPHONEOS_DEPLOYMENT_TARGET`, Go in cgo's `-mios-version-min`.
  - *The family.* `DARWIN` is derived, as `HOSTED` and `SIMD128` are, for every Apple OS kama knows (macOS and iOS
    today). It names the system the code depends on (libSystem, kqueue, Mach), as LLVM's `isOSDarwin()`, Zig's
    `isDarwin()` and Go's `darwin` tag do (`GOOS=ios` satisfies `darwin`). `APPLE`, after C's `__APPLE__` and Rust's
    `target_vendor`, was refused: kama's triples carry no vendor for it to derive from. An `OS_DARWIN` beside
    `OS_MACOS` would break the rule that an `OS_` flag is the triple's os. `||` in a gate was weighed against a
    family flag and ruled a non-goal ([SPEC](SPEC.md#conditional-compilation--compileforflag-), *Logic*).
  - *The toolchain and the catalog.* kama finds Apple's clang and the SDK itself (`xcrun --sdk
    iphoneos|iphonesimulator --find clang`, `--show-sdk-path`), as it finds the NDK; with no Xcode, the refusal
    names `xcode-select`. The device and simulator triples join `catalogTargets()`, as `android29` did, so `OS_IOS`,
    `ABI_SIMULATOR` and `DARWIN` gates are known and covered on every build. There is no `IOS` name: a name carries
    no version, which is why Android has none.
  - *std's splits move in the same commit.* Adding iOS to the catalog changes what a negated gate admits, and two of
    std's would put iOS on the wrong side. `configDirectory` and `cacheDirectory` (`!OS_WINDOWS, !OS_MACOS`) would
    hand it the XDG paths, and `ListenOptions` (`!OS_LINUX, !OS_MACOS`) would drop macOS's hand-off. Both move to
    `DARWIN` and `!DARWIN` in the commit that adds the target, so no build gives iOS the wrong arm. On iOS,
    `Library/Application Support` and `Library/Caches` are the app container's own, which decision 14 confirms on the
    device. The others put iOS where it belongs: `sharePort` (`!OS_LINUX, !OS_WINDOWS`), `UdpPortShare` and
    `UnixAddr` (`!OS_LINUX`) give it BSD's answer, and the 51 `!OS_WINDOWS` gates give it POSIX's, less what decision
    3 refuses.
  - *The cover.* `kama check` activates a `DARWIN` gate once, as macOS (the cover tries `MACOS` before a catalog
    triple), so a break that only iOS sees inside one waits for an iOS build or the simulator leg (decision 11). A
    `!OS_WINDOWS` gate is covered the same way today.
  - *Also in the build.* `@compileFor(A || B)` is a bare parse error today ("unexpected OROR"). It becomes a refusal
    that says a gate takes no `||` and names `DARWIN`, `!` and a manifest flag instead, with an xfail and SPEC's
    statement of the non-goal. SPEC (*`kama check` covers every gate*) and the driver's comment at the cover say the
    cover is computable *because* a gate has no `||`. That overstates it: with `||` the cover would try one
    configuration per alternative. Both are reworded to say a gate is one conjunction by ruling, and the cover
    follows from that.
  - *GOALS.* #4: one spelling with no unversioned alias, and one flag where the alternative was two copies of each
    declaration. #5: the minimum is written where the target is named. Greppable: `@compileFor(DARWIN)` is one
    search. It follows Android's versioned triple, `HOSTED`'s derived flag and `android29`'s catalog entry.
  - *Size M:* `parseTriple`, the derived flags, the catalog, xcrun discovery, std's two splits, the `||` refusal,
    xfails for an unversioned triple and for `||`, and `targets.md` and SPEC.
  - **Built `0.9.969`.** `TargetSpec` carries `osVersion`, so a triple rebuilt from its parts keeps its minimum, and
    `ccTriple()` hands Apple's clang `arm64-apple-ios17.0[-simulator]` (kama's own triple stays Zig's, which every
    other target passes through). An unversioned triple is refused naming the versioned spelling, a version that is
    not one (`ios17.x`) likewise, an abi other than `none` or `simulator`, and an x86_64 device. `xcrun --sdk iphoneos`
    or `iphonesimulator` finds clang and the SDK when the target names no `cc`; with no Xcode the refusal names
    `xcode-select`. The catalog holds the device and both simulators at 17.0. The `||` refusal is a parse error's
    message, not a grammar change: the lexer notes the line of the last `@compileFor`, and an unexpected `||` or `&&`
    there gets the sentence, in a declaration's gate and a file's. Checked on the Mac: `app_loop` built with no `--cc`
    for `aarch64-ios17.0-simulator` (`LC_BUILD_VERSION` platform 7, minos 17.0) ran under `simctl spawn booted` and
    exited 55; the device build is platform 2, minos 17.0. xfails `ios_unversioned_triple`, `compilefor_oror` and
    `ios_child_process` (decision 3's). The Linux leg found two defects on the way: a manifest target's triple lost its
    version when resolved (two field-by-field copies), and a missing toolchain was refused before the program was
    analyzed, so a machine without Xcode, an NDK or a cross libc never reported the program's own errors. A build now
    reports those first and refuses for the toolchain only once the program is sound. Decision 3d's skips wait for the simulator leg itself, which is decision 11's:
    no such leg exists yet.
- **P9, run 2026-11-13 on the iPad (kama `0.9.943`, iPadOS 26.4.1): a sandboxed app can do everything `std::process`
  offers except start a process.** The P6 app, signed again as `com.cosmiccanopy.kama.p9`, made each call from kama and
  from C and printed what came back through `devicectl --console`:

  | call | the device answers |
  |---|---|
  | `fork()` | `-1`, `EPERM` |
  | `posix_spawn` of `/bin/sh`, or of the app's own executable | `EPERM` |
  | `Command.run()`, of `/bin/sh` or of `sh` through `PATH` | `Err`, `PermissionDenied`: "Operation not permitted" |
  | `system()` | not compiled: the SDK marks it unavailable on iOS (`_stdlib.h:206`; "'system' is unavailable: not available on iOS"). `fork` and `execvp` are marked for watchOS and tvOS only, so they compile |
  | `currentUser()`, its `name()`, `currentGroup().name()` | uid 501, `mobile`, `mobile` |
  | `currentUser().homeDirectory()` | `/var/mobile`, the account's record, where the app may not create a file (`EPERM`) |
  | `UserId.of(raw: 4000000000).homeDirectory()` | `NotFound` |
  | `homeDirectory()` (`$HOME`) | the app's container, `/private/var/mobile/Containers/Data/Application/<id>`, which is `NSHomeDirectory()` |
  | `temporaryDirectory()` (`$TMPDIR`) | the container's `tmp/`, as `NSTemporaryDirectory()` |
  | `configDirectory()`, `cacheDirectory()` | the container's `.config` and `.cache`, today's XDG arm. `NSSearchPathForDirectoriesInDomains` answers `Library/Application Support` and `Library/Caches` in the same container, where decision 2 moves them |
  | `processExists`, `processGroupExists`, `bootTime`, `kill(self, 0)`, `killpg(own group, 0)` | answered. `processExists(1)` is `true`, read from `kill`'s `EPERM` |
  | `openFileLimit()`, `raiseOpenFileLimit()` | 256 of 10,240, raised to 10,240 |
  | `setsid()`, `setpgid(0, 0)` | `EPERM`: the app already leads its session and its group (pid = pgrp = sid) |
  | a `UnixListener` in `tmp/`, `connect`, `peerCredentials()` | answered: its own pid and uid, name `mobile` |
  | `mkfifo` in `tmp/` | made, and `S_ISFIFO` |
  | `lstat("L")` beside a link `l`, then `mkdir("L")` | `ENOENT`, then made: the device's APFS is case-sensitive |

  That answers the standard directories' open question above: `$HOME` is the sandbox's home.
- **P10, run 2026-11-13: the simulator's seven failures are the simulator's, not kama's.** On `0.9.943`, 1,231 of
  1,238 pass, failing the same seven as P2. Each, with what the device does instead:
  - `proc_group` and `proc_no_inherit`, and `Command.shell` in general: `sh` is not on the simulator's `PATH`, which lists
    only the runtime root's `bin` directories. `execvp("sh")` answers `ENOENT` and the child exits 127, while `/bin/sh`
    by its full path runs (the Mac's). `proc_group` also wants `sleep`, which the runtime does not ship.
  - `fs_file_kind`: it runs `mkfifo`, which is not on that `PATH` either.
  - `proc_env`: a simulator executable started with a cleared environment aborts in dyld ("DYLD_ROOT_PATH not set for
    simulator program", `SIGABRT`).
  - `process_home` and `net_unix_peer`: the simulator's user database has no entry for the Mac's uid. The device has
    `mobile`.
  - `archive_tar_extract`, its case 9 (a link `l`, then an entry `L/through.txt`): the simulator looks names up
    case-sensitively over the Mac's case-insensitive volume, so `lstat("L")` answers `ENOENT` and `mkdir("L")` answers
    `EEXIST`. The extraction fails with `AlreadyExists` where macOS, on the same disk, answers `UnderALink`. The device's
    case-sensitive file system makes a separate directory (P9), which the fixture accepts.

  On a device the first four would start a process, which P9 refuses. The last three make calls P9 answers.
- **P11, run 2026-11-13: on wasm, a program that starts a process does not link.** `Command.run()` built with `--target
  wasm` stops at `wasm-ld: undefined symbol: kama__sigpipe_owned`, after `kama check` passed. `kama_proc_spawn` reads the
  flag, and the emitter defines it on no wasm, bare-metal or Windows build (`kama.cemit.cpp`, the SIGPIPE block). It has
  been so since `0.9.471`, and the wasm leg skips every fixture importing `std::process`, so nothing saw it. Filed as
  a defect, which decision 3's wasm half fixed in `0.9.944`.
- **Decision 3, ruled as recommended 2026-11-13 (the maintainer took 3a to 3d): starting a process is a capability a target
  has, `CHILD_PROCESSES`, and a build without it refuses `std::process`'s child half by name.**

  *What others do.*

  | | starting a process on iOS | when it fails | the user database |
  |---|---|---|---|
  | Apple's SDK | `NSTask` (`Process`) is absent from the iOS Foundation headers; C's `system()` is marked unavailable; `fork` and `exec*` compile | compile time | `getpwuid_r` declared |
  | Swift | swift-subprocess declares `platforms: [.macOS(.v13), .iOS("99.0")]` (`Package.swift:34` at `dbe21bd7d`), so no iOS app can depend on it | compile time | Foundation's `NSUserName` |
  | Zig | 0.13 to 0.15: `@compileError("the target operating system cannot spawn processes")` (`std/process/Child.zig:235` in 0.13) for wasi, watchOS, tvOS and visionOS, with iOS allowed. `9ab7eec23` (2025-11-13) added iOS once Mac Catalyst became an OS of its own. 0.16 moved spawning behind its `Io` interface, where the same constant answers `error.OperationUnsupported` (`std/Io/Threaded.zig:14844`): a call through a vtable cannot be refused at compile time | compile time, then run time since 0.16 | `getUserInfo` kept on iOS |
  | Rust | `Command` compiles and spawns on iOS. tvOS and watchOS answer `ErrorKind::Unsupported` without trying, because their headers mark `fork` and `exec` prohibited (`library/std/src/sys/process/unix/unix.rs:166-182` at `6ca2b3460`) | run time (the sandbox's `EPERM`) | `getpwuid_r` |
  | Go | `os/exec` compiles for `GOOS=ios`. Its tests probe first, since "on real iOS devices it might return a permission error" (`src/internal/testenv/exec.go:52` at `46bfb2939`) | run time | `os/user` |
  | .NET | `Process.Start` carries `[UnsupportedOSPlatform("ios")]` (`Process.cs:1265` at `c3bb0a49b`), which its platform analyzer reports at build time. `Process.iOS.cs` throws `PlatformNotSupportedException` | a build-time diagnostic, then a run-time exception | |
  | kama `0.9.943` | `std::process` is `HOSTED`, so it compiles. The device's sandbox answers `PermissionDenied` (P9), and the simulator runs `/bin/sh` (P10) | run time on the device; works on the simulator | works (P9) |

  *The kama example.* A program built for `aarch64-ios17.0-none` (decision 2's triple):

  ```kama fragment
  import { std::process::Command };
  fn void reveal() { Command c = Command.make(program: "/usr/bin/open"); }
  ```

  ```
  error: `Command` starts a child process, and an iOS app cannot: its sandbox refuses `fork` and `posix_spawn`.
         `std::process` declares it in a file gated `file @compileFor(CHILD_PROCESSES);`
  ```

  For `--target wasm` it says a wasm build cannot. A library that starts a process where it can says so once: the code
  that does goes in a file gated `file @compileFor(CHILD_PROCESSES);`, where its `import` of `Command` lives, beside a
  twin gated `!CHILD_PROCESSES`, as std's platform splits are written. *Corrected while building (`0.9.944`):* this said a
  declaration and its twin, and an `import` takes no gate, so an unconditional import of `Command` is refused on wasm
  whatever gates the code that uses it.
  - **3a. The flag.** `CHILD_PROCESSES` is derived, as `HOSTED`, `SIMD128` and `DARWIN` are, for every hosted target
    whose programs may start a process: Linux, macOS, Windows and Android. iOS (device and simulator alike) and wasm do not
    derive it. `process.kama` (`Command`, `Process`, `ProcessGroup`, `Output`, `OutputParts`, `Stdio`, `ExitStatus`) moves
    from `file @compileFor(HOSTED)` to `file @compileFor(CHILD_PROCESSES)`. An import of one of its names is refused with
    the target's reason, as the bare-metal refusal (`0.9.880`) names `HOSTED`. *Why a positive flag rather than `!OS_IOS,
    !OS_EMSCRIPTEN`:* a negated gate admits every target added later (decision 2 met exactly that when iOS joined the
    catalog), and every library would repeat the list. A flag is set once, in the compiler, for each new target (tvOS,
    visionOS, watchOS, a wasi), and `@compileFor(CHILD_PROCESSES)` is one search. *Sacrifice:* a fourth derived flag, and
    a cross-platform library that starts a process must gate that path before it builds for iOS. The simulator, which can
    run `/bin/sh` by its full path, is refused with the device, so no test passes on the simulator and then fails on the
    iPad. *Options, with theirs:* (B) compile, and answer a new `IoErrorKind::Unsupported` at run time without forking
    (Zig 0.16, Rust on tvOS). The error surfaces on a device, after shipping, and the simulator still disagrees unless
    made to fail on purpose; every match over `IoErrorKind` gains a case. (C) Today's: the sandbox's `PermissionDenied`
    at run time, while the simulator runs the program.
  - **3b. Nothing else is refused.** P9 answers every other `std::process` call on the device, so `identity.kama` stays
    `HOSTED`. Each answer is iOS's own and lives in the value (`mobile`; `/var/mobile` for the account's home; the
    container for `homeDirectory()`), which is the ruling that a platform's deltas live in what its types return
    (2026-09-30). `targets.md` says that on iOS `UserId.homeDirectory()` is the account's record, outside the sandbox,
    and `homeDirectory()` is the container. *Sacrifice:* a program can be handed `/var/mobile` and fail to write there.
    Refusing the call would remove a true answer, one that Zig's `getUserInfo` and Rust's `getpwuid_r` also give.
  - **3c. FIFOs, Unix sockets and peer credentials build and run (P9).** Nothing in `std::fs` or `std::net` is gated for
    iOS.
  - **3d. The simulator leg (built with decision 11) counts a build refused for want of `CHILD_PROCESSES` as a skip, with
    the reason.** The wasm leg's skip, matched today on the import text, becomes the same rule, read from the refusal: a
    fixture that imports only `homeDirectory` from `std::process` runs there. Of P10's seven, four import `Command` and are
    refused. The leg skips the other three by name, with P10's reason: `process_home` and `net_unix_peer` (the simulator's
    user database) and `archive_tar_extract` (its case view). The device leg runs them.
  - **P11's defect is closed by 3a.** A wasm program that imports `Command` is refused by name, so `kama check` and the
    build agree, and `kama_proc_spawn` is never compiled for wasm. **Built `0.9.944`**, before decision 2, since it needs
    no iOS target: the flag, the refusal (an iOS triple gets the sentence above today), `process.kama`'s gate, and the wasm
    leg's skip read from the refusal, which now runs `process_home`, `process_identity` and three `fs_*` fixtures there
    (`tests/xfail/wasm_child_process`). A qualified `friend` grant naming a declaration in a gated-out file became
    inert, as an unqualified one already was: `std::fs::File` grants `std::process::Process`, and only `kama check
    lib/kama.json`, which loads every file, met it. Under emscripten the uid is 0 with no user record, so `UserId.homeDirectory()` is
    `NotFound` there; `process_home` says so. Left for decision 2's build: the iOS xfail and the simulator leg's skips.
  - *GOALS.* #5, explicit: the target's limit is stated, at compile time, in the program that would meet it, not found
    on a device. #4, one way: one flag, where the alternative is a list of OSes in every library. Greppable:
    `CHILD_PROCESSES`. A refusal at compile time rather than an error at run time. *Practice:* std on bare metal
    (`0.9.880`: what needs an OS is refused by name, with its gate), an `Atomic` a target cannot make atomic, refused
    since `0.9.883`, and the derived `SIMD128`. *Production:* Apple's own SDK refuses process creation on iOS at compile time.
  - *Size S–M:* the flag in `derivedTargetFlags` and the cover, the refusal's wording (today's `requiresHosted` words
    only `HOSTED`), `process.kama`'s gate, the wasm leg's skip read from the refusal, an xfail for wasm now and one for
    iOS with decision 2, SPEC's list of derived flags, and `targets.md`.
- **Decision 4, ruled 2026-11-13: 4a and 4c to 4f as recommended (the maintainer: "yes"); 4b waits on 4g, briefed
  below, since the maintainer asked whether it serves any app, not only a game: `std::app` runs an iOS app as it runs a web page. `run` hands the main thread to UIKit and does not return, a display link ticks the app, and the scene's states
  map onto `Lifecycle` the way Apple tells a game to read them.**

  *Today.* An iOS build takes `kama_app.h`'s native arm: `run` spins `while (tick)` on the main thread before UIKit
  exists, so there is no window, no event and no lifecycle. P3 found the shape that works (kama's `main` stays the
  entry, and glue calls `UIApplicationMain`), P4 that a tick must not block the main thread, P5 the layer, and P6
  120 Hz on the iPad.

  *What others do* (sources fetched 2026-11-13; Apple's from developer.apple.com).

  | | `run` | the frame | inactive, active again | background, foreground | scene disconnected | memory warning | the app asks to end |
  |---|---|---|---|---|---|---|---|
  | Apple | `UIApplicationMain`: "Despite the declared return type, this function never returns" | `CADisplayLink` | `sceneWillResignActive`: "Games should use this method to pause the game" | `sceneDidEnterBackground`; in the background, "Don't commit any new Metal work" | "UIKit may also disconnect a scene in order to reclaim memory", and "does not automatically disconnect a scene when the user switches to another app" | | QA1561: "There is no API provided for gracefully terminating an iOS application … Do not call the exit function" |
  | winit `f0abec90a` | `run_app` calls `UIApplication::main`, typed `-> !` (`winit-uikit/src/event_loop.rs:313`) | the app's redraw requests | `suspended`, `resumed` (`:168-185`) | `occluded` (`:186-215`) | not handled | `memory_warning` (`:232`) | `exit` ignored with a warning citing QA1561 (`:84-89`) |
  | sokol_app `93aa187b5` | `sokol_main`, then `UIApplicationMain` (`sokol_app.h:6922-6935`) | `CADisplayLink` at the screen's `maximumFramesPerSecond`, in `NSRunLoopCommonModes` (`:6739`, `:6767-6775`) | `SUSPENDED`, `RESUMED`, pausing the link (`:7093-7116`) | not reported | not handled | not reported | a quit request is never read on iOS (`_sapp_ios_frame`, `:7008`) |
  | SDL3 `fff6448f5` | `SDL_RunApp` calls `UIApplicationMain` (`src/video/uikit/SDL_uikitappdelegate.m:43-63`) | main callbacks: `CADisplayLink` calls `SDL_AppIterate`, from ⅔ of the maximum rate to it (`src/main/ios/SDL_sysmain_callbacks.m:68`) | `WILL_ENTER_BACKGROUND`, `DID_ENTER_FOREGROUND` (`SDL_uikitappdelegate.m:495-508`) | `DID_ENTER_BACKGROUND`, `WILL_ENTER_FOREGROUND` (`:511-524`) | not handled | `LOW_MEMORY` (`SDL_uikitevents.m:62`) | `exit()` once `SDL_AppQuit` returns (`SDL_sysmain_callbacks.m:76-82`) |
  | kama, Android | returns when `tick` says false or the activity ends | the looper | `onPause`, `onResume`: `Suspended`, `Resumed`; focus alone: `FocusLost`, `FocusGained` | | the window's end: `SurfaceLost` | `LowMemory` | `tick` false ends the loop; `quit` is `exit` |
  | kama, web | does not return | `requestAnimationFrame` | a hidden tab: `Suspended`, `Resumed` | | | | `tick` false cancels the loop and the page stays |

  *The kama example.* The program is the same for every host:

  ```kama fragment
  import { std::app::App, std::app::Lifecycle, std::app::run };
  type resource Game implements App { … public fn bool tick() { … } public fn void lifecycle(Lifecycle event) { … } }
  fn uint8 main() { run(app: new Game.make(), pace: Pace::EveryRefresh); return 0; }
  ```

  On iOS `main` reaches `run`, which hands the main thread to `UIApplicationMain`, and the `return 0` is never reached,
  as on the web. From launch the app hears `Resumed`, then `SurfaceReady` (the layer exists), then a tick per display
  refresh, 120 a second on the iPad (P6). Control Center pulled down: `Suspended`, and no tick. Pushed back up:
  `Resumed`. The Home gesture: nothing more, since it is already `Suspended`, until the app is opened again.
  - **4a. `run` hands the main thread to UIKit and does not return.** kama's `main` stays the entry (P3's first shape,
    Android's principle). `run` calls `UIApplicationMain` with kama's scene delegate, as all three peers do. The loop
    keeps the app, as on the web, and `run`'s doc says it does not return on the web or on iOS. A program that never
    calls `run` is a plain process, which is what the simulator leg's fixtures are, as an Android executable under `adb`
    is. *Sacrifice:* code after `run` in `main` never runs on iOS. There is no other way to have one: winit's source
    records that `UIApplicationMain` is "the only way to start the event loop on iOS/UIKit".
  - **4b. A `CADisplayLink` on the main thread ticks the app**, at the display's maximum (every bound of
    `preferredFrameRateRange` at the screen's `maximumFramesPerSecond`, as sokol sets it), in the run loop's common
    modes, as sokol adds it, so UIKit's tracking mode does not stop it. On the iPad that is 120 Hz with no opt-in (P6).
    An iPhone's ProMotion needs `CADisableMinimumFrameDurationOnPhone` in its Info.plist (SDL's comment at
    `SDL_sysmain_callbacks.m:62`), which goes to decision 7's keys. That is a game's answer: an app with nothing to draw
    must not redraw 120 times a second. **4b follows 4g, ruled 2026-11-13:** `Pace::EveryRefresh` is this link at
    the maximum, `Pace::AtMost` its `preferredFrameRateRange`, and `Pace::OnDemand` a paused link. The tick runs on the
    thread that called `run`, which is `@callerThread`'s promise.
  - **4c. The scene's states map onto `Lifecycle` as Apple's guidance reads them.**

    | UIKit | `Lifecycle` | why |
    |---|---|---|
    | the first `sceneDidBecomeActive` | `Resumed`, then `SurfaceReady`, then the link starts | every host says both before the first tick; the view and its layer exist from `scene:willConnectToSession:` |
    | `sceneWillResignActive` | `Suspended`, and the link pauses | "Games should use this method to pause the game" (Apple). sokol and winit map it the same, and it comes before every move to the background |
    | `sceneDidBecomeActive` after that | `Resumed`, and the link resumes | |
    | `sceneDidEnterBackground`, `sceneWillEnterForeground` | nothing | the app is already `Suspended`, so "Don't commit any new Metal work" holds from then on |
    | `sceneDidDisconnect` | `SurfaceLost`, then the layer goes | UIKit may disconnect a scene to reclaim memory. A reconnect brings `SurfaceReady` with a new layer after the next `Resumed`, Android's shape. None of the three peers handles it, so their view outlives its scene |
    | `UIApplicationDidReceiveMemoryWarningNotification` | `LowMemory` | as winit and SDL |

    `FocusGained` and `FocusLost` stay Android's: on iOS, losing the foreground and losing focus are one event,
    `sceneWillResignActive`. `tickWhileSuspended` does nothing on iOS, as on the web: an inactive app is told to do
    minimal work, and a background one may commit no Metal work. *Sacrifice:* an app under Control Center is visible
    and frozen, which is what Apple asks of a game. *The other answer, with its sacrifice:* SDL's split (inactive as
    `FocusLost`, background as `Suspended`) keeps ticking under an alert or Control Center, against Apple's text.
  - **4d. When `tick` says false, the display link stops; the app stays on screen and nothing is dropped, as on the
    web.** iOS has no graceful exit (QA1561), so the loop cannot end the process. winit ignores the request, and sokol
    never reads it. The app hears nothing more. `quit(code)` stays `exit(code)` on iOS, since the simulator and device
    legs need a program to end (P6), and Apple's QA recommends `abort` or `assert` for the same purpose. SPEC says
    plainly that a shipped app which calls it appears to the user to have crashed. *Sacrifice:* an app that ends its
    loop shows its last frame until the user leaves. Refusing `quit` on iOS would cost the test legs their one way to
    end a program.
  - **4e. `std::app::ios`, gated `file @compileFor(OS_IOS);`, hands out the layer.** `layer()` returns the
    `CAMetalLayer` as an `UnsafePtr`, valid from `SurfaceReady` to `SurfaceLost`. It is `unsafe`, as Android's
    `window()` is (P5). What `@kama/gpu` and `@kama/window` need beyond it (the size in pixels, the scale, touches,
    the keyboard, the view itself) is decision 12's, scheduled there.
  - **4f. One scene.** The generated project sets `UIApplicationSupportsMultipleScenes` to NO (decision 8), so an iPad
    shows one window of the app, and `std::app` runs one `App` on every host. On a desktop, several windows are
    `@kama/window`'s, so on an iPad they are too, scheduled with decision 12.
  - **4g: briefed below as its own decision,** since it changes the loop on every host.
  - *Depends on:* decision 2's build (`OS_IOS` in the catalog); decision 5 (a fiber's park under the run loop: P4
    found that a scheduler turn on the main thread must not wait in `kevent`); and decision 6 (whether the delegate is
    Objective-C the driver compiles, or runtime calls from C).
  - *GOALS.* #4, one way: the same `App`, `run` and `Lifecycle` on every host, and iOS adds no event and no second
    entry. #5, explicit: what iOS does not do (`run` returning, a graceful exit) is written down, and matches the web,
    the host kama already has with the same limit. #1, library in kama: the mapping is std's, over a small seam.
    *Practice:* Android's (kama's `main` stays the entry; a lifecycle event the moment the host reports it) and the
    web's (`run` does not return, and the loop keeps the app). *Production:* sokol's and winit's mapping, Apple's
    guidance in its own words, and a scene disconnect, which none of the three handles.
  - *Size M:* the iOS arm of `kama_app.h` with its scene delegate and display link, `std::app::ios`, SPEC and
    `targets.md`, and fixtures on the simulator leg: the launch order, and a `Suspended` and `Resumed` pair when
    `simctl` opens another app and then ours again.
  - **Built `0.9.1036`** (2026-11-26), on 4g, decision 5 and decision 6, as ruled. What the build settled:
    - *The split.* Every call into Apple's frameworks is in std's Swift glue, `include/kama_app_ios.swift` (158
      lines): the delegates, the view, the display link, the scene's mapping (4c), and a fourth function beside 6's
      three, `kama__ios_watch(fd, delay)`, which holds decision 5's run-loop source and its one timer. So `kama_app.h`'s
      iOS arm includes no Apple header, and P13's header-order trap (Foundation's `memcpy` macro against
      `kama_runtime.h`) cannot arise. The arm keeps every decision (the pace, what is due, the pass), and each of the
      glue's three callbacks into it (a frame, a lifecycle event, `woken`) ends by setting the link and the deadline.
    - *Swift reaches C through callbacks handed in,* `@convention(c)` parameters of `kama__ios_main`: no bridging
      header and no module map. So 6e's "a Swift file calling C by name" was not needed here; it is a package's
      question alone now, KR-452.
    - *A wake from another thread is posted to the main thread* (`DispatchQueue.main.async`), not an `isPaused =
      false` on the waker's thread as 4g-3 had it. The main thread could pause the link just after the waker unpaused
      it, having read the generation before the wake moved it, and that wake would be lost. Posts coalesce on
      `kama__app.pending`, which the main thread clears before it looks at the generation.
    - *The scene delegate is named in code* (`configurationForConnecting`), so the plist names no class, and the
      object holding it is the one `kama__ios_main` pulls out of the program's archive: P19's trap does not arise.
    - *`Pace::AtMost` also skips a frame that comes early,* by the web's rule, since a link's range is a request.
    - *`run` off `main`'s thread panics,* since UIKit runs only there.
    - *Only an app.* The driver says `-DKAMA_IOS_APP` for an iOS app, as it says `-DKAMA_ANDROID_APP`, and adds the
      glue to one that imports std::app (6c), compiled through 6e's path as std's Swift module, `kama_std` (`std` is the
      module libc++'s module map declares). An iOS executable under `simctl spawn` keeps the native arm, where
      `std::app::ios::layer()` is null. `check-ios-app.sh` holds it: the glue and UIKit are in an app on std::app, and
      in no other build.
    - *Probes,* 2026-11-26, on the iOS 27.2 simulator (one made for them and deleted after), Swift 6.4.2:
      - P23: `simctl launch` of Settings sends the app `sceneWillResignActive` (`Suspended`, and no tick while
        suspended), and `simctl launch` of the app again brings the same process back (`Resumed`, the same pid), while
        `kama run`'s console keeps streaming;
      - P24: another isolate's wake reaches an app whose link is paused (`app_pace_waker`, run as an app);
      - P25: a scene connects with its delegate named only in code, under the plist kama writes;
      - P26: `@c` functions with `@convention(c)` parameters build for the simulator and the device with no diagnostic.
    - *Measured.* 61 to 62 ticks a second at every refresh on the 60 Hz simulator, debug and release. With the pass
      taken out of `woken`, `app_fiber_wake` as an app hung (its reader's bytes never woke the loop), so the kqueue's
      run-loop source is what carries a fiber's I/O.
    - *The leg.* App fixtures now run one at a time, after the fan-out, since a second app's launch sends the first to
      the background. On the iOS leg each single-file fixture that calls `std::app::run` runs as an app too
      (`app_loop`, `app_pace_idle`, `app_pace_waker`, `app_pace_rate`, `app_fiber_pace`, `app_fiber_wake`). The new
      `app_ios_lifecycle` asks the leg to send it away and back (the console lines `kama-leg: background` and
      `kama-leg: suspended`). Three fixtures changed with it:
      - `app_fiber_pace` became one `run` through its three paces by `setPace`, since `run` does not return on iOS;
      - each fixture's last tick quits on iOS, as on the web;
      - `app_runner_device` hears `NoRunner` as an iOS app too (KR-445), and quits with its skip, 42.
    - *The matrix,* on Windows' `0.9.1033` beneath it: native 3,374, sanitizers 3,382, wasm 3,260, the iOS simulator
      3,351 (the eight apps among them), 121 guards, none failed.
- **Decision 4g, briefed 2026-11-13 and RULED as recommended the same day (4g-1 to 4g-4): a program states its pace in `run` (every
  refresh, at most a rate, or on demand), and an app on demand ticks only when something wakes it, on every host.**
  The maintainer asked whether decision 4 serves "any app", not only a game. As drafted it did not, and neither does
  any host today.

  *Today, measured.* No host has an idle mode.
  - **Native.** `run` is `while (tick(state)) { }` (`include/kama_app.h`). A tick that does nothing ran 66 to 68 million
    times in 2 s on this Mac, over three runs (`0.9.945`, `.scratch/peer18/idle`): 1.99 s of user time in 2.00 s,
    so one core stays busy. A window changes nothing,
    since `@kama/window` pumps GLFW with `glfwPollEvents`, which never waits.
  - **The web** ticks on every `requestAnimationFrame` (`emscripten_set_main_loop_arg(…, 0, 1)`).
  - **Android** polls its looper with a zero timeout while resumed (`ALooper_pollOnce(wait ? -1 : 0, …)`).
  - **iOS,** as 4b stands, ticks at the display's maximum: 120 a second on the iPad.

  A reader, a form or an editor with nothing to draw keeps the CPU, the GPU and the screen awake. Apple's energy guide
  names both halves: "Your app shouldn't refresh content unnecessarily", and "Every time your app updates (or "draws")
  content to screen, it requires the CPU, GPU, and screen to be active."

  *What others do* (sources fetched 2026-11-13 at winit `f0abec90a`, SDL `b029df06b`, GLFW `92dcf4ce7`, Bevy
  `7ea4827e1`, Godot `960f4db5b`, Flutter `acbd9e035` and emscripten `aafdf7e9e`, plus the Android, Apple and Unity
  reference pages).

  | | the idle mode | its default | what ends the wait | a wake from another thread | a rate below the display's |
  |---|---|---|---|---|---|
  | winit | `ControlFlow::Wait`, `WaitUntil(Instant)`; `Poll` runs flat out | `Wait`: "Defaults to [`Wait`]" (`winit-core/src/event_loop/mod.rs:543`), since 0.29, "Change default `ControlFlow` from `Poll` to `Wait`". Its crate docs: "ideal for non-game applications … uses significantly less power/CPU time than ControlFlow::Poll" (`winit/src/lib.rs:105-107`) | an OS event, the deadline, `request_redraw`: "Winit will aggregate duplicate redraw requests into a single event" (`winit-core/src/event.rs:532-533`) | `EventLoopProxy::wake_up`, coalesced (`mod.rs:466-479`). Windows waits in `MsgWaitForMultipleObjectsEx` (`winit-win32/src/event_loop.rs:858`) and the proxy posts a message (`:934`) | none: `WaitUntil`'s doc sends a display-rate app to `Poll` and "the VSync functionality of a graphics API" (`mod.rs:561-563`) |
  | SDL3 | `SDL_HINT_MAIN_CALLBACK_RATE` set to `"waitevent"`, "useful for apps that are completely idle except in response to input" (`SDL_hints.h`) | `"0"`, as fast as possible | an event, in `SDL_WaitEvent` (`src/main/generic/SDL_sysmain_callbacks.c:68-69`). One iteration runs at once when the hint is set, "to render an initial image" | `SDL_PushEvent`, "safe to call … from any thread" (`SDL_events.h:1475`), which wakes the waiter (`src/events/SDL_events.c:1264-1265`) | the same hint as a number of Hz: a sleep to the next deadline (`generic/SDL_sysmain_callbacks.c:100-106`); on iOS the display link's `preferredFrameRateRange`, ⅔ of the rate to the rate (`ios/SDL_sysmain_callbacks.m:47`). `"waitevent"` is not read on iOS |
  | GLFW | the program calls `glfwWaitEvents` or `glfwWaitEventsTimeout` in place of `glfwPollEvents`: "This saves a great deal of CPU cycles and is useful for, for example, editing tools" (`docs/input.md:57-58`) | the program's | an event, or the timeout | `glfwPostEmptyEvent`, which "may be called from any thread" (`include/GLFW/glfw3.h:4645-4651`) | none |
  | Bevy | `UpdateMode::Reactive { wait, … }` | `WinitSettings::game()`: `Continuous` when focused, reactive at 60 Hz when not (`bevy_winit/src/winit_config.rs:20-21`, `:72-75`). `desktop_app()` waits up to 5 s focused (`:33-34`) | winit's, and `RequestRedraw`: "even if their control flow is set to `Wait`" (`bevy_window/src/event.rs:48-49`) | winit's `EventLoopProxy` (`bevy_winit/src/lib.rs:228`) | none built in |
  | Godot | `application/run/low_processor_mode`: draws only when something changed (`main/main.cpp:5137-5139`), with a fixed 6,900 µs sleep between frames, "Roughly 144 FPS" (`:2256`) | off: "intended for editors or mobile applications. For most games … keep this setting disabled" (`doc/classes/ProjectSettings.xml:412`) | the sleep's end, not a wake | | |
  | Flutter | a frame only when one is scheduled: after `scheduleFrame()` "the engine will (eventually) call [handleBeginFrame]" (`scheduler/binding.dart:922-926`), at the next vsync (`:932`) | on demand. `scheduleForcedFrame` "will cause significantly higher battery usage when the device should be idle" (`:979-980`) | a scheduled frame | | |
  | Unity | `OnDemandRendering.renderFrameInterval`: render at a fraction of the rate, "independent from all other subsystems (such as physics, input, or animation)" | every frame | | | the interval divides `Application.targetFrameRate` (named on the same page) |
  | the hosts' own | Android: `ALooper_pollOnce` with a negative timeout "waits indefinitely until an event appears", and a Choreographer callback runs "only … on the next frame, not all subsequent frames". iOS: a paused `CADisplayLink` "doesn't send notifications to the target". The web: `emscripten_request_animation_frame`, "a single `requestAnimationFrame()` callback call" | | | Android: `ALooper_wake`, which "can be called on any thread". iOS: `isPaused` "is thread safe, so you can set it from a thread separate to the one in which the display link runs" | iOS: the display link's `preferredFrameRateRange` |

  The general-purpose libraries all offer a wait, and winit waits by default. The game-first ones (sokol, Unity, and
  Godot's default) run every frame. SDL alone carries both choices in one setting: a rate, or a wait.

  *The kama example.* A notes app. Idle, it ticks 0 times a second, where today it ticks 33 million times natively and
  120 times on the iPad. A key gives one tick, and so does a message from its sync isolate. A fling gives a tick per
  refresh until it stops, and a blinking caret gives two ticks a second:

  ```kama fragment
  import { std::app::App, std::app::Lifecycle, std::app::Pace, std::app::run, std::app::requestTick, std::app::waker,
           std::time::monotonicNow };
  type resource Notes implements App {
      …
      public ctor make() { …; this.inbox.wakeOnSend(waker: waker()); }  // another isolate's message wakes it
      public fn bool tick() {
          this.window.pump();                                         // what woke this tick
          … apply the events and the sync isolate's messages; draw if anything changed …
          if (this.fling.moving()) { requestTick(at: monotonicNow()); }  // the next frame
          else if (this.editing) { requestTick(at: this.caretBlink); }   // the caret's next blink
          return true;
      }
      public fn void lifecycle(Lifecycle event) { … }
  }
  fn uint8 main() { run(app: new Notes.make(), pace: Pace::OnDemand); return 0; }
  ```

  A game says `run(app: new Game.make(), pace: Pace::EveryRefresh)`, which is today's loop. On a 120 Hz iPad,
  `Pace::AtMost(hz: 60.0)` runs the display link at 60.
  - **4g-1. The pace is a required argument of `run`, an enum, and `setPace` changes it on the loop's thread.**

    ```kama fragment
    @nonExhaustive
    type enum Pace { EveryRefresh, AtMost(float32 hz), OnDemand; }
    fn void run(Owned<App> app, Pace pace);
    fn void setPace(Pace pace);
    ```

    `setPace` is how an editor that plays a video asks for `EveryRefresh`, then `OnDemand` again. There is no
    default, because the peers split: winit waits, while SDL, Bevy and Godot run flat out. A general-purpose language
    has no obvious answer between them, and kama states such a choice where it is made, as every keyed reader states
    `strict:` (`JsonDeserializer.make(src:, strict:)`, SPEC). *Sacrifice:* the 10 calls to `run` in the corpus, the docs and the examples change, in one
    commit, which pre-1.0 allows. A game writes one more argument. *The other answer, a default:* a reader of
    `run(app:)` cannot tell an app that idles from one that spins, and either default is wrong for half the programs.
  - **4g-2. An app on demand ticks once per wake, and four things wake it.**
    1. **A lifecycle event that resumes it** (`Resumed`, then `SurfaceReady`). Ticks follow.
    2. **`requestTick(at: Instant)`, on the loop's thread,** asks for one tick at the first refresh at or after `at`.
       `monotonicNow()` means the next frame (an animation); a later instant is a timer (a caret's blink). Requests
       coalesce: the earliest pending one wins, and one tick answers every request whose instant has passed, as winit
       and Flutter coalesce theirs.
    3. **`waker()` returns a `std::concurrent::Waker`,** the type `Poller.waker` returns (SPEC, *Waking a loop from another isolate*). So another
       isolate's `wake()`, or a channel's `wakeOnSend(waker:)`, ends the wait, with no new concept. It is `Sendable`
       and `Copyable`, its wakes coalesce as a Poller's do, and its ops table (`kama_waker_ops`) takes the app loop
       as one more backend. *(Corrected when built: `Receiver.wakeOnSend` needed no change. `unsafe` marks a
       function's body, not its callers — SPEC, *`unsafe fn`* — so safe code already called it, as
       `tests/net_poller_waker.kama` does. What a new maker of a `Waker` needs is a `friend` grant.)*
    4. **Input.** Whoever delivers an event wakes the loop: the window package for its window's events (4g-3),
       std::app for Android's input queue, and decision 12 for iOS's touches.

    The first tick after `run`, and after `setPace(pace: Pace::OnDemand)`, runs at once, so an app draws its first
    frame unasked; SDL 3.6 does the same. A suspended app still gets no tick, on demand or not.
    *Sacrifice:* an app on demand asks for every frame its animation needs, and one that forgets freezes mid-animation
    until the next event, which is Flutter's contract too. *The other answer, Godot's:* a fixed sleep (6,900 µs) between
    frames that draw only when something changed. No request can be forgotten, but the app wakes 144 times a second to
    find nothing, and only the engine's own renderer can say what "changed" means.
  - **4g-3. Where an idle app waits, per host.**

    | host | an idle app on demand | a wake from another thread | a deadline |
    |---|---|---|---|
    | native, no window package | a condition-variable wait in `run`'s loop | the waker signals it | the wait's timeout |
    | native, with a window package | the package's wait on its OS queue (GLFW's `glfwWaitEventsTimeout`), through the seam below | the package's wake (GLFW's `glfwPostEmptyEvent`, any thread) | the wait's timeout |
    | Android | `ALooper_pollOnce` with the deadline's timeout, else -1 | `ALooper_wake` | the timeout |
    | iOS | the display link paused (`isPaused`) | `isPaused = false`, which is thread safe | a run-loop timer that unpauses the link; winit's AppKit backend drives a `CFRunLoopTimer` the same way (`winit-appkit/src/app_state.rs:392-398`) |
    | web | no frame requested | posted to the main thread, which requests one, by the route KR-3 step 10 gives a Poller's waker | a timeout that requests a frame |

    **The native seam.** On a desktop the OS's event queue belongs to the package that owns the window, so std::app
    takes two callbacks from it: `wait(deadline)`, called on the loop's thread, and `wake()`, callable from any
    thread. `@kama/window` installs GLFW's. One package installs them per program, and a second install panics,
    naming both. *Sacrifice:* a seam in std that only a window package fills. *The other answer:* the program waits in
    its own tick (`window.waitEvents()`). That works natively and nowhere else, since a tick on the web, iOS or Android
    must return to its host.

    **Fibers on the loop's thread.** A scheduler turn there may not block (P4). So a fiber parked on I/O on the main
    thread wakes nothing while the app is idle, until decision 5 makes the poller a wake source: its descriptor as a
    run-loop source on iOS, the looper on Android. Until then, an app on demand keeps its I/O on another isolate (P4's
    shape, which works today on every host), and that isolate's channel wakes the loop through `wakeOnSend`.
  - **4g-4. A rate below the display's is `Pace::AtMost(hz:)`, and it is std::app's, as SDL's is.**
    - **iOS:** the display link's `preferredFrameRateRange`, from ⅔ of the rate to the rate, preferring the rate (SDL's).
    - **The web:** a frame callback returns without ticking until 1/hz has passed since the last tick, by the frame's
      own timestamp.
    - **Android and native:** a sleep to the next deadline after each tick, SDL's generic loop.

    This settles what 4b deferred. A 60 Hz game on a 120 Hz screen says `AtMost(hz: 60.0)`. On iOS this is the only
    place it can be said, since the display link is std::app's. The present's mode (vsync on or off, a mailbox) stays
    `@kama/gpu`'s, under decision 12. *Sacrifice:* natively the sleep is not aligned to the display, as SDL's is not.
    A cap aligned to vsync belongs to the present, which kama's std cannot reach. *The other answer, winit's:* leave
    every cap to the present. Then iOS has none, because a link ticking at 120 makes the GPU package drop every other
    frame it was already asked for.
  - *GOALS.*
    - #4, one way: one `Pace`, one wake type (`Waker`, already std's) and one place for a cap.
    - #5, explicit: the pace is stated at `run`, and an app on demand asks for each frame by name.
    - Performance, parity or better: an idle app goes from a busy core to no ticks, as with winit's `Wait`. A game's
      loop is unchanged.
    - Platform deltas, not limits: each host waits in its own way (the looper, the display link, a frame request, the
      OS queue) behind one surface.
    - #1, library in kama: the wake logic is std's, over `kama_app.h`'s per-host seam.

    *Practice:* `tickWhileSuspended` is already a setting on the loop, std's `Waker` (shipped with the `Poller`) is
    the wake, and every keyed reader's required `strict:` is the precedent for no default. *Production:* winit's `Wait`, `WaitUntil` and proxy, SDL's one
    setting for a rate or a wait, and Android's and Apple's own primitives.
  - *Size M–L.*
    - **Every arm of `kama_app.h`:** native (a condition variable and the seam), web (frame requests), Android (the
      timeout and `ALooper_wake`), and iOS with decision 4's arm.
    - **std::app:** `Pace`, `setPace`, `requestTick`, `waker()`, and `run`'s new argument across the corpus; SPEC
      and `targets.md` too.
    - **Fixtures, native:** ticks counted over 200 ms of idle are 0; a `requestTick(at:)` 50 ms out ticks once; a
      worker isolate's message wakes an idle app; `AtMost(hz: 100.0)` gives about 100 ticks a second.
    - **Fixtures, elsewhere:** wasm under node and in a browser (`kama run --headless`), and Android on the emulator.

    `@kama/window`'s install of GLFW's wait is the package's own work, relayed by the maintainer. 4g changes every
    host, so it is built before decision 4's iOS arm, which then takes `Pace` from the start.

  - **Built `0.9.958`, as ruled, after `0.9.957`** (the seam's `static Optional<EventWait>` had no way to start as
    `None`: every static now states its start). What the build settled:
    - *Native:* the idle wait is `Atomic.wait`'s table on the app's generation word (`kama_atomic_wait_until`), so an
      isolate that runs fibers parks its root and its scheduler keeps running, and no new primitive was needed. The
      loop reads the generation before each tick, so a wake during a tick is a tick after it.
    - *The window package:* `setEventWait(owner:, wait:, wake:)`, its wait an `EventWait(Optional<Instant> until)` and
      its wake an `@foreignEntry` `EventWake()`. Each return from the package's wait is one tick, since what ends it
      is the window's input. Installed on another thread than the loop's, it panics at the first idle wait.
    - *Web:* on demand pauses emscripten's main loop after a tick with nothing due, a later request arms
      `emscripten_set_timeout`, and a wake resumes it. 4g-3's "the route KR-3 step 10 gives" does not exist (step 10
      is fibers over JSPI): a wake from another thread goes through `emscripten_proxy_async` to the loop's thread,
      which in a threaded build is `main`'s worker (`PROXY_TO_PTHREAD`), measured in a probe under node. Under node an
      app whose every wake source is gone ends as node does with an empty event loop; a browser keeps the page.
    - *Measured* (M4, `--release`, three interleaved runs of a 2 s idle app): `EveryRefresh` 1.99 s of user time,
      `OnDemand` 0.00 s and exactly two ticks.
    - Fixtures: `app_pace_idle`, `app_pace_waker`, `app_pace_rate`, `app_event_wait.d`, `trap/app_pace_rate_zero`,
      `trap/app_event_wait_twice`. The browser half runs on CI's wasm job. Android's ran on the Windows box's emulator
      (`0.9.963`), and found the arm ticking an app on demand for the glue's own commands; only what the app hears, input
      and the window's own news tick it now, and the two fixtures there count from `FocusGained`, the last of an activity's start.
- **P12, run 2026-11-15: a kqueue wakes a sleeping CFRunLoop by three routes, on the Mac, the simulator and the iPad.** The
  fiber scheduler waits in one kqueue per isolate (`kama__sched_wait`, `include/kama_sched.h`), so the question for a
  loop that UIKit owns is whether that kqueue's descriptor can end the run loop's sleep. A C probe
  (`.scratch/d5/p12.c`) registered a socket's `EVFILT_READ` and an `EVFILT_USER` in a kqueue, slept the main thread in
  `CFRunLoopRun`, and had another thread make the socket readable or trigger the user event, ten times 30 ms apart.
  The time from the event to the main thread's callback, which drained the kqueue with a zero timeout as a scheduler
  pass would. On the iPad the same probe ran inside a signed UIKit app (`.scratch/d5/dev`, bundle
  `com.cosmiccanopy.kama.p12`), each route once with the display link paused and once with it running at the screen's
  rate:

  | route | Mac (M4, macOS 26.7.3) | simulator (iOS 27.2) | iPad Pro M1 (iOS 26.4.1), link paused | link running |
  |---|---|---|---|---|
  | (A) a `CFFileDescriptor` on the kqueue's descriptor, a source of the main run loop | 10 of 10, 0.03–0.19 ms | 10 of 10, 0.03–0.18 ms | 10 of 10, 0.10–0.29 ms | 10 of 10, 0.03–0.14 ms |
  | (B) a GCD read source on the descriptor, targeting the main queue | 10 of 10, 0.02–0.15 ms | 10 of 10, 0.03–0.16 ms | 10 of 10, 0.05–0.21 ms | 10 of 10, 0.04–0.21 ms |
  | (C) a watcher thread waiting on the descriptor, then `CFRunLoopSourceSignal` and `CFRunLoopWakeUp` | 10 of 10, 0.01–0.04 ms | 10 of 10, 0.02–0.10 ms | 10 of 10, 0.06–0.22 ms | 10 of 10, 0.05–0.20 ms |

  Apple documents route A for exactly this: "You can monitor kqueue file descriptors for read activity to find out when
  an event the kqueue is filtering for has occurred" (the `CFFileDescriptor` reference), and "Each call back is one-shot,
  and must be re-enabled". libuv warns the other way in general: "Embedding a kqueue fd in another kqueue pollset
  doesn't work on all platforms. It's not an error to add the fd but it never generates events" (`docs/src/loop.rst:164`
  at `3febcb8`). The simulator runs on the Mac's kernel, so the iPad settled it: on iOS's own kernel a kqueue's
  descriptor wakes UIKit's run loop by every route, and on the device the watcher thread's lead over route A is gone
  (0.06–0.22 ms against 0.10–0.29 asleep, and level once the link runs).
- **The starve defect, measured 2026-11-15 (`0.9.959`), fixed `0.9.968`: a fiber on the loop's isolate never ran while the loop ticks without
  parking.** A fiber that sends once a millisecond, spawned beside `run` in the same `scope`, sent this many times in
  200 ms (`.scratch/d5/starve.kama`, the Mac):

  | pace | ticks | the fiber's sends |
  |---|---|---|
  | `EveryRefresh` | 7,086,796 | **0** |
  | `OnDemand`, a request every 10 ms | 21 | 160 |
  | `AtMost(hz: 60.0)` | 13 | 159 |

  A fiber runs only when the root parks (`kama_sched_parkUntil`: "On the root, the park runs the loop until then"). The
  native idle wait parks it (4g's `kama_atomic_wait_until`), and `while (tick)` never does. Read from the code, not run:
  Android's arm waits in `ALooper_pollOnce`, which the scheduler never sees, so a fiber there runs at no pace; natively,
  an installed window package's wait is the same; and on wasm `spawn fiber` is refused today (KR-3 step 10, JSPI).
  **Fixed natively `0.9.968`** (decision 5, built below). The same probe on the Mac then: `EveryRefresh` 199 sends, `OnDemand`
  179, `AtMost` 176. A second defect sat inside it, found by the probe the brief asked for first: a fiber's `requestTick`
  while the idle wait parked the root was seen only at the wait's old deadline, since `Atomic.wait` returns only on a
  changed value. A fiber that asked 30 ms in got its tick at 504 ms, when a backstop isolate woke the app; now at 30 ms.
  Android's half was built `0.9.979` (decision 5's Android half, below); Windows' under a window package `0.9.978` (the watcher on the Poller arm, below).
- **Decision 5, briefed and RULED 2026-11-15, 5a to 5d as recommended: a fiber on the loop's thread runs between ticks, and its I/O
  and timers wake the host's loop, on every host.** The maintainer asked that every other thread keep its fibers, and
  it does: 5a and 5b touch only the isolate that calls `run`. Every other isolate's scheduler and poller are KR-3's,
  unchanged, so a server's or a game's network I/O runs one isolate per core beside the loop's, and the loop's own
  fibers are the new case. The Mac builds the native arms (the starve defect's fix: the pass, and the watcher behind the window-package
  seam) and iOS's with decision 4's arm; the Windows box built Android's (`0.9.979`). P4 left it here ("a scheduler turn on the main thread must not wait in `kevent`"), 4g-3
  deferred to it ("until decision 5 makes the poller a wake source"), and the starve defect showed that the native loop already
  starves such a fiber at every refresh. It is decided once for every host whose loop kama does not own, and decision
  4's iOS arm builds on it.

  *What others do* (sources read 2026-11-15 at Electron `139c603`, libuv `3febcb8`, Chromium `a7b97d6`, Flutter
  `e8ac49a`, Dart `649fb96`, Qt `d8133df`, GTK `2c32595`, Swift `0b9e4c7`, kotlinx.coroutines `ead0821`, gomobile
  `1977704`).

  | | where its tasks run | what wakes the UI loop for I/O | its timers | a helper thread |
  |---|---|---|---|---|
  | JavaScript, the browser | on the page's one thread | the browser's own event | the browser's | no |
  | Swift, `MainActor` | the main dispatch queue (`DispatchGlobalExecutor.cpp:393`), drained by the main run loop through its port (`CFRunLoop.c:3339`, corelibs) | no I/O layer of its own | a dispatch timer on the main queue (`:364`) | no |
  | Kotlin, `Dispatchers.Main` | `dispatch_async(dispatch_get_main_queue())` (`nativeDarwin/src/Dispatchers.kt:39`); Android's `Handler(Looper.getMainLooper())` (`HandlerDispatcher.kt:105`) | none in the dispatcher | a `CFRunLoopTimer` on the main loop (`:79`); `postDelayed` | no |
  | Qt on iOS | the UI thread | one `CFSocket` per descriptor (`qcfsocketnotifier.cpp:122`), re-enabled by hand each pass (`:131`) | one `CFRunLoopTimer` for all of them (`qeventdispatcher_cf.mm:583`) | no |
  | Chromium, Android's UI | the UI thread | `ALooper_addFd` per descriptor (`message_pump_android.cc:155`), an eventfd for posted work (`:381`) | a timerfd added to the looper (`:692`) | no |
  | Chromium, iOS | the UI thread, as `CFRunLoopSource` work (`message_pump_apple.mm:128`): "unable to drive the loop directly" (`message_pump_apple.h:315`) | descriptors are watched on a separate I/O thread; a `CFFileDescriptor` pump exists for tvOS and Cronet builds (`message_pump_io_ios.cc:95`, `message_pump_for_io.h:31`) | one `CFRunLoopTimer`, re-armed (`message_pump_apple.mm:161`) | yes, the I/O thread |
  | GTK 4 on macOS | the main thread | "the macOS API's don't allow us to wait simultaneously for file descriptors and for events. So … we push the actual work of calling select() to a helper thread" (`gdkmacoseventsource.c:73-77`), which signals a source (`:246`) | a one-shot `CFRunLoopTimer` (`:959`) | yes |
  | Electron (Node in Chromium) | the UI thread: `uv_run(…, UV_RUN_NOWAIT)` posted as a task (`node_bindings.cc:1157`, `:1173`) | an "embed thread" waits on libuv's descriptor: `poll()` on the kqueue (`node_bindings_mac.cc:32`), `epoll_wait` (`_linux.cc:32`), and on Windows takes the completion and posts it back: "Give the event back so libuv can deal with it" (`_win.cc:47`) | libuv's, as that wait's timeout | yes |
  | Flutter | the platform thread; dart:io's I/O on its own thread (`eventhandler_macos.cc:491`), posted to the isolate | an isolate message becomes a task (`dart_message_handler.cc:38`) | one `CFRunLoopTimer` (`message_loop_darwin.mm:27`), one timerfd on Android (`message_loop_android.cc:33`) | yes, dart:io's |
  | Go, gomobile | goroutines on other threads; UIKit keeps the locked main thread (`darwin_ios.go:42-49`) | UIKit's callbacks send events by channel (`:161`) | | yes, Go's |

  Every UI-thread model in the table but Go's and Flutter's runs its continuations on the UI thread, and every one
  folds its timers into one timer of the host's. Where the host has a descriptor source, the libraries use it (Qt's
  `CFSocket`, Chromium's `ALooper_addFd`); where it has none, they use a thread (GTK, Electron).

  *The kama example.* A chat client whose socket is read by a fiber on the loop's isolate:

  ```kama fragment
  fn void reader(TcpStream s, Sender<string> lines) {
      while (true) {
          … s.read(into: buf) parks this fiber until bytes come …
          _ = lines.send(item: line);
          requestTick(at: monotonicNow());          // a fiber on the loop's thread may ask for a frame
      }
  }
  fn uint8 main() {
      Channel<string> ch = Channel.bounded(capacity: 64);
      scope {
          spawn fiber reader(s: give sock, lines: ch.sender());
          run(app: new Chat.make(lines: ch.receiver()), pace: Pace::OnDemand);
      }
      return 0;
  }
  ```

  Today this works natively on demand and nowhere else. At `EveryRefresh` the reader never runs (the starve defect). On Android
  it never runs. On iOS, with decision 4's arm as drafted, the display link calls the tick from UIKit's run loop and
  nothing runs the scheduler. Under `@kama/window`'s wait it runs only when a window event happens to end the wait.
  With this decision, a message arriving on the socket is drawn within one pass on every host: about 0.1 ms to the
  main thread on iOS (P12), and then a tick.
  - **5a. A scheduler pass before every tick, on every host and at every pace.** The pass never waits: it takes
    remote wakes, fires due timers, polls I/O with a zero timeout, and runs each fiber that was ready when the pass
    began until it parks. A fiber made ready during the pass runs in the next, so a fiber that yields in a loop cannot
    hold the tick off. Before the tick, so the tick sees what its fibers did. An isolate that has never spawned a
    fiber has no scheduler, and the pass is one pointer test, so a game's loop is unchanged. The pass also runs on
    every wake of 5b, with no tick unless one was asked for. *Sacrifice:* a fiber that computes for long between parks
    delays the next frame. That is the rule of every UI thread in the table (a long `MainActor` task drops frames), and
    fibers' own: "A fiber in a pure CPU loop is not interrupted" (`docs/design/fibers.md:491`). *The other answer, a pass after the tick:* the same
    cost, and the tick sees its fibers' work one frame late.
  - **5b. While the host's loop sleeps, the scheduler's poller wakes it: through the host's own descriptor source where
    it has one, and a watcher thread where it does not.**

    | host | what the poller wakes | how |
    |---|---|---|
    | native, no window package | the idle wait | nothing new: the wait parks the root, so the scheduler is already waiting (the starve probe's 160 and 159) |
    | iOS | UIKit's main run loop | a `CFFileDescriptor` on the isolate's kqueue, in the common modes, re-enabled after each pass (route A; Apple documents kqueue descriptors for it) |
    | Android | the activity's looper | `ALooper_addFd` of the scheduler's epoll descriptor, as Chromium adds its descriptors; epoll(7): "If an epoll file descriptor has events waiting, then it will indicate as being readable". Proved on the emulator, `0.9.979` |
    | native, a window package's wait | the package's wait, through the seam's `wake` | a watcher thread waits on the poller's descriptor (Electron's embed thread, GTK's select thread) and calls the package's `wake`. std does not know what the package waits in, and GLFW's wait takes no descriptor. On Windows the watcher takes the completion and posts it back, as Electron does |
    | web | | KR-3 step 10 builds it: a JSPI fiber is resumed by the browser's own event, whose callback runs the pass |

    A return the poller caused runs a pass and no tick, unless a fiber asked for one or the app's generation moved.
    *Sacrifice:* three mechanisms behind one behaviour, each in its host's arm of `kama_app.h`, and a thread in a
    program whose loop fibers wait under a window package (made at the first such wait, not before). *The other
    answers, with theirs:* (B) a watcher thread on every host: one mechanism, and the fastest route on the Mac
    (0.01–0.04 ms against 0.03–0.19), though not on the iPad (P12: level with route A), but a thread in every app with
    fibers on its loop where iOS and Android have an API made for this, and two switches per wake. (C) refuse a fiber on the loop's isolate (Go's and Flutter's shape,
    and P4's: the I/O on an isolate of its own, a channel per result). JavaScript, Swift, Kotlin, Qt and Chromium all
    run continuations on the UI thread, and the refusal would make every UI program in kama write the channel. (D) a
    pass per tick and nothing more: fibers advance at the frame rate, and stop whenever the app idles or is suspended.
    That is 4g's interim, and it defeats `OnDemand` for any app whose input is a socket.
  - **5c. The host's deadline is the earlier of the app's request and the scheduler's earliest timer.** Natively it is
    already (the root's park runs the timer heap). On iOS one `CFRunLoopTimer`, re-armed after each pass, as Qt,
    Chromium, Flutter, GTK and Kotlin each keep one. On Android the poll's timeout, which the arm already computes from
    the app's request. Under a window package, the `until` the seam passes. *Sacrifice:* none found; a timer per
    fiber is what every peer avoided.
  - **5d. While suspended, the passes go on and the ticks do not.** A fiber's I/O completes while the app is under
    Control Center or paused on Android, so a reply is not lost to a suspension; the tick waits for `Resumed`, as
    today. iOS suspends the whole process soon after it moves to the background, and that suspends the fibers too.
  - *GOALS.* #4, one way: a fiber is a fiber on every isolate and every host, and none of the three mechanisms is
    visible to a program. #5, explicit: where a fiber's work runs (between ticks, on the loop's thread) is stated in
    SPEC with its cost. Parity or better: a game's loop gains one pointer test; an app on demand whose input is a
    socket stays idle until the socket speaks. Platform deltas, not limits: each host's own source, a thread only
    where the host offers nothing. *Practice:* the native idle wait already parks the root (4g), and `Poller.waker`
    already wakes a loop from another isolate. *Production:* Qt's and Chromium's per-descriptor sources, GTK's and
    Electron's helper thread where the host has none, and one host timer for all deadlines, as all of them keep.
  - *Size S–M:* the pass in `kama_sched.h`; each arm of `kama_app.h` calls it (native now, closing the starve defect; Android in
    `0.9.979`, on the emulator; iOS with decision 4's arm); the watcher behind the window-package seam; SPEC (*`std::app`* and
    *Fibers*) and `targets.md`. Fixtures: the starve probe at every pace (sends counted beside the ticks); an app on
    demand woken by a fiber's socket read and by a fiber's timer; `app_event_wait.d` with a fiber's read ending the
    package's wait.
  - **5e, ruled 2026-11-15 while building 5b: a window package's input wakes the app through `waker()`, and a return of its
    wait is a tick only when something asked for one.** 5b says a return the watcher caused is a pass and no tick, but
    `EventWait` returns nothing, and SPEC said every return was a tick, taken as input. When input and a fiber's bytes
    end the same wait, std could not tell them apart. *The kama example:* a chat app on demand under `@kama/window`
    whose server sends 100 messages a second, and whose reader fiber asks for a tick only at a mention. Every return a
    tick: about 100 frames a second drawn for nothing. With 5e: none until a mention or a keypress. *What others do:*
    SDL's `SDL_WaitEventTimeout` answers whether an event came (a `bool`); winit keeps a wake from another thread
    (`EventLoopProxy::wake_up`) apart from window events, and the app asks for each redraw; on the web kama's own window
    package already calls `Module._kama_app_wake()` when its DOM input arrives. *The other answer, a `bool` from
    `EventWait`:* the same frames, but a second way to say "input came", on the desktop only, beside the web's. The
    maintainer asked which was the production answer, and took this one. The package's wait is also told that an `until`
    already passed asks for a poll (`glfwPollEvents`), since a fiber that is ready leaves the loop nothing to wait for.
    Relayed to `@kama/window` with `setEventWait` itself.
  - **Built natively `0.9.968`.** `kama_sched_pass` and `kama_sched_hostWait` (the flush before a host's wait: kqueue's
    changelist, where a writer's interest rides the next wait, and the ring's unsubmitted entries; and the deadline: now
    with a fiber ready, else the earliest timer) in `kama_sched.h`, and the native arm of `kama_app.h`. The idle wait is
    on a new `epoch` word, which a wake and a request on the loop's thread both move, while `due` still reads
    `generation`, so a fiber's request for later is a later tick. The package's post is coalesced until its wait
    returns, not until a tick, or a wake after a pass with no tick would never reach it. A wake from the loop's own
    thread posts nothing (the wait is not running there). The watcher waits level-triggered on its own queue holding the
    scheduler's (a kqueue in a kqueue, P12's route C; an epoll in an epoll), and after each post waits for the loop's
    next pass, so it never spins. On the ring it waits on an eventfd registered with the ring
    (`IORING_REGISTER_EVENTFD`) while it runs: a `DEFER_TASKRUN` ring's own descriptor reported a completion to another
    thread's `poll` only at that poll's 2 s timeout (1,957 ms late), against 0.305 ms for the eventfd and 0.066–0.081
    ms for an epoll in an epoll (measured 2026-11-15, Linux 7.0.9 in the container, run privileged, since its default
    seccomp refuses the ring). Fixtures `app_fiber_pace`, `app_fiber_wake`, `app_event_wait_fiber.d` (it fails with the
    watcher off), native, the san and tsan legs, and Linux on epoll and on the ring.
    *Measured on the M4, release builds, five runs interleaved:* a loop at every refresh whose isolate has no fibers
    went from 89–95 to 112–115 million ticks a second, because a tick no longer stores the package's flag with a full
    fence. A fiber on the loop's isolate that holds a socket costs one zero-timeout poll per tick: about 80,000 ticks a
    second flat out, where the old loop showed 93 million only because the fiber never ran. The poll is macOS's cost:
    `kevent` with a zero timeout takes 12.1–12.4 µs there (whatever the list's length; `poll` on the kqueue 5.2–5.7 µs),
    and `epoll_wait` 0.17 µs on Linux. At 120 Hz it is 0.15% of a frame, which is what a game that polls ENet once a
    frame pays.
- **The watcher on the Poller arm, filed 2026-11-15 as a defect.** 5b's watcher needs one descriptor that is readable while
  the scheduler has work. The Poller arm has none: on Windows it is AFD over a completion port, whose completions a
  second thread would take, and on the poll(2) arm (reached only under `KAMA__SCHED_GENERIC`) the set is an array the
  loop's thread owns. So there, under a window package's wait, a fiber's read or a remote wake waits for some other event
  to end the wait. Its timers already bound it (5c), and without a window package the idle wait parks the root, so only
  that case is open. Electron's Windows embed thread is the production answer: it takes one completion with
  `GetQueuedCompletionStatus`, posts it back with `PostQueuedCompletionStatus`, and wakes the UI thread
  (`node_bindings_win.cc:47`). The Windows box builds it and proves it with `app_event_wait_fiber.d`; the poll(2) arm can
  then take the same snapshot-free shape or stay as it is, which only the tests reach.
  **Built `0.9.978` on the Windows box, in that shape.** `app_event_wait_fiber.d` exited 2 there before (the reader's
  bytes waited for the input at 250 ms), 55 after, 15 of 15 rounds. A port cannot be watched without taking from it, so
  two readers now share one, and building it found three places that had assumed one:
  1. AFD arms a socket only from a wait, so a fiber that parked on a read during the pass had no poll in flight while
     the package waited. `kama_sched_hostWait` flushes that queue as it flushes kqueue's changelist. The fixture's
     30 ms timer fiber hides this on every host, since it ends the wait and the next pass arms the read. A copy with
     the timer at 300 ms, whose reader's tick at about 120 ms checks that the timer has not run, failed 5 of 5 without
     the flush and passed 5 of 5 with it. The fixture took that copy in `0.9.981`, once the ring's watcher below
     passed it too.
  2. A handle park (a pipe's read, `fs::Watcher.next()`) cancelled at its deadline took `STATUS_CANCELLED`, "a wait
     already took it off the port", as "no report will come". A packet the watcher holds is posted back, though, and
     its report would land on a frame that is gone. The park cancels only a packet not yet reported, and the loop's own
     wait reports what it takes before the fiber runs again, so that answer now means "wait for the report".
  3. A fired timer packet the watcher held while the timer was set again came back as the new one's. Each arm carries
     its number in the packet, and an older arm's packet is passed over.

  The thread stops on a packet keyed by its own address, which the scheduler's wait passes over if it is left behind.
  The poll(2) arm stays as it is: only tests reach it on these hosts.
- **The ring's watcher, filed 2026-11-18 as a defect: it heard a fiber's socket late, or never.** Found by the 300 ms
  copy of `app_event_wait_fiber.d` above, in WSL's Ubuntu 26.04 (Linux 6.18.58): it exits 9 in 5 of 5 runs on the ring
  and 55 in 5 of 5 on epoll (`KAMA_IO_URING=0`). Traced, the reader's first byte reached the watcher 25 ms after it was
  written, and its second never did; the ring held its completion until the timer's pass, 180 ms later. The fixture as
  committed fails there too, at `0.9.977` before any of this session's changes: exit 2 in 5 of 5 on the ring (the
  reader's tick waited for the input at 250 ms), 55 on epoll. So whether CI's Linux leg sees it depends on its kernel.
  - *The kernel, reproduced without kama* (`bench/fiber/ring_eventfd.c`: kama's ring flags, an eventfd registered with it, a TCP pair,
    the owner asleep on a condition variable as a package's wait sleeps). With `DEFER_TASKRUN` the eventfd reported byte
    1 20 ms late and byte 2 not at all (the 1 s bound found it). Without it, both were reported in under 1 ms.
  - *Why.* A deferred completion signals the eventfd from `io_req_local_work_add`. When `eventfd_signal_allowed()` is
    false, `__io_eventfd_signal` defers it through `call_rcu_hurry` (the 20 ms) and sets `IO_EVENTFD_OP_SIGNAL_BIT`.
    Through 6.12, 6.15, 6.18 and 7.0 nothing clears that bit after the signal, so every later deferred signal is
    dropped for the registration's life.
  - *Upstream.* "io_uring/eventfd: reset deferred signal state" (May 2026) clears the bit. "io_uring: defer eventfd
    signaling when queued from a wakeup handler" (August 2026) then defers every signal a socket's wake queues. So
    after both, every wake reaches the watcher an RCU grace period late, about a frame at 60 Hz.
  - *Before both,* kama measured 0.305 ms on 7.0.9 (5b's build above), where the signal was evidently not deferred.
  - *Kernel by kernel,* the eventfd route is lossy, a frame late, or prompt. None of the three is the "fiber's I/O
    ends the package's wait" that 5b rules. CI #505 and #506 failed Linux's leg on it (exit 2).
  - *Briefed and ruled the same day, as recommended (the maintainer: the production answer).* Electron watches libuv's
    epoll descriptor from a thread of its own, libuv keeps sockets on epoll and uses the ring for files, and Chromium's
    and GTK's UI threads run epoll or poll: what a UI loop watches is readiness. A ring offers no repost to another
    thread, as Windows' port does (`0.9.978`). Probe mode 2 (kama's flags, the watcher on the socket itself) heard both
    bytes in under 1 ms. Rejected: making such an isolate run epoll, whose arm is chosen before `run` is known; and
    re-registering the eventfd per wake, still a grace period late.
  - **Built `0.9.981` on the Windows box.** A socket is in the scheduler's `ringWaiting` list while a ring submission is
    in flight (`kama__sched_ringBegin`/`End`, counting reads and writes). The watcher's descriptor on the ring is an epoll
    set of its own holding the waker's eventfd, and before every package wait `kama_sched_hostWait` arms each listed
    socket one shot in it (`kama__sched_ringArm`), so a wait already in flight when the watcher starts is armed too. The
    watcher pulls the set before each wake it sends (`kama_sched_watchDrain`), which disarms what it saw. The eventfd
    registration is gone. `app_event_wait_fiber.d` took its 300 ms copy. WSL, Linux 6.18: 55 in 8 of 8 on the ring, where
    it exited 9 before, and 5 of 5 on epoll. 23 app, fiber-network and process fixtures pass on the ring, on epoll and
    under ASan and TSan. Windows 6 of 6. CI #508 (Linux) and #510 (Linux) passed it.
    Its first macOS run exited 9 with every wake on time: the fixture's writer and typist slept, and macOS coalesces
    a throttled process's timers (under `taskpolicy -b` its 60 ms sleeps took 240 ms, the bytes coming after the 300 ms
    timer, 15 of 15). Its clock is now the loop's own waits: each byte is written once the loop waits in the fake
    queue, the input once the timer fiber has run, and only the timer fiber's 300 ms is a time (`0.9.987`'s tree).
- **Decision 5's Android half, filed 2026-11-17 as a defect.** It was written on the Mac into the row of 4g's
  Android arm, proved on the emulator, and the Windows box shipped that row (`0.9.963`) before the commit reached it,
  so the row closed with `Pace` proved and the fibers unbuilt. Android's arm waits in `ALooper_pollOnce` and never parks
  the root, so a fiber spawned beside `run` there does not run at any pace (read from the code; the native starve probe's
  0 sends is the measured twin). The build is the table's Android line: `ALooper_addFd` of the scheduler's epoll
  descriptor, whose readiness ends the looper's poll, and a pass before each tick; `app_fiber_pace` and `app_fiber_wake`
  run as APKs on the emulator prove it.
  **Built `0.9.979` on the Windows box, in that shape,** with a pass after every return of the looper's poll, as the
  native loop passes after every return of its wait. The scheduler's ident ends the looper's drain, since its
  descriptor stays readable until a pass collects it. Running the fixtures as APKs, which had never been done, found
  three more defects first:
  1. **An app died at its first fiber.** Making the scheduler probes for io_uring, and an app's seccomp filter answers
     `io_uring_setup` with SIGSYS (API 34, syscall 425), not with an error the probe can read. After that, the epoll
     arm's nanosecond wait died the same way (`epoll_pwait2`, 441). Android now builds epoll alone with millisecond
     waits: a process an app starts inherits the filter, so an executable is held to it too. `pidfd_open`, the other
     raw call a fiber makes, passes (a fiber waits on a child in an app, 42 twice).
  2. **The pass compiled empty in an app.** `kama_app.h` included `kama_wait.h`, which says the program parks fibers,
     on every native host but an Android app.
  3. **An app ticked between `Resumed` and `SurfaceReady`,** which SPEC says no host does: the activity's window comes
     after its resume. `app_loop` as an APK, with the focus events only Android sends ignored, exited 11 (a tick having
     heard only `Resumed`) 3 of 3. The first tick now waits for the window.

  The fixtures held on to an older mistake too. `app_pace_idle` and `app_pace_waker` (`0.9.963`) wait for
  `FocusGained` on `ABI_ANDROID`, so as executables under `adb shell`, which have no activity, both hung, 2 of 2 at
  300 s. The Android leg would have shown it, but it is not in CI. They now wait only where there is an activity, and
  `app_fiber_wake` starts its timer and writer from that first counted tick.
  RED: with only the seccomp fix, `app_fiber_pace` exited 134 (its starved fiber's `requestTick` after `run`) and
  `app_fiber_wake` hung. GREEN: `app_loop`, `app_fiber_pace`, `app_fiber_wake`, `app_pace_idle`, `app_pace_waker` and
  `app_pace_rate` as APKs, 4 of 4 each. Every `app_` fixture also passes as an executable on the emulator, natively and
  on wasm, and 12 fiber fixtures pass on the emulator on epoll.
- **P13, run 2026-11-15: P5's glue written both ways, on the simulator.** The glue is P5's app: a view whose
  `+layerClass` is `CAMetalLayer`, a scene delegate that makes the window, a display link that clears a drawable and
  presents, and the app delegate that names the scene delegate. It was written once as Objective-C (P5's `glue.m`)
  and once as Objective-C runtime calls from plain C, compiled with `-x c` as kama's generated C is (`.scratch/d6/rt.c`:
  each message an `objc_msgSend` cast to its signature, the classes made by `objc_allocateClassPair` and
  `class_addMethod`, memory released by hand). Both ran on the iPhone 17 simulator, each handing a 1206 × 2622 layer
  over and ticking 240 frames in 4.0 s (the simulator's 60 Hz).

  | | Objective-C | runtime calls from C |
  |---|---|---|
  | lines (no blanks or comments) | 72 | 93 |
  | the glue's object, `-Os`: text, data | 8,967 + 5,412 bytes (the class metadata) | 3,367 + 88 bytes |
  | the app's executable, Release | 60,112 bytes | 35,232 bytes |
  | one compile, modules warm | 76 ms | 71 ms |
  | what checks a message | clang, against UIKit's and Metal's headers | nothing: a wrong cast is undefined behaviour, found at run time if at all |
  | memory | ARC | `retain`, `release`, `autorelease` and a pool, by hand |
  | constants | from the headers (`MTLPixelFormatBGRA8Unorm`) | copied as numbers (`80ul`, `2ul`), since UIKit's and Metal's headers are Objective-C and C cannot include them |
  | a struct returned (`bounds`, a 32-byte `CGRect`) | as written | `objc_msgSend` on arm64, `objc_msgSend_stret` on the x86_64 simulator, chosen by hand (it links: `nm` shows both) |
  | protocols | declared | `objc_getProtocol("UIApplicationDelegate")` answered NULL at run time, so the app delegate conforms to nothing; UIKit did not check today |

  Two more probes for the third answer, compiling kama's own C as Objective-C (sokol's rule). With `-x objective-c
  -fobjc-arc` alone, 48 of 48 sampled fixtures built (every 25th of `tests/`), and a program naming `id`, `nil`, `YES`,
  `NO`, `BOOL`, `SEL`, `Class` and `self` built and ran, since kama mangles every name. With Foundation included ahead
  of kama's headers, 26 of the 48 failed at one line: `kama_runtime.h:199` declares `memcpy` inside a block, and
  Foundation's `string.h` has made `memcpy` a fortify macro by then.

  The C boundary kama already has: the driver compiles a `.m` or `.mm` `csources` entry as Objective-C
  (`-x objective-c`, `objcflags`; `src/kama.driver.cpp:3640`, `:16328`), so a package's Objective-C builds today. std has
  no source file of its own today: its runtime is headers (`include/`), and its manifest lists no `csources`.
  SPEC refuses the runtime calls written in kama itself: "One C symbol has one kama binding in a program", so
  `objc_msgSend` cannot be bound once per signature, and each would need a C wrapper.
- **P14, run 2026-11-15: the same glue in Swift**, which P13 left out (the maintainer asked "why not Swift?").
  `.scratch/d6/app-swift/glue.swift`, Swift 6.4.2 in the Swift 6 language mode, with kama's two callbacks declared in a
  bridging header and the entry exported to C as `@c(p5_run_app)`. It built with no diagnostic and one concurrency
  annotation (`nonisolated(unsafe)` on the global that holds kama's pointer). Measured beside P13's two, each built by
  `xcodebuild -configuration Release` for the iPhone 17 simulator, and each compile timed warm, five runs interleaved:

  | | Objective-C | Swift | runtime calls from C |
  |---|---|---|---|
  | lines (no blanks or comments) | 72 | 62, and 3 in the bridging header | 93 |
  | the glue's object, `-Os`/`-O`: text, data | 8,967 + 5,412 bytes | 13,280 + 6,096 bytes | 3,367 + 88 bytes |
  | the app's executable | 60,112 bytes | 84,400 bytes | 35,232 bytes |
  | one compile of the glue | 41 ms (clang) | 251 ms (`swiftc`) | 56–74 ms (clang) |
  | 240 frames at 60 Hz | 4.01 s | 4.14 s | 4.0 s |
  | what checks a message | clang | `swiftc`, and Swift 6's isolation checking | nothing |
  | the compiler | the clang kama already runs | a second compiler, which Xcode ships | the clang kama already runs |

  The Swift runtime is the OS's: the executable names 16 dylibs under `/usr/lib/swift` and the app embeds none. The
  same object put in kama's static library (`libapp.a`) beside the host, inside an Xcode target with no Swift source
  of its own, linked with no flag added (the object's autolink entries) and ran (`.scratch/d6/app-swiftlib`, 240 frames
  in 4.12 s). The driver refuses a `.swift` entry in `csources` today: it reads `.c`, `.cpp`/`.cc`/`.cxx`, `.m` and
  `.mm` (`csourceLang`, `src/kama.driver.cpp`).
- **Decision 6, briefed 2026-11-15 and re-briefed the same day after P14 (Swift, which the first brief left out) and the
  Swift-only APIs below; RULED as recommended the same day (6a to 6e): std's iOS glue is a Swift file std ships, and a package's
  `csources` may name a `.swift` file on an Apple target.** Decision 4's arm needs an app delegate, a scene delegate, a
  display link's target and a view whose layer is a `CAMetalLayer`, each a subclass of a UIKit class; decision 12 adds
  touches and the keyboard (`UITextInput`, a large protocol) to the same view. The first brief recommended Objective-C
  and said a package reaches StoreKit through a `.m`; the second half was wrong, since StoreKit's purchase API is now
  Swift's alone.

  *What reaches Apple's APIs* (Apple's documentation pages read 2026-11-15 through their DocC data, whose language
  switcher lists `swift` and `occ`):

  | API | Objective-C | Swift |
  |---|---|---|
  | UIKit (`UIView`), QuartzCore (`CADisplayLink`), Metal: everything std's glue calls | yes | yes |
  | in-app purchase: StoreKit 2's `Product`, `Transaction` (iOS 15) | no; the original `SKPaymentQueue` is deprecated in iOS 18.0: "No longer supported" | yes |
  | SwiftUI, App Intents, ActivityKit (Live Activities), Swift Charts, SwiftData, Foundation Models (iOS 26) | no | yes |
  | WidgetKit's `Widget`: "You build widgets using SwiftUI" | no | yes |
  | visionOS's full space: `ImmersiveSpace` and `CompositorLayer` | no (`cp_*`, the render loop, is C) | yes |

  Apple deprecates neither language: UIKit is still documented in both ("the Swift or Objective-C programming
  language", Apple's UIKit overview), and no Apple statement calling Objective-C legacy was found. What it adds each
  year is Swift's alone. The toolchains that are not Apple's reach those APIs the same way, through a small Swift file
  with a C or Objective-C face: .NET's "Native Library Interop", a wrapper "in Xcode using Objective-C/Swift" whose types
  "need to be annotated with `@objc`" (Microsoft); Kotlin/Native, "indirect interoperability with Swift through
  Objective-C … Pure Swift modules are not yet supported" (kotlinlang.org); Rust's `swift-rs`, a function "annotated
  with `@_cdecl`, so that it is callable from C"; Flutter's plugins, which are Swift by default. Swift's C face is now a
  language feature: SE-0495's `@c`, "Status: Implemented (Swift 6.3)", which formalizes the underscored `@_cdecl`
  (whose own guide: "STRONGLY DISCOURAGED" outside the Swift repo). Since iOS 12.2 the Swift runtime is the OS's
  (swift.org: "delivered as a core component of … iOS"), which P14's executable confirms.

  *What others do* (sources read 2026-11-15 at sokol `93aa187`, SDL `fda4ece`, gomobile `1977704`, Godot `4d0d43b`,
  winit `f0abec9`, objc2 `8a5abac`, zig-objc `bee663f`, Odin `030502c`, dotnet/macios `70490a1`, Kotlin `e12dc36`, objc4
  `fb26509`).

  | | the glue | a subclass | what checks a message |
  |---|---|---|---|
  | sokol (C) | Objective-C: "On macOS and iOS, the implementation must be compiled as Objective-C" (`sokol_app.h:108`) | `@interface _sapp_ios_view : UIView` (`:2905`) | clang |
  | SDL3 (C) | 15 `.m` files in `src/video/uikit/`, and Swift for visionOS | `+ (Class)layerClass` answering `CAMetalLayer` (`SDL_uikitmetalview.m:41`) | clang |
  | gomobile (Go) | a `.m` through cgo: `#cgo CFLAGS: -x objective-c` (`app/darwin_ios.go:10`) | `@interface GoAppAppDelegate : UIResponder<UIApplicationDelegate>` (`darwin_ios.m:22`) | clang |
  | Godot (C++) | 21 `.mm` files; its entry is now SwiftUI (`platform/ios/app_ios.swift:33`) | `@interface GDTView : UIView` | clang |
  | winit (Rust) | runtime calls through objc2's `define_class!` (`winit-uikit/src/view.rs:41`); no app delegate at all: "We intentionally override neither the application nor the delegate" (`event_loop.rs:323`) | registered by `objc_allocateClassPair` (objc2 `runtime/define.rs:200`) in a static constructor (`define_class/mod.rs:676`) | Rust's types; encodings "When `debug_assertions` are enabled" (`msg_send/mod.rs:262`), and for a method the class adds, "there are no safe-guards here" (`define_class/mod.rs:261`) |
  | zig-objc (Zig) | runtime calls, one cast per signature (`msg_send.zig:36`) | `allocateClassPair`, `addMethod` (`class.zig:107`) | none: "Otherwise, we trust the caller" (`msg_send.zig:26`) |
  | Odin | the compiler emits the registration in a startup procedure (`llvm_backend.cpp:1975`, `:2174`, `:2205`) | `@(objc_implement)` (`vendor/darwin/README.md:116`) | the compiler, against bindings "generated from the SDK headers" (`README.md:3`) |
  | .NET for iOS (C#) | on a device, generated Objective-C compiled in (`managed-static`, `Xamarin.Shared.Sdk.targets:637`); runtime registration only on the simulator, which "has a slower startup, but a faster build time" (Xamarin's architecture page, 2017) | `[Register]` on a class deriving `NSObject` | the compiler, against bindings |
  | Kotlin/Native | class data emitted at compile time (`KotlinObjCClassInfoGenerator.kt:114`), registered at run time (`ObjCInterop.mm:234`) | `final class X : UIViewController` | the compiler, against cinterop's declarations |

  The C-family libraries compile Objective-C. The languages that do not each check a send another way: a compiler
  reading bindings generated from Apple's headers (Odin, .NET, Kotlin), or a type system with encodings checked in
  debug builds (objc2). The one that does neither, zig-objc, trusts the caller, and runtime calls from kama's C would be
  that one. Apple: the send functions "must be cast to an appropriate function pointer type before being called"
  (objc4 `runtime/message.h:52`); `objc_msgSend_stret` is `OBJC_ARM64_UNAVAILABLE` (`:121`) and exists on the x86_64
  simulator (`objc-msg-simulator-x86_64.s:906`), where objc2, zig-objc and Odin each pick it by size (over 16 bytes;
  zig-objc: "I have no idea", `msg_send.zig:123`). No Apple statement was found on making classes at run time in a
  shipped app: `objc_allocateClassPair` is public API, and the Review Guidelines ask only for public APIs (2.5.1).

  *The kama example.* Nothing changes for a program: decision 4's `run(app:, pace:)` on iOS reaches the glue, and the
  glue is std's, as Android's NDK calls are std's inside `kama_app.h`. What a reader of std sees:

  ```
  include/kama_app.h            the loop, Pace, the waker: C, every host (iOS's arm calls the three functions below)
  include/kama_app_ios.swift    UIKit's half: the delegates, the display link, the layer's view (about 130 lines, estimated)
      @c(kama__ios_main)     func main(_ host: UnsafeMutablePointer<kama__app_host>) -> Int32   // UIApplicationMain
      @c(kama__ios_set_link) func setLink(_ pace: Int32, _ hz: Float)   // EveryRefresh, AtMost, OnDemand
      @c(kama__ios_wake)     func wake()                                // any thread: unpause the link
  ```

  And a package that sells a level, which no `.m` file can write today:

  ```
  store/kama.json        "csources": ["src/store.swift"]
  store/src/store.h      void store_purchase(const char* id, void (*done)(int32_t status));
  store/src/store.swift  import StoreKit
                         @c(store_purchase) func purchase(_ id: UnsafePointer<CChar>, _ done: @convention(c) (Int32) -> Void) { … }
  store/src/store.kama   extern "store.h";
                         extern fn void store_purchase(UnsafeConstPtr<cchar> id, PurchaseDone done);   // a C function, as any
  ```

  A build for `aarch64-ios17.0-none` that imports `std::app` compiles `kama_app_ios.swift` with `swiftc
  -parse-as-library -swift-version 6`, its C declarations through `-import-objc-header`, and links UIKit, QuartzCore and
  Metal; the Swift runtime comes in by the object's own autolink entries (P14). Any other build compiles nothing more.
  - **6a. std's glue is Swift, in one file std ships beside its headers.** `swiftc` checks every message against
    Apple's SDK, ARC manages the objects, Swift 6's isolation checking holds UIKit's main-thread rule at compile time
    (the one cross-thread entry, `wake`, says `nonisolated`), and it is the one language that reaches every row of the
    table above, so std's iOS glue and a package's are written alike. *Sacrifice:* a second compiler in an iOS build
    that imports `std::app` (Xcode ships it, and the build needs Xcode already); 251 ms a compile against
    Objective-C's 41 (P14, once per build of the glue); 24 KB more executable (84,400 bytes against 60,112); and a
    language that changes faster than Objective-C, whose next language mode may ask for edits (the file pins
    `-swift-version 6`). *The other answers, with theirs:* (B) Objective-C (the first brief's answer: sokol, SDL,
    gomobile and Godot's 21 `.mm` files): the clang kama already runs, the fastest compile, a C superset that reads
    `kama_app.h` as written; but two languages for kama's Apple glue once a package needs StoreKit, and std's glue
    cannot take a Swift-only API (a visionOS full space is SwiftUI's `ImmersiveSpace`; SDL writes Swift for visionOS,
    and Godot's entry is now SwiftUI) without a rewrite. (C) the same Objective-C inside `kama_app.h`, and the generated C compiled as
    Objective-C on iOS (sokol's rule): no second file, but every translation unit of an iOS program becomes
    Objective-C with UIKit in scope, and P13 found the first header-order failure in kama's own runtime at once. (D)
    runtime calls from C inside `kama_app.h` (winit's and .NET's dynamic registrar's route, from their languages): one
    language and the smallest binary, but no check on any message, numbers for every constant, a struct return chosen
    by hand per architecture, protocols that do not exist at run time, and no Swift-only API at all. (E) the calls
    written in kama: over one C wrapper per signature (every sacrifice of (D) plus the wrappers), or Odin's route,
    bindings generated from Apple's headers (a generator and new surface, 6d), which reaches Objective-C's APIs and
    still none of Swift's.
  - **6b. The boundary is C, and small.** The glue knows nothing of kama: it calls `kama_app.h`'s functions for a
    tick, a lifecycle event and the pass of decision 5, and exports its three with `@c`. Decision 4c's mapping (a
    scene's states onto `Lifecycle`) lives in the glue, as Android's mapping lives in its arm.
  - **6c. A program that does not import `std::app` compiles no Swift.** The driver adds the file to an iOS build only
    when the program declares `kama_app.h`, which is when the emitter includes that header today
    (`externsHeader("kama_app.h")`, `kama.cemit.cpp`). So the simulator and device legs' plain programs stay C.
  - **6d. Objective-C or Swift written in kama (E) is a surface item, so it takes a verdict here: genuinely optional,
    ruled.** A `.swift` file with `@c` functions (6e) reaches every Apple API, and `swiftc` checks it; kama binds
    the result as it binds any C function. None of the four toolchains above imports Swift directly either: each
    reaches Swift through a C or Objective-C face. Odin's route would reach Objective-C's APIs and leave the Swift file
    in place for StoreKit. The boundary of 6b keeps the door open: if it is ever scheduled, it replaces one file behind
    three functions. *The other verdict, scheduled:* a generator over Apple's headers and new surface, for what a short
    Swift file already says. Not a non-goal, since Odin and Kotlin show the Objective-C half can be done well.
  - **6e. A package's `csources` may name a `.swift` file on an Apple target: scheduled and ruled; built `0.9.970`.** The driver reads
    a `csources` entry's language from its extension (`csourceLang`) and refuses `.swift` today, so a kama program
    cannot sell anything on iOS: StoreKit's purchase API is Swift's alone, and the one it replaced is "No longer
    supported" from iOS 18.0. The entry compiles with the target's `swiftc` (`xcrun` on Apple), `-parse-as-library
    -swift-version 6`, into the same build as a `.m`, and its `@c` functions are bound as C. `.m` and `.mm` stay, for
    the C-family libraries a package vendors (GLFW's Cocoa backend is `.m`). On a target that is not Apple's, a
    `.swift` entry is refused by name: genuinely optional there, since no API outside Apple's is reachable only from
    Swift. *Sacrifice:* a second compiler the driver drives, with its own flags and module cache (under `out/`, as
    every artifact is). *The other verdict:* none that ships a purchase; a prebuilt `.a` through `ldflags` works and
    leaves the Swift outside kama's build, unchecked by it and rebuilt by hand.
  - *GOALS.* #4, one way: one language for the Apple glue kama writes, std's and a package's, and it is the one that
    reaches every Apple API; `.m` stays for code a package vendors. #5, explicit: the file is in `include/` beside the
    header that calls it, the boundary is three named `@c` functions, and a package's Swift is a `csources` entry like
    any other. #1, library in kama: the decisions (the pace, the mapping, the wake) are std's; only the calls into
    UIKit are Swift, as the calls into the NDK are C. Parity or better: P14 measured the same frame rate; the costs are
    a quarter second of compile and 24 KB, stated above. *Production:* Swift is the language Apple adds APIs in, the
    one .NET, Kotlin, Rust and Flutter each write for the APIs only it reaches, and the one SDL (for visionOS) and Godot
    (for its entry) now write beside their Objective-C.
  - *Size S–M:* the glue and its three functions (built with decision 4's arm); the driver's rule (compile it with
    `swiftc` and link its frameworks, for an iOS build that imports `std::app`); `.swift` in `csources` (6e) with a
    fixture package on the simulator leg and an xfail for a `.swift` entry on Linux; SPEC, `packages.md` and
    `targets.md`.
  - **6e built `0.9.970`.** `csourceLang` reads `.swift`; a package's `.swift` entries are one module, compiled in one
    `xcrun --sdk <sdk> swiftc -parse-as-library -swift-version 6 -wmo -c` (`-O` in release, `-Onone -g` otherwise),
    named after the package, its SDK modules cached in `.kama-cache/swift-modules` beside the output, its object in the
    build cache like a C entry's (a whole-module swiftc writes `<dir>/<module>.d`, which the stamp reads: a warm build
    of the fixture takes 0.11 s and compiles no Swift, an edit 0.26 s). `-target` is the C's: iOS's triple, or on
    macOS `$MACOSX_DEPLOYMENT_TARGET` or the OS's major version, since swiftc does not read the variable (measured:
    its object stayed at 26.0 under `MACOSX_DEPLOYMENT_TARGET=14.0`, which the link would warn of). No link flag: the
    object's autolink entries name the OS's runtime, which Apple's linker reads (macOS and the simulator, measured).
    Refused by name off Apple, at the gate filter, so `kama check` says it too. Fixture `csources_swift.d` (two Swift
    files, one calling the other, gated `DARWIN`, beside a `!DARWIN` C file answering the same calls; run on the Mac
    and, by hand, on the simulator, where no leg exists yet: decision 11), xfail `csources_swift_off_apple`. Its
    documentation is in `targets.md`, *`csources`*, where every other language's is; `packages.md` names none.
    *Scheduled with decision 4's arm, which needs it first:* a Swift file calling C by name (std's glue calls
    `kama_app.h`'s tick, lifecycle and pass), through `-import-objc-header` or a module map over the package's
    headers, decided there for std's glue and a package's alike. A callback handed in (`@convention(c)`) needs
    neither, and works today. *(2026-11-26: decision 4's arm took callbacks handed in (`0.9.1036`), so calling C by
    name is a package's question alone, KR-452.)*

- **P15 to P22, run 2026-11-22 (kama `0.9.1026`, Xcode 27.2, the iOS 27.2 simulator): what decisions 7 to 11 rest
  on.** The maintainer took 9 (signing and export) and 10 (`kama run`) into the batch, since 8 needs the first and 11's
  app fixtures the second; and ruled that what only an upload proves is marked unprobed and left to the TestFlight step.
  - **P15, the plist: Xcode's generated keys are a closed list of 96, and every other key is dropped without a word.**
    `GENERATE_INFOPLIST_FILE` builds the plist from `INFOPLIST_KEY_*` settings, and Xcode 27.2 knows exactly 96 of them
    (`CoreBuildSystem.xcspec`). `INFOPLIST_KEY_CADisableMinimumFrameDurationOnPhone = YES` and an invented key both built
    with exit 0 and reached no plist; the log listed them among the command line's settings and said nothing more. The
    scene manifest is a switch, not a value: `INFOPLIST_KEY_UIApplicationSceneManifest_Generation` writes
    `UIApplicationSupportsMultipleScenes = true`, which decision 4f rules out, and `UILaunchScreen_Generation` an empty
    dictionary. A partial `INFOPLIST_FILE` merges with generation, and where both give a key the build setting wins in
    silence (`CFBundleDisplayName`). With generation off and a complete plist, Xcode keeps every key of the file as
    written and adds the build environment's twelve: `BuildMachineOSBuild`, `CFBundleSupportedPlatforms`, `DTCompiler`,
    `DTPlatformBuild`, `DTPlatformName`, `DTPlatformVersion`, `DTSDKBuild`, `DTSDKName`, `DTXcode`, `DTXcodeBuild`,
    `MinimumOSVersion` (from `IPHONEOS_DEPLOYMENT_TARGET`) and `UIDeviceFamily` (from `TARGETED_DEVICE_FAMILY`).
  - **P16, required-reason APIs: a program that reads a file's metadata through std imports `stat`, `lstat` and
    `fstat`.** Apple names five categories of required-reason API, and "Starting May 1, 2024, apps that don't describe
    their use of required reason API in their privacy manifest file aren't accepted by App Store Connect"
    (developer.apple.com, *Describing use of required reason API*, read through its DocC JSON). `nm -u` on seven fixtures
    built for `aarch64-ios17.0-none`: `fs_metadata_identity` and `fs_tempdir` import `stat`, `lstat` and `fstat`, the
    file-timestamp category; `fs_readdir` and `fs_streams` none; `time_basic`, `time_boot_clock` and `app_loop` import
    `clock_gettime_nsec_np`, which Apple's list does not name (its boot-time entries are `mach_absolute_time` and
    `systemUptime`), and nothing imports `mach_absolute_time`. `statfs` is the Linux watcher's alone. A reason is the
    developer's statement of what the app does: `C617.1` covers "the timestamps, size, or other metadata of files inside
    the app container", `3B52.1` files "that the user specifically granted access to", so one `stat` takes a different
    code in a different app. *Unprobed:* App Store Connect's verdict on any of it, `clock_gettime_nsec_np` included.
  - **P17, the icon, in either of Apple's two forms.** One opaque 1024-px PNG in a single-size `AppIcon` set becomes
    `Assets.car`, the 60- and 76-point fallbacks and `CFBundleIcons`, and the simulator's home screen shows it under the
    display name. Icon Composer's `.icon` (Xcode 26 on: the layered icon, Apple's current form) is a folder with an
    `icon.json`. A hand-written one of one layer rendered through Xcode's `ictool` with the glass treatment, and given to
    the project as a resource in place of the catalog (`ASSETCATALOG_COMPILER_APPICON_NAME` naming it), it built the same
    outputs.
  - **P18, the project: kama can write it, 29 lines, the same bytes every time.** A generator (a script, for the probe)
    wrote `project.pbxproj` with every object's id a hash of its role, so a rerun had the same SHA-1; kama's complete
    plist; the icon; `PrivacyInfo.xcprivacy` as a resource. `xcodebuild -scheme` needs no scheme file. The simulator
    build took 3.4 s cold and 1.3 s warm with `-derivedDataPath` inside the output directory; Xcode still keeps its
    compilation and SDK caches under `/var/folders/…/com.apple.DeveloperTools/27.2-27B52/`, as clang keeps its module
    cache. `ALWAYS_SEARCH_USER_PATHS = NO` silences its one warning. Weighed against it: a Swift package app
    (`Package.swift` with `.iOSApplication`, Swift Playgrounds' format) opens under `xcodebuild`, which lists no platform
    for its scheme, and its build fails in actool on the format's own placeholder icon; XcodeGen is a tool from outside
    Apple, to install.
  - **P19, a target with no sources links nothing, and says nothing.** With decision 6's Swift glue in kama's static
    library (through 6e) and `main` there too, the target has no source of its own. Xcode then runs no link step, writes
    an `.app` with no executable, passes its own `Validate`, and exits 0. The library in the Frameworks phase changes
    nothing. One source does: an empty C file gives a link, `main` comes from the archive, and the Swift runtime from
    the object's autolink entries, with no Swift in the target.
  - **P20, archive and export from the generated project.** Manual signing with the team and profile given:
    `xcodebuild archive` 9.5 s, `-exportArchive` (method `debugging`) 1.8 s, a 30,699-byte development `.ipa` whose chain
    runs to Apple Root CA, with Xcode's `DT*`, `LC_BUILD_VERSION` platform 2, minimum 17.0, SDK 27.2, and
    `PrivacyInfo.xcprivacy` at the bundle's root. With no account in Xcode, `CODE_SIGN_STYLE = Automatic` is refused
    ("Automatic signing is disabled and unable to generate a profile. To enable automatic signing, pass
    -allowProvisioningUpdates"), and Manual with no profile named is refused ("requires a provisioning profile"). A Game
    Center entitlement under the wildcard profile is refused by name: "Provisioning profile "Cosmic Canopy Development"
    doesn't include the com.apple.developer.game-center entitlement".
  - **P21, an app's exit status.** The P19 app, which exits 42 after 120 frames, under `simctl launch --console` and
    `--console-pty`: its stdout comes through, the command returns when the app ends, and the command's status is 0
    either way, as `devicectl`'s was on the iPad (P6). Under `simctl spawn` of the app's executable `UIApplicationMain`
    starts and no scene ever connects, so an app cannot run as a plain fixture does. The simulator does keep a record:
    runningboardd logs `termination reported by launchd (0, 0, 10752)`, the raw wait status (10752 is 42 × 256), in text
    Apple does not document. A status the app writes into its own `tmp/` is read back on the Mac
    (`simctl get_app_container … data`): `42`.
  - **P22, the corpus on a simulator of its own.** A simulator made for the run (`simctl create`, booted in 33 s, deleted
    after); every fixture built for `aarch64-ios17.0-simulator` and run under `simctl spawn`, six at a time on the M4.
    1,262 pass in 286 s (1,301 s of builds and 331 s of runs, summed). 25 are refused for want of `CHILD_PROCESSES`, read
    from the refusal (decision 3d); 7, the `fs_watch_*` fixtures, for want of `FILE_WATCH` (iOS has no FSEvents, and
    KR-393 leaves the watcher on iOS to this row); 8 are the browser transports. Three fail, the three decision 3d names:
    `process_home` and `net_unix_peer` (the simulator's user database) and `archive_tar_extract` (its view of case). The
    first install on a fresh simulator took 25 s, the next 1.5 s.
  - **CI's images (actions/runner-images, read 2026-11-22).** `macos-26` (arm64, image 20261117) has Xcode 26.0.1 to
    26.6, 26.6 the default, and iOS simulators 26.2, 26.4 and 26.5. `xcode-27` (macOS 27.0.1, image 20261104) has Xcode
    27.0, 27.1 (the default) and 27.2 (27B52, this Mac's), and iOS 27.2's simulators, an iPhone 17 among them. Both run on
    the same runner, 3 M1 cores and 7 GB, billed as macOS at $0.062 a minute, ten times Linux's x64 rate.

  *What others do* (MAUI, Tauri, Godot and Flutter read 2026-11-22; gomobile and cargo-mobile2 from the sources of
  2026-11-10 above; Unity, Kotlin and Bevy check a project in).

  | | the plist | the privacy manifest | the icon | the project | signing |
  |---|---|---|---|---|---|
  | Xcode's template (Swift) | generated from `INFOPLIST_KEY_*`, 96 keys (P15) | the developer's file | an asset catalog or an Icon Composer `.icon` | checked in, edited in Xcode | automatic, through the account in Xcode |
  | .NET MAUI | `Platforms/iOS/Info.plist`, checked in | added to every new project with the runtime's own reasons, `C617.1`, `35F9.1`, `E174.1`: "the .NET runtime and Base Class Library (BCL) using required reason APIs that aren't removed regardless of the linker mode" | | none: .NET runs actool, ibtool and codesign itself | |
  | Tauri 2, cargo-mobile2 | generated; `version` "Translates to the bundle's CFBundleShortVersionString property and is used as the default CFBundleVersion" | not in its docs | `tauri icon` writes every size from one PNG, a separate command | XcodeGen, from a `project.yml` template | `developmentTeam` in the config; CI an API key (`APPLE_API_*`) |
  | Godot 4 | a template whose placeholders the export fills | not in its iOS exporter | one PNG per slot, the App Store's at 1024 | a template filled at export | team and profile in the export preset |
  | Flutter | part of the checked-in `ios/Runner` project | not in its deployment docs | "Update the placeholder icons" in Xcode | checked in | in Xcode |
  | gomobile | a template | | | a template `project.pbxproj`, then `xcodebuild` | `-allowProvisioningUpdates DEVELOPMENT_TEAM=…` |
  | kama, Android | the manifest kama writes, or `android.manifest` in its place | | `android.icon`, a resource reference | none: the SDK's tools | `android.keystore` for `--release` |

  *The kama example.* A game for both platforms:

  ```json
  {
    "name": "game",
    "version": "1.2.3",
    "kind": "app",
    "entry": "src/main.kama",
    "app": {
      "id": "com.example.game",
      "label": "Game",
      "orientation": "landscape",
      "android": { "targetSdk": 34 },
      "ios": {
        "team": "ABCDE12345",
        "profiles": { "development": "Game Development" },
        "icon": "ios/Game.icon",
        "plist": "ios/Info.plist",
        "privacy": "ios/PrivacyInfo.xcprivacy"
      }
    },
    "modules": { ".": { "visibility": "internal" } }
  }
  ```

  `kama build kama.json --target aarch64-ios17.0-none` leaves `game.ipa` in `out/aarch64-ios17.0-none/debug/`, beside
  `xcode/`: the project, `kama_app.c`, `libgame.a`, the plist and Xcode's derived data. The plist kama writes, one element
  a line in the file, before the keys of `ios/Info.plist` (an `NSCameraUsageDescription`, an
  `ITSAppUsesNonExemptEncryption`) and Xcode's twelve:

  ```xml
  <key>CADisableMinimumFrameDurationOnPhone</key><true/>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleDisplayName</key><string>Game</string>
  <key>CFBundleExecutable</key><string>game</string>
  <key>CFBundleIdentifier</key><string>com.example.game</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>game</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.2.3</string>
  <key>CFBundleVersion</key><string>1.2.3</string>
  <key>LSRequiresIPhoneOS</key><true/>
  <key>UIApplicationSceneManifest</key><dict><key>UIApplicationSupportsMultipleScenes</key><false/></dict>
  <key>UILaunchScreen</key><dict/>
  <key>UISupportedInterfaceOrientations</key><array><string>UIInterfaceOrientationLandscapeLeft</string><string>UIInterfaceOrientationLandscapeRight</string></array>
  ```

  and the target's settings in the project, for a debug build:

  ```
  ALWAYS_SEARCH_USER_PATHS = NO; ASSETCATALOG_COMPILER_APPICON_NAME = Game; CODE_SIGN_IDENTITY = "Apple Development";
  CODE_SIGN_STYLE = Manual; DEVELOPMENT_TEAM = ABCDE12345; GENERATE_INFOPLIST_FILE = NO; INFOPLIST_FILE = Info.plist;
  IPHONEOS_DEPLOYMENT_TARGET = 17.0; LIBRARY_SEARCH_PATHS = "$(PROJECT_DIR)"; OTHER_LDFLAGS = "-lgame";
  PRODUCT_BUNDLE_IDENTIFIER = com.example.game; PRODUCT_NAME = game; PROVISIONING_PROFILE_SPECIFIER = "Game Development";
  SDKROOT = iphoneos; TARGETED_DEVICE_FAMILY = "1,2";
  ```
- **Decision 7, briefed 2026-11-22 and ruled as recommended 2026-11-24: the app's plist, icon, privacy manifest and entitlements.**
  - **7a. kama writes the whole `Info.plist`, with Xcode's generation off, and Xcode adds only its twelve.** Every key
    comes from `kama.json`: the id from `app.id`, the display name from `app.label`, `CFBundleName` and
    `CFBundleExecutable` from `name`, both versions from `version` (one upload per version, the rule Android's derived
    version code already holds), the minimum from the triple (decision 2), the families from `ios.devices` (7b), the
    orientations from `app.orientation` (7c), one scene (4f), an empty `UILaunchScreen` (no storyboard), and
    `CADisableMinimumFrameDurationOnPhone`. *Why not Xcode's generation, Apple's own default:* it reaches 96 keys and drops
    the rest without a word, and cannot say one scene (P15). *Why the frame-duration key always:* `Pace` is a value `run`
    takes at run time, so the build cannot know it; the key only lets an iPhone's ProMotion display go above 60 Hz, and
    the rate stays what the display link asks for (`Pace::AtMost`, `OnDemand`), so an app at 60 Hz or less is unchanged
    (Apple's documentation; unprobed, since no ProMotion iPhone is here and the simulator does not model one).
    `UIRequiredDeviceCapabilities` is left out: every device iOS 17 runs on is arm64 with Metal, so it would restate the
    minimum. *Sacrifice:* kama follows Apple's keys itself, and a key Apple adds reaches an app through 7d until kama
    derives it.
  - **7b. `ios.devices`, `["iphone", "ipad"]` by default**, is `TARGETED_DEVICE_FAMILY`. An app that lays out for one
    names it; an iPhone app still runs on an iPad in Apple's compatibility mode.
  - **7c. `app.orientation`, shared with Android: `"any"` (the default), `"portrait"` or `"landscape"`.** On iOS it
    writes `UISupportedInterfaceOrientations`: Apple's template defaults for `"any"` (all four on an iPad, all but upside
    down on an iPhone), left and right for `"landscape"`, portrait (and upside down on an iPad) for `"portrait"`. On
    Android it writes `android:screenOrientation` (`unspecified`, `sensorLandscape`, `sensorPortrait`), which a `vr` app
    already sets to landscape, so `vr` with `"portrait"` is refused. It sits beside `id`, `label` and `version`: which
    way a game is held is a fact about the game. *Unprobed:* the App Store's rules for an iPad app that does not rotate
    (once ITMS-90474 without `UIRequiresFullScreen`, a key iPadOS 26's windowing is reported to retire).
  - **7d. `ios.plist` names a plist of the app's own whose keys are added to kama's; a key kama derives is refused there,
    naming the `kama.json` key that sets it.** This is where an app says what only it can: a usage description's text,
    `ITSAppUsesNonExemptEncryption` (a legal statement about its cryptography, so never defaulted),
    `GCSupportsControllerUserInteraction`, a key Apple adds. *Why a file:* a plist has types JSON lacks (a date, data),
    and Xcode edits one. *Why added to kama's, where `android.manifest` replaces Android's:* a plist's top level is one
    flat dictionary, so adding keys is exact, where a manifest nests (an activity holds its intent filters) and merging
    one needs Android's merger. The refusal is P15's lesson: where Xcode lets one source win over another in silence,
    kama names the one place. *Options, with theirs:* (B) an object in `kama.json`, which cannot hold a date or data;
    (C) the app's plist replaces kama's whole, checked where it must agree, and restates every key kama derives.
  - **7e. `ios.icon` names the icon as iOS takes it: an Icon Composer `.icon`, or a 1024-px PNG without alpha, anything
    else refused (its size and colour type read from the PNG's header).** `android.icon` stays Android's. *Why no one
    `app.icon` for both:* the platforms' current icons share no format. Android's is an adaptive icon (two layers and the
    launcher's mask, a resource), Apple's a layered `.icon`. One PNG for both makes kama an image converter writing
    Android's five densities, and gives up both layered forms; Tauri does it as a separate command, not in its build.
    *Unprobed:* the App Store's refusal of an icon with alpha (ITMS-90717) and of an upload with none.
  - **7f. The privacy manifest: `ios.privacy` names the app's `PrivacyInfo.xcprivacy`, Apple's format, copied to the
    bundle's root as it stands; a `--release` build is refused when the program imports a required-reason API whose
    category the file gives no reason for.** kama reads the categories from what the program links (the static
    library's undefined symbols, so a package's C counts), and the refusal names the category, the symbol, the module
    that brings it, and Apple's codes for it (`C617.1`, `DDA9.1`, `3B52.1` for a file's timestamp). The reason is the
    developer's to give: it attests to a use, and P16 shows one `stat` serving two uses. MAUI's shape is a file in the
    project carrying the runtime's own reasons; kama adds the check that MAUI leaves to App Store Connect. A debug build
    copies the file when there is one and checks nothing, as a debug APK needs no keystore. *Sacrifice:* a debug build
    passes what `--release` refuses. *Option, with its:* refuse on every build, so the first simulator run of a program
    that reads a file's metadata needs the file.
  - **7g. Entitlements, and what a library needs.** `ios.entitlements` names the app's `.entitlements` file
    (`CODE_SIGN_ENTITLEMENTS`). A library states in its own `app.ios.requires` the plist and entitlement keys its API
    needs (`NSCameraUsageDescription`, `com.apple.developer.game-center`), and an app that reaches it without them is
    refused, naming the library and the key, before Xcode's run. The value is the app's (a usage description is its own
    sentence, an iCloud container its own id), so a library requires a key and never supplies one, where Android's
    permissions merge because a permission has no value. Whether the profile allows an entitlement stays Xcode's
    check, whose message names it (P20).
  - *GOALS.* #4: one plist, one place per key, a collision refused rather than settled in silence. #5: every legal
    statement (encryption, privacy reasons, entitlements) is written by the app, none defaulted; greppable, each key has
    one source. *Practice:* the manifest kama writes for Android with `android.manifest` and `android.res` for the rest,
    `android.permissions` stated by a library, and the `--release` refusal without `android.keystore`. *Production:*
    Apple's template writes the plist from settings, and P15 shows why kama cannot.
  - *Size M:* `orientation`, `ios.devices`, `ios.icon`, `ios.plist`, `ios.privacy`, `ios.entitlements` and a library's
    `ios.requires`; the plist writer; the PNG check; the symbol scan; Android's `screenOrientation`; an xfail per
    refusal; `targets.md`.
- **Decision 8, briefed 2026-11-22 and ruled as recommended 2026-11-24: kama writes the Xcode project into the build's output, on every build.**
  - **8a. The generator.** A `kind: "app"` project built for an iOS triple writes `out/<triple>/<profile>/xcode/`:
    `<name>.xcodeproj/project.pbxproj` (one application target, its object ids hashed from their roles so a rerun is
    the same bytes and a warm `xcodebuild` has nothing to do), `kama_app.c` (one comment saying why it is there: P19), the
    program as `lib<name>.a` (`OUTPUT=STATIC`, decision 6's Swift inside), the plist (7a), and the resources: the icon
    (7e), the privacy manifest (7f), and `assets` as a folder at the bundle's root, which is beside the executable, where
    std's native arm looks (to confirm when built). Every setting comes from `kama.json` and the triple, and
    `-derivedDataPath` keeps Xcode's build under `out/`. *Sacrifice:* nobody opens the project to change it; what an app
    needs beyond `kama.json` is a file it names (7d, 7g).
  - **8b. Never checked in.** A project the developer keeps (Flutter, Kotlin, Bevy, .NET's `Platforms/iOS`) states the
    version, the id and the minimum a second time, and the two drift. gomobile, Godot and cargo-mobile2 generate theirs,
    as kama makes an APK from `kama.json` with no Gradle project. *What this leaves out:* a second target, such as an app
    extension (a widget, a notification service), an App Clip or a Watch app, each with code of its own. None is
    modelled; it is a decision of its own (16) when an app needs one.
  - **8c. kama writes the file, with no tool between.** XcodeGen (cargo-mobile2) comes from outside Apple and has to be
    installed, and kama runs the platform's own tools; a Swift package app is Playgrounds' format, whose default
    `xcodebuild` cannot build (P18). The file is the form Xcode 14 and later read (`objectVersion = 56`).
  - **8d. The cost:** `xcodebuild` on every build of an iOS app, 1.3 s warm and 3.4 s cold for the simulator (P18), on
    top of kama's own. An executable for `simctl spawn` (`OUTPUT=EXE`, or a project that is not an app) skips it, as
    `OUTPUT=EXE` skips the APK.
  - *GOALS.* #4: `kama.json` is the one source. #5: the project is an output, so it never shows in `git status`.
    *Practice:* the APK driven from the manifest through `aapt2`, `d8` and `apksigner`; the build's cache under `out/`.
    *Production:* Apple's upload checks read what `xcodebuild` writes (`DT*`, P8, P20), which is why kama drives it
    (2026-11-05).
  - *Size M:* the pbxproj writer, the output's layout, driving `xcodebuild` with its errors passed through, both SDKs,
    `targets.md`.
- **Decision 9, briefed 2026-11-22 and ruled as recommended 2026-11-24: signing and export.**
  - **9a. What a build makes.** For the simulator, an `.app` signed ad hoc, as Xcode signs one (`CODE_SIGN_IDENTITY =
    -`, so an entitlement applies there too; P18 built unsigned, to confirm when built). For a device, a debug build is
    a development `.ipa` (archive, then `-exportArchive` with method `debugging`: P20), and `--release` an App Store
    `.ipa` (method `app-store-connect`, the Apple Distribution identity), as a debug APK and a `--release` one differ.
    Uploading stays outside kama, as an AAB's does. *Unprobed:* the distribution half, which waits for a Distribution
    certificate (the TestFlight step).
  - **9b. `ios.team` is required for a device build**, and its absence refused by name; the simulator needs none. A Team
    ID is public: every signed app carries it.
  - **9c. `ios.profiles` names the profiles (`"development"`, `"distribution"`), and signing is then manual; where the
    build's profile is not named, signing is automatic, with `-allowProvisioningUpdates` and an account: an App Store
    Connect API key from `$KAMA_ASC_KEY_PATH`, `$KAMA_ASC_KEY_ID` and `$KAMA_ASC_ISSUER_ID`, never from `kama.json`, as
    Android's keystore passwords are not, or else the account in Xcode.** P20: with no account, automatic is refused and
    manual needs a profile named. So a desk without an account names its profile, and CI, which can hold a key, names
    none. *Rejected:* kama choosing among the installed profiles one whose App ID matches, as Xcode does with an account;
    two can match `com.example.*`, and the choice would be implicit. *Unprobed:* the API key (none made; above, why).
  - *Size S–M:* the signing settings, export with its options plist, the variables, xfails for a missing team.
- **Decision 10, briefed 2026-11-22 and ruled as recommended 2026-11-24: `kama run` on the simulator and a device.**
  - **10a. Which one.** `--target aarch64-ios17.0-simulator` runs on the booted simulator, `aarch64-ios17.0-none` on
    the connected device, and `--device <udid or name>` picks one of several; with none, the run is refused, naming
    `xcrun simctl boot` or the cable. That is Android's rule (`--device`, else the one attached), with no variable,
    since `simctl` has none.
  - **10b. Install and launch:** `simctl install`, then `simctl launch --console-pty --terminate-running-process` (P21),
    whose output is the program's and which returns when the app ends; on a device, `devicectl device install app` and
    `device process launch --console` (P6). A locked device is refused with Apple's reason.
  - **10c. The status: `kama run` names a file in the app's `tmp/` in `KAMA_EXIT_STATUS_FILE` (through `SIMCTL_CHILD_`,
    or devicectl's `--environment-variables`), the runtime writes the status there when `main` returns or `quit` runs,
    and `kama run` reads it back from the app's container and exits with it.** Neither launcher reports the status (P6,
    P21). Android's `kama run` reads the OS's own record (`ApplicationExitInfo`), which iOS keeps only as undocumented
    log text on the simulator and nowhere reachable on a device (P21). The file came back as `42` from the simulator; a
    device's comes back through `devicectl device copy from` (unprobed). An app that wrote none (a signal, a crash) is
    reported so, naming where its crash report is, and the run exits 1. Only `kama run` sets the variable, so a shipped
    app writes nothing. *Option, with its sacrifice:* read runningboardd's line, which also carries a signal's number,
    on the simulator only, in text Apple may change in any release.
  - *Size M:* both launchers, the device's choice, the runtime's write, xfails for none and for several.
- **Decision 11, briefed 2026-11-22 and ruled as recommended 2026-11-24: the simulator leg.**
  - **11a. `./dev test ios`, on the Mac, outside the container.** The leg makes a simulator for the run (the newest
    runtime's iPhone 17, named for the run, deleted after), so it never touches a developer's own. Plain fixtures run
    as P22 ran them, under `simctl spawn` with the harness's environment as `SIMCTL_CHILD_`; app fixtures (`app_*.d`,
    `run` under `UIApplicationMain`) through `kama run` (decision 10), as Android's leg runs them. `./dev matrix` runs it
    on a Mac with Xcode.
  - **11b. Skips, each with its reason:** a build refused for want of a capability the target lacks (`CHILD_PROCESSES`,
    25; `FILE_WATCH`, 7) is read from the refusal, decision 3d's rule widened from one flag to every derived capability;
    the browser transports as today; and decision 3d's three by name, the simulator's own (P22).
  - **11c. CI: a job on `macos-26` with its default Xcode, 26.6, and the iOS 26.5 simulator, the oldest Xcode an
    upload may be built with (the iOS 26 SDK, since 2026-04-28), while this Mac builds with the newest.** That is the
    shape of Linux's release, built on 24.04 for its glibc. It is also where decision 6's glue first meets an older
    Swift, which no machine here has. *Option:* the `xcode-27` image, the Xcode this Mac has, which tests nothing this
    Mac does not. *Cost, estimated and not measured:* P22's 1,301 s of builds and 331 s of runs on three M1 cores is
    about a quarter of an hour, about $1 a run at $0.062 a minute, in a job of its own beside the others.
  - **11d. The device leg stays the maintainer's,** by hand through `kama run` on the iPad. The minimum, iOS 17.0, is
    linked against and run nowhere (CI's simulators are 26 and 27, the iPad 26.4.1); an iOS 17 runtime is a download
    of gigabytes, left out.
  - *Size M:* the leg in `run_tests.sh` beside Android's, `./dev test ios`, the CI job.
- **Decisions 7 to 11 built `0.9.1030` (2026-11-24, Xcode 27.2).** As ruled; what the build measured, and where it went
  past a brief:
  - *8.* The project and the bundle came out as P18 and P19 said. A rebuild writes the project with the same bytes, and
    a warm build of the simulator's app took 2 s in all. One finding: Xcode keeps a resource the project no longer
    names, in its intermediates and in the bundle. An icon changed from a PNG to a `.icon` kept the PNG's
    `AppIcon60x60@2x.png` (removing the built products alone did not clear it). So a changed project removes
    `DerivedData/Build`; its module caches stay.
  - *9.* An ad hoc simulator build needs no team (`Signature=adhoc`, `TeamIdentifier=not set`). A device's debug
    `.ipa` signed with the profile on this Mac in 6 s, its chain running to Apple Root CA. Automatic signing with no
    account fails with Xcode's own "No Accounts" and "No profiles", and kama adds what made the build automatic and how
    to name a profile. `kama run --release` for a device is refused: an App Store build installs only through TestFlight
    or the store.
  - *10.* iOS gives an app `TMPDIR`, its container's `tmp/`, so the runtime writes the status there under the name
    `KAMA_EXIT_STATUS_FILE` gives (measured on the simulator). `kama run` read back 42 from an app that called `quit`,
    and 7 from one whose `main` returned it. An app whose glue calls libc's `exit` itself leaves none and is reported so.
    Two details of the simulator's console: simctl's own `<id>: <pid>` line arrives after the app's output, and a pty
    ends each line with `\r\n`; the run drops the one and strips the other. When an app ends at once, simctl can lose
    the race for its process and report a failed launch, last (once in four runs). The report is held, and shown only
    when the app left no status. A device's run installs the archive's `.app`, as P6 installed one; `devicectl` with an
    `.ipa` is unprobed.
  - *7f.* A `--release` build compiles the program's kama code as one object (`lib<name>.o`). The archive then cannot
    say which module imports `stat`, and std reaches it through `kama_os.h`, not an `extern fn` of its own. So the
    refusal names the module where the link keeps one, a package's C or Swift object, and otherwise says "which the
    program imports". Naming std's modules would take a table of which runtime functions call which API, and it would
    drift.
  - *11.* A simulator has a runtime per device too: this Mac has iOS 27.2 for every device and an iOS 27.2 made for
    the "iPhone Duo" alone, which refuses an iPhone 17. The leg takes the newest version, and of two the runtime with
    more device types. `simctl spawn` starts every child in the simulator's data directory, not the caller's, so
    parallel fixtures writing relative paths would share it. macOS's `/bin/sh` cannot enter the right one, since a
    protected binary's `exec` drops the `DYLD_` variables a simulator program needs ("DYLD_ROOT_PATH not set"). The leg
    builds `cdexec` for the simulator, five lines of C that `chdir` and `execv`, and starts each fixture through it.
    A trap comes back as 128 plus the signal (134 for an abort), as on POSIX.
  - *Unprobed still.* A device's `kama run`: the iPad was not connected, so `devicectl` install, launch and `copy from`
    with an app of this build, and `TMPDIR` on a device, wait for the maintainer's run by hand (11d). Also the CI job's
    first run on Xcode 26.6, distribution signing, and the API key.
  - *The leg.* 3,338 pass on the iOS 27.2 simulator; 44 skip, each with its reason: 26 for `CHILD_PROCESSES`, 7 for
    `FILE_WATCH`, 8 browser transports, and decision 3d's three. Its single-file phase took 337 s on the M4.
  - *Filed.* KR-445: `std::app::runner` on iOS, which hears `NoRunner` there.
- **Decision 15, briefed 2026-11-26 and ruled as recommended the same day: the watcher on iOS is kqueue's, behind the same `Watcher`, and a
  directory is read again to name what changed in it.** KR-393 leaves iOS to this row. iOS has no FSEvents: `FSEvents.h`
  is in no framework of the iPhoneOS 27.2 SDK. What it has:
  - kqueue's `EVFILT_VNODE`, a filter on one open descriptor, which `DispatchSource.makeFileSystemObjectSource` wraps;
  - `NSFilePresenter`, whose presenters "are not notified about changes made directly using low-level read and write
    calls to the file. Only changes that go through a file coordinator result in notifications", and which Apple says to
    remove in the background, since an active presenter there can deadlock another process;
  - `NSMetadataQuery`, which searches iCloud's containers only.
  - *Who needs one.* An app whose `Documents` the Files app or Finder writes while it runs (`UIFileSharingEnabled`,
    `LSSupportsOpeningDocumentsInPlace`). An app and its extension sharing an App Group's container (decision 16). A game
    reloading the assets a desktop tool copies into its container during development. So it is scheduled, not optional.
  - *The peers* (read 2026-11-26 at their tags):

    | | on iOS | how it names an entry |
    |---|---|---|
    | Rust `notify` 9.0.0 | kqueue (`RecommendedWatcher = KqueueWatcher` for `target_os = "ios"`) | a descriptor per file and directory; a directory is read again and compared with its watches |
    | Go `fsnotify` 1.10.1 | kqueue (`backend_kqueue.go`, built for `darwin`, which GOOS=ios matches) | the same; "watching a directory with five files then that's six file descriptors" |
    | Qt 6.12.1 | kqueue (`QT_PLATFORM_UIKIT`) | none: `directoryChanged(path)` |
    | Dart 3.14.1 | none: `IsSupported()` is `false` under `DART_HOST_OS_IOS` | — (Flutter's `watcher` 1.2.1 polls) |
    | .NET 11 | none: `System.IO.FileSystem.Watcher` builds for `osx`, `maccatalyst` and no iOS | — |

  - **P27, measured 2026-11-26** (`.scratch/d15/p27.c`, on macOS 26 and under `simctl spawn` on an iOS 27.2 simulator
    made for it and deleted after; both say the same, since the simulator runs on the Mac's kernel). Each step, then
    what the watcher's kqueue held:

    | step | the directory's descriptor | the file's descriptor |
    |---|---|---|
    | create `a` | `WRITE` | — |
    | write `a` (truncate and write) | — | `WRITE EXTEND ATTRIB` |
    | append to `a` | — | `WRITE EXTEND` |
    | `chmod a` | — | `ATTRIB` |
    | rename `a` to `b` | `WRITE` | `RENAME` |
    | an editor's save (write `b.tmp`, rename it over `b`) | `WRITE`, `WRITE` | `DELETE` (the old file) |
    | `mkdir d` | `WRITE LINK` | — |
    | create `d/f`, `d` not watched | nothing | — |
    | rename the root | `RENAME` | — |
    | remove the root | `DELETE` | `DELETE` on each |

    - A kqueue in another kqueue is readable when it holds an event, so a watcher's one descriptor sits in the isolate's
      `Poller`.
    - 20,000 `O_EVTONLY` descriptors were held by one process.
    - From a write on another thread to the waiting thread's wake: 79 µs at best on the simulator, 38 µs natively.
    - An app launched on the simulator (a kama app printing `openFileLimit()`, through `kama run`) starts with a soft
      limit of 256 and a hard one of 61,440, the Mac's `kern.maxfilesperproc`. `raiseOpenFileLimit()` reaches 61,440.
      A device's hard limit is unmeasured (`p27-dev` is built for the iPad).
  - **15a. A kqueue per `Watcher`, in the isolate's `Poller`,** as inotify's one descriptor is on Linux, so `next()` parks a
    fiber as a socket's read does. Each watched directory, and each file under a watch, holds an `O_EVTONLY` descriptor:
    one that only listens, and so never keeps a volume from unmounting. *Alternative:* a `DispatchSource` per entry,
    the same filter with a queue's hop between it and the fiber.
  - **15b. A directory's `WRITE` reads the directory again,** and what changed since the watcher last read it names
    each event:
    - a name that came is `Created`, and is watched;
    - a name that went is `Removed`;
    - within one read, a name that went and a name that came on the same inode is `Renamed`;
    - a name that stands on a new inode, with no name gone, is `Removed` and then `Created`;
    - a file's own `WRITE`, `EXTEND` or `ATTRIB` is `Modified`;
    - a move between two directories is `Removed` and `Created`, as on Windows.

    So a save through a temporary reads as on Linux and Windows, from the inode rather than from the OS:

    ```kama
    w.watch(path: "Documents/notes.txt", recursive: false);
    // the Files app writes notes.txt.sb-5d1 and renames it over notes.txt; a file root hears only its own name
    //   Linux, Windows:                     Renamed(notes.txt.sb-5d1, notes.txt)
    //   iOS, a read after each step:        Renamed(notes.txt.sb-5d1, notes.txt)
    //   iOS, both steps between two reads:  Removed(notes.txt)  Created(notes.txt)
    ```

    *Sacrifice:* the kernel keeps one note per descriptor, so an entry made and removed between two reads is never
    seen, though what the directory holds when read is always right. A read costs the directory's length, so a
    directory of 10,000 entries is read whole on each change in it.
  - **15c. Out of descriptors is `TooManyWatches`,** never a watch of part of a tree, as `max_user_watches` is on
    Linux. Its message names the open-file limit and `std::process::raiseOpenFileLimit()`, which is `HOSTED` and so
    reachable on iOS. kama raises no limit by itself (SPEC, *The limit on open descriptors*: the low default protects
    C that calls `select()`), so the watcher does not either. *The cost:* an app opens 256 descriptors until it
    raises the limit, so a tree of a few hundred files needs the raise, and one of 50,000 needs a device whose ceiling
    is that high.
  - **15d. No `Rescan` on iOS.** kqueue keeps one note per descriptor and cannot overflow, so the queue never loses an
    event the way inotify's 16,384 can. The `Rescan` case stays in `WatchEvent`, since the type is the same everywhere.
  - **15e. `RootGone` at once.** The root's own `DELETE`, `RENAME` or `REVOKE` ends its watch at the change, where
    Windows reports a moved root only with its next change.
  - **15f. The twin is gated `OS_IOS`.** FreeBSD's kqueue (KR-227's leg) joins it, and macOS keeps FSEvents (KR-393).
    FSEvents watches a tree with one stream and no descriptor per file, which is why `notify`, .NET, Dart and Qt use it on
    macOS; only `fsnotify` uses kqueue there, and its README warns of the descriptors. *Sacrifice:* two Apple twins.
    *Alternative:* the kqueue twin on macOS too, until KR-393 lands. macOS would get a watcher now, but what a macOS
    program sees would change under it: a tree of 50,000 files would go from `TooManyWatches` to working.
  - *GOALS.* One `Watcher`, its promises kept on each OS by that OS's best mechanism (never the
    common subset); the descriptor cost is a refusal with a name, never a slowdown. *Practice:* `notify`, `fsnotify`,
    Qt. *Production:* the same kernel on a device, unprobed until the iPad's run.
  - *Size M:* the twin in `watch.kama` (Linux's twin becomes `OS_LINUX`); kqueue's C in `kama_os.h`; `ios` in
    `FILE_WATCH`'s list; run_tests.sh's `target_refused` loses iOS's watcher line; SPEC's table gains an iOS column.
    The seven `fs_watch_*` fixtures run on the simulator leg unchanged, plus one for a save whose two steps land
    between two reads.
  - **Built `0.9.1037`** (2026-11-26): `watch.kama`'s third twin, gated `OS_IOS` (inotify's is now `OS_LINUX`), its
    kqueue calls in `kama_os.h`, and `FILE_WATCH` derived for iOS. An entry sits in the slot of its descriptor's number,
    each event carries its entry's stamp in `udata`, so a descriptor closed and reused within one read is not taken for
    the one before, and a directory's listing keeps each name's inode, kind and descriptor. Two roots never share an
    entry, as two inotify roots share a watch.
    - *P27b, measured the same day:* a kqueue cannot be made non-blocking. `fcntl(F_SETFL, O_NONBLOCK)` answers `ENOTTY`
      on macOS and on the iOS 27.2 simulator, and `poll()` on one wakes when it holds an event. So the watcher's read
      does not go through a socket's readiness protocol, which sets that flag, but waits as `Poller.wait` does: a fiber
      parks on the kqueue's place in its Poller and reads with no wait, a thread under a deadline polls, and a thread
      with none blocks in `kevent` itself.
    - *The brief was wrong about the fixtures:* two of the seven did not pass unchanged. `fs_watch_save` renamed its
      temporary with no read between the two steps, which 15b names `Removed` and `Created` on iOS. It now reads once
      between them, as a watcher waiting in `next()` does, and gains a section where both steps land between two reads,
      with each OS's answer. `fs_watch_overflow` waited for a `Rescan`, which 15d rules out. On iOS it now waits for the
      flood's one `Modified`, with no `Rescan` before it, on a file made before the watch: a write to a file the watcher
      has not read yet has no descriptor to report it, and its `Created` says it.
    - *New:* `fs_watch_descriptors` (15c): a directory of 64 files more than the soft limit is `TooManyWatches`, whose
      message names `raiseOpenFileLimit()`; after the raise, the same watch hears the last file.
    - Every watcher fixture passes on the simulator leg, and on Linux, where inotify's twin is unchanged.
- **Decision 16, briefed 2026-11-26 and ruled as recommended the same day: a second target is an entry in `ios.extensions`, a directory of its
  own that Xcode compiles in a target of its own, inside the project kama writes.** 8b left out a target with code of its own,
  since the project is never checked in and so has nowhere to add one by hand.
  - *What Apple requires* (developer.apple.com, read 2026-11-26):

    | | in the app | its id | its entry | its code | its limits |
    |---|---|---|---|---|---|
    | an app extension | `PlugIns/<name>.appex` | the app's id and one more part, which "contains no dots" | `NSExtension` in its plist: `NSExtensionPointIdentifier`, and a principal class or a storyboard ("mutually exclusive"), or Swift's `@main` | a widget is SwiftUI: "You build widgets using SwiftUI" | about 24 MB for a notification service, which runs about 30 s; about 30 MB for a widget (Apple engineers on the forums; no page gives a number) |
    | an App Clip | `AppClips/<name>.app` | the app's id and `.Clip` | an app's | — | 15 MB uncompressed to iOS 16, 25 MB from iOS 27.3, 100 MB when only a link starts it |
    | a watchOS app | `Watch/<name>.app` | — | an app's | the watchOS SDK, `arm64_32` and `arm64` | — |

    Each is signed with its own App ID under the app's team (TN3125: "Most profiles apply to a single App ID"). An App
    Group (`group.…`) shares files and defaults between them. `NSExtensionMain`, an extension's usual entry, is exported
    by Foundation (`Foundation.tbd`) and declared in no public header.
  - *The peers:*

    | | how a project adds one |
    |---|---|
    | Expo, `@bacons/apple-targets` 5.0.0 | a directory per target, `targets/<name>/expo-target.config.js`: `type` (45 kinds), `bundleIdentifier` (`".widget"` is appended to the app's), `entitlements`, `frameworks`, `deploymentTarget`; "All files inside of it will be part of the target", and `_shared/` goes to both. `prebuild` generates the Xcode target, as kama would |
    | .NET for iOS | a project per extension (`IsAppExtension`), referenced from the app's, which embeds it in `PlugIns` |
    | Unity | `PBXProject.AddAppExtension(mainTarget, name, bundleId, infoPlist)` in a post-build script |
    | Flutter | by hand in the Runner project it checks in; Flutter's own code only in an extension with 100 MB to spare |
    | Tauri 2 | none: the project is generated once and then edited; a custom XcodeGen template is the one hook |
    | gomobile, Bevy | none |

  - **16a. Declared in the app's `kama.json`,** one entry per target: Expo's shape, the one peer that generates the
    project as kama does.

    ```json
    "ios": {
      "extensions": [
        { "name": "Widget", "point": "com.apple.widgetkit-extension", "sources": "ios/widget",
          "entitlements": "ios/widget/Widget.entitlements" },
        { "name": "Push", "point": "com.apple.usernotifications.service", "sources": "ios/push",
          "principal": "NotificationService" }
      ]
    }
    ```

    This makes `PlugIns/Widget.appex` (`com.example.game.Widget`) and `PlugIns/Push.appex`, each with its own plist,
    signed under the app's team. *Alternative:* .NET's project per extension, which would give each its own `kama.json`
    for a thing never built alone. *Sacrifice:* none found.
  - **16b. The point is written as Apple spells it,** and kama keeps no table of kinds: Expo's 45 grow each year, and
    a table would drift (7f's reason). kama writes `NSExtension` from `point` and `principal`; an entry without a
    principal is a `@main` target (WidgetKit). A key of the extension's own goes in a plist it names (`plist`, 7g's
    rule).
  - **16c. Xcode compiles the directory, in the extension's own target,** and every file in it belongs to that target
    (Expo's rule): Swift, C, an asset catalog. Some of this only Xcode's build does: a widget's asset catalog goes
    through actool, and its App Intents through Xcode's metadata processor. kama's `swiftc` path (6e) does neither.
    *Sacrifice:* two compilers of Swift in one app, kama's for std's glue and a package's `csources`, Xcode's for an
    extension.
  - **16d. kama code in an extension** comes from an entry naming a kama module whose `expose`d functions the
    extension's Swift calls. kama builds it `OUTPUT=STATIC` with its `.kama.h`, as a C host links one today, and the
    target names that header as its bridging header (`SWIFT_OBJC_BRIDGING_HEADER`, which Xcode gives an extension's
    target as it does an app's). This needs no KR-452, since Xcode compiles the target. An extension that names none is
    Swift alone.
  - **16e. An App Clip is a second kama program.** A clip is an app (`UIApplicationMain`, std::app), so its code is
    kama: `ios.clip` names an entry of its own, and kama makes `AppClips/<name>.app` (`<app id>.Clip`) with the
    parent-application entitlement it writes. A clip over the size limit for its minimum iOS is refused after the
    build.
  - **16f. A watchOS app is a target, not a second target.** It needs the watchOS SDK and `arm64_32`, so it is a new
    triple with its own row, filed on this ruling with a brief first: KR-453.
  - **16g. Signing** is decision 9's for each target: automatic signing (`-allowProvisioningUpdates`) or the API key
    makes each one's profile, and `ios.profiles` gains a name for each target that signs by hand.
  - *What the leg can prove.* That the simulator registered the extension (`pluginkit -m` under `simctl spawn`), and,
    to be probed, that `simctl push` runs a notification service. Nothing on the command line places a widget, so the
    leg proves the widget registered, never that it draws.
  - *Unprobed, owed before the build, not the ruling (P28):* an app with an extension target in a pbxproj of kama's
    shape builds, embeds, signs and registers on the simulator.
  - *GOALS.* #4: `kama.json` stays the one source, and the target is an output like the rest of the project.
    *Practice:* Expo's generated targets. *Production:* Xcode's own target types, so every rule Apple adds to an
    extension's build comes with them.
  - *Size L,* in steps: the pbxproj writer gains a target per entry (16a to 16c); kama code in one (16d); the clip
    (16e); the leg's registration check.

  - **P28, run 2026-11-26** (`.scratch/d16/`, a kama app's own project with two extension targets added, a notification
    service with a principal and a SwiftUI widget, on an iOS 27.2 simulator made for it and deleted after):
    - It builds, embeds both in `PlugIns/` through a copy phase, signs each ad hoc under its own id, and `pluginkit -m`
      lists both once the app is installed. An `.appex` is signed when embedded, so the app's copy phase wants
      `COPY_PHASE_STRIP = NO`, or Xcode warns that it cannot strip a signed binary.
    - *A synchronized group* (Xcode 16's `PBXFileSystemSynchronizedRootGroup`, objectVersion 77) holds an extension's
      directory as it stands, referenced in place: its Swift compiles, its asset catalog goes through actool into its
      `Assets.car`, a README is copied as a resource, and an `.entitlements` file is not. So 16c needs no table of file
      types in kama: Xcode decides each file, as it does in a project made by hand. On the simulator Xcode carries
      entitlements in the binary's `__TEXT,__entitlements` section, as it does for any simulator app.
    - *`simctl push` cannot reach a notification service the app has not been allowed:* "Repository could not save
      notification. Source is not authorized", and `simctl privacy` has no notifications service to grant. So the leg
      proves registration only, as 16 said of a widget.
  - **Step 1 built `0.9.1038`** (2026-11-26), 16a–c and 16g: `app.ios.extensions` parsed, each entry a target of its own
    in the project, which is objectVersion 77 now for every app. The extension's plist is kama's, with its own keys merged
    in, `NSExtension` included, where kama adds the point and the principal (a bare principal qualified by the target's
    module, as Xcode's templates write it). Its folder is a synchronized group, with its own plist and entitlements kept
    out when they sit in it. Signing is the app's for every target: ad hoc on the simulator; on a device automatic for
    all, or manual with each entry's `profiles`, which the export options name per id. The app's `name` rule follows the
    app id's rule for a part, so it is a Swift module's name too. An extension's language settings are those Xcode's own
    templates give a new target, read from Xcode 27.2's base project settings: `SWIFT_VERSION` 5.0 with
    `SWIFT_APPROACHABLE_CONCURRENCY`, member import visibility, ARC, modules, gnu17, asset symbols; `-Onone` and `DEBUG`
    in a debug build, whole-module in a release one. So code written from Apple's template compiles as it does in Xcode,
    which 16c's "Xcode's own target types" asks; std's glue stays Swift 6, being kama's own code. `check-ios-app.sh`
    builds an app with a widget and a service; the iOS leg runs `app_ios_extension` as an app and asks `pluginkit` for
    its extension.
  - **16d and 16e met one rule the brief missed, and were ruled again 2026-11-26.** A project has one `main` ("a project
    has ONE entry point, and this is the second `main`", measured), and a file built alone inherits no project's
    configuration, so neither could be part of the app's own project as briefed. The precedent, checked:
    - *Code an app shares with an extension:* Xcode lists packages once per project and links into each target the
      products it uses; Kotlin Multiplatform links its shared module into a widget the same way, and its users meet
      archive validation refusing a framework embedded in an extension, which a static library avoids.
    - *An App Clip:* Apple's model is a target of its own with its own sources and resources, sharing code through
      packages. Flutter and Expo build the clip from the same program and entry, checking at run time whether it is the
      clip, because their engines start from one entry; every asset and all the code then ship in it, against Apple's
      15 MB (25 MB from iOS 27.3).
    - **16d, ruled: an extension names one of the app's own `dependencies`** (`"library": "model"`), built
      `OUTPUT=STATIC` for the app's target and linked into the extension, its `model.kama.h` the bridging header. Kama
      code only an extension uses is still one of the app's dependencies, as a widget-only Swift package is still the
      Xcode project's.
    - **16e, ruled: an App Clip is a kama app project of its own**, in the directory `ios.clip` names: its own `main`,
      its own `assets`, the same libraries as dependencies, its id `<app id>.Clip`. A clip is a slice with its own size
      budget, which Apple's target model gives it.

  - **16d built `0.9.1039`** (2026-11-27): an entry's `library` names one of the app's `dependencies`; the iOS build
    checks it is one and is installed, builds it `OUTPUT=STATIC` for the target into `xcode/<name>/`, and gives the
    extension's target the library, its link and its `.kama.h` as the bridging header. The library builds as its own
    project from a shadow of the package (each of its files linked) whose view is the app's packages but itself, so its
    own dependencies resolve at the versions the app's lock holds: a package built from its own directory would resolve
    through its own view, which a registry package has none of. A build of a library tells the kama that builds the app
    what its host's link must add (`--link-needs`, hidden, as `--abi-only` is), since Xcode links the extension. A
    library that exposes nothing is refused. Xcode 16 and later put a debug build's Swift in `<name>.debug.dylib`, where
    the kama symbols then sit; a release build's are in the extension's binary.
  - **P29, run 2026-11-27** (`.scratch/d16/p29/`, a kama app's project edited to Xcode's App Clip template, referenced
    from another app's project; an iOS 27.2 simulator made for it and deleted after):
    - A project that references another builds the referenced target as its dependency, in one `xcodebuild`, and its
      copy phase (`dstSubfolderSpec = 16`, `$(CONTENTS_FOLDER_PATH)/AppClips`) embeds its product: no warning.
    - Xcode expands `$(AppIdentifierPrefix)` in both entitlements on the simulator, and adds
      `com.apple.developer.on-demand-install-capable` to the clip itself, from its product type.
    - The simulator installs the app whole, and registers no clip apart from it, as a device does once the full app is
      installed; the clip installed alone launches.
    - *Apple's ceiling, read 2026-11-27* on App Store Connect's *Maximum build file sizes*: the uncompressed main bundle
      after thinning, 100 MB for a clip whose minimum is iOS 17 and that only a link starts, 15 MB for iOS 16, 10 MB
      before. The brief's "25 MB from iOS 27.3" is not on that page, and is dropped.
  - **16e built `0.9.1039`**: `ios.clip` names the clip's project. The app's build checks it is an app whose id is the
    app's and `.Clip`, signed for the same team in the same style, and runs a kama of the clip with `--app-clip-of`
    (hidden), which writes the clip's project (the clip product type, `NSAppClip` in its plist, the parent's id in its
    entitlements) beside the app's and builds nothing. The app's project references it, depends on its target and embeds
    its product, and its own entitlements name the clip. The export options name the clip's profile when signing is
    manual. A `--release` device build refuses a clip over the ceiling for its minimum iOS, measured in the archive,
    whose clip is the bundle before thinning, never smaller than a variant.
  - *What the legs prove.* `check-ios-app.sh` builds an app whose widget's Swift calls its kama library and reads the
    symbol back, and an app with a clip, its plist and both entitlements. Neither an extension's kama running nor a
    clip's launch can be driven from the command line, so both stay P28's and P29's by hand; a device build of either
    waits for the maintainer's run on the iPad.

<a id="s5-swift-c"></a>

### A package's Swift calls its own C by name (KR-452)

A package's `.swift` entry in `csources` (shipped `0.9.970`; `docs/targets.md`, *`csources`*) is compiled by `swiftc`
into the package's one Swift module, and kama binds its `@c` functions as it binds any C. The other direction reaches C
only through function pointers handed in (`@convention(c)`): a Swift file cannot call a function or read a struct of its
package's own C headers by name, because Swift sees C only through the clang importer, and the driver gives `swiftc` no
header.

KR-281 decision 6e scheduled the answer with decision 4's iOS arm, "decided there for std's glue and a package's
alike". The arm needed none: std's glue takes its three callbacks as parameters (`0.9.1036`, decision 4's build
record above). So it is a package's question now, and still scheduled. A package whose Swift wraps a vendored C
library, or reads a C struct its own C fills, needs it.

Two mechanisms are known:
- *A bridging header* (`-import-objc-header`), Xcode's way for an app target. P14 used one.
- *A module map over the package's headers,* SwiftPM's way for a C target: an `include/` directory becomes a clang
  module the Swift imports by name.

Owed: a brief (what SwiftPM, Xcode, Bazel's `rules_swift` and `swift-rs` do; which headers a package states; one
package's Swift module against another's), then the ruling.

<a id="s5-watchos"></a>

### A watchOS target (KR-453)

KR-281 decision 16f, ruled 2026-11-26: a watchOS app is a target, not a second target of an iOS app, since it needs
the watchOS SDK and a CPU kama does not build for. What a brief has to settle, none of it measured yet:
- *The triples.* A device is `arm64_32` (arm64 with 32-bit pointers) or `arm64`, by model, and the simulator is
  `arm64`. kama has no target whose pointers are narrower than its registers, so the target layout model (SPEC, *Writing a collection in kama*) meets
  it first, and the `PTR32` it derives from that model (`0.9.1087`) is then the first on a 64-bit-register arch.
- *The loop.* watchOS has no UIKit and no `UIApplicationMain`: an app's entry is SwiftUI's `App` or WatchKit's, so
  `std::app`'s arm, and what a kama program draws with there, are a design of their own.
- *The bundle.* A companion app sits in the iOS app's `Watch/`, an independent one ships alone; both come from the
  project kama writes (decision 8), signed per target (decision 9).
- *The leg.* A watchOS simulator, beside the iOS one.

<a id="s5-xbox"></a>

### An Xbox target (KR-463)

**Filed 2026-12-03, at the maintainer's ask:** the first console, for a game engine built on kama. On 2026-12-02 Xbox
announced that an ID@Xbox developer can activate a retail console as a devkit, and that the up-front concept approval
is gone ("Making It Easier to Build and Ship Games on XBOX", news.xbox.com). The post did not say the console side of
the GDK left its NDA.

**The line, ruled 2026-12-03: kama carries only what the language requires; what a game or an engine requires is the
engine's.** So kama's part:
- the target (a triple, the derived flags, the layout model) and its toolchain, on the MSVC ABI (`<arch>-windows-msvc`, built `0.9.1052`–`0.9.1068`);
- the runtime's OS seam: a console is a subset of Win32, so what std uses and the console lacks (starting a process,
  the AFD polling under `Poller`, a terminal, arbitrary paths, by the guess before the brief) is refused by name, as
  iOS refuses child processes;
- each std module's Xbox arm, or its refusal by name, `std::app` included;
- packaging with the GDK's own tools (the standing rule for Android and iOS), and `kama run` on a devkit.

The engine's part: graphics (Direct3D 12 through the GDK), input, audio, and platform services (achievements, the
store, certification).

**The brief (2026-12-03), from primary sources.**

**Where the NDA line is.**
- **Microsoft's GDK** ([github.com/microsoft/GDK](https://github.com/microsoft/GDK)):
  - The PC half is public: "The GDK is available to all developers free of charge", for "Win32 games for PC Game Pass
    on Windows 10/11".
  - The console half is not: "A version of the GDK with Xbox Extensions (GDKX) to target Xbox consoles is only
    available to licensed partners", "currently only available under confidential license within an NDA Xbox
    program (e.g. ID@Xbox)".
  - What GDKX adds: "The Xbox developer environment APIs and Tools" and "The Xbox graphics driver and related DirectX
    12 components (e.g. Shader Compiler)".
  - Learn's console-tool pages answer "Access to this topic requires membership in a non-disclosure agreement (NDA)
    Xbox developer program", and the page listing the console's API subset is not public.
- **The 2026-12-02 post** ([news.xbox.com](https://news.xbox.com/en-us/2026/12/02/making-easier-build-and-ship-games-xbox/)):
  - "Developers can now activate a retail XBOX console as a devkit".
  - Concept approval is removed, while "Required identity, legal, safety, and release certification checks remain".
  - It says nothing about the GDKX licence.
- **SDL**, zlib-licensed ([README-gdk.md](https://github.com/libsdl-org/SDL/blob/main/docs/README-gdk.md)):
  - "Windows (GDK) and Xbox One/Xbox Series (GDKX) are both supported and all the required code is included in this
    public SDL release. However, only licensed Xbox developers have access to the GDKX libraries".
  - Its Xbox shader blobs come from a pre-build step "due to NDA and version compatibility reasons".
  - It names the packaging tools in public: `makepkg pack …` and `xbapp install`.
- **Godot** ([godotengine.org/consoles](https://godotengine.org/consoles/)):
  - Consoles "are bound by strict NDAs", so "the Godot Foundation does not maintain official console ports".
  - Its "export templates must be built with official SDKs and can only be shared privately with approved
    developers", through third-party vendors.
- **Rust** has no Xbox or GDK target. Its custom target specification ([custom
  targets](https://doc.rust-lang.org/rustc/targets/custom.html)) is "JSON" passed as `--target`, "not stable" (pin the
  compiler), and its std is built for it with cargo's unstable `build-std`. That is the seam a private console port of
  Rust uses.

So a public toolchain may name the platform and keep code that calls public APIs. Two of the three precedents keep
everything that needs the GDKX in a private piece that licensed developers receive: Godot's export templates, and
Rust's custom target plus `build-std`. SDL goes further and publishes Xbox code that builds only against GDKX
libraries. The ruling of 2026-12-03 keeps kama on the conservative side: nothing from the GDKX in this repository.

**The decisions:**
1. **The seam is a platform package.** A private kama package, which a licensed developer receives, supplies what
   needs the GDKX:
   - the target's toolchain (paths into the GDKX, `cc`/`sysroot`/flags: what a kama.json target already carries);
   - a runtime arm, a header directory searched before kama's `include/`, for the OS seams the console answers
     differently;
   - the std arms the console needs beyond the public Win32 ones;
   - the packaging and run steps.

   kama's half, all public:
   - the target's name and derived flags (decision 2);
   - the capability flags std refuses by (decision 3);
   - the points where a package may hook the runtime, packaging and `kama run`.

   This is Rust's custom-target shape and Godot's private templates. A platform package lets a game call GDKX-only
   APIs, as any package's `csources` would. kama names none of them. **Recommended.** The other answers are an SDL-style
   public arm, which the 2026-12-03 ruling excludes, and no console at all.
2. **The target.**
   - `x86_64-xbox-msvc`: os `xbox`, the MSVC ABI (`x86_64-windows-msvc`'s). It derives `OS_XBOX`, `ABI_MSVC` and `HOSTED`.
   - A name, not an API: SDL's public `Gaming.Xbox.Scarlett.x64` and the platform's own branding say as much.
   - A console generation (One, Series) is a target the package declares on that triple, a flag of its own (a
     declared target's name already becomes one).
   - **Recommended.**
3. **What std refuses there, by capability flag.** The console's API subset is NDA material, so kama cannot list it.
   - kama defines the capabilities publicly, as `CHILD_PROCESSES` already is: a positive list that `xbox` is left
     out of until the package's owner has run each one there.
   - So `std::process`'s child half is refused by name, as on iOS. A terminal and a file watcher follow the same
     pattern if the console lacks them (`FILE_WATCH` exists).
   - A new capability flag is added only when a std module needs it, never from a guess here.
   - **Recommended.**
4. **The runtime arm's hook.** `kama_os.h` and the other headers stay as they are for Windows. A platform package's
   header directory comes first on the include path, and the runtime includes `kama_platform.h` from it when the
   target names one.
   - That gives one documented hook rather than a header-by-header override.
   - What the hook must cover (the `Poller`'s AFD path, sockets, paths) is found by the package's owner with the
     GDKX, and reported back as public capability flags (decision 3).
   - **Recommended.**
5. **Packaging and `kama run`.** The step is the package's: `makepkg` to package, `xbapp` to install and launch on a
   devkit. kama provides the hook, which runs after the link with the artifact's path and the build's `assets`, as
   Android's and iOS's steps run inside kama today. **Recommended.**
6. **What is public and testable here.** The PC GDK target (`Gaming.Desktop.x64`) is `x86_64-windows-msvc` plus the
   public GDK, and needs no NDA material. So a public package for it can prove the hooks of decisions 1, 4 and 5
   (its `makepkg /pc` step is public), on this box, now that the MSVC ABI target is in (`0.9.1068`). **Recommended.**
7. **The console leg.** It needs an ID@Xbox membership, the GDKX and a console activated as a devkit. Running it is
   the maintainer's call, and so is where the private package lives. **For the maintainer.**

**The engine's share, unchanged:** Direct3D 12, input, audio and the platform services (achievements, the store,
certification) are the engine's, in its own private platform package if they need the GDKX.

**Order:** the MSVC ABI first (built `0.9.1052`–`0.9.1068`), since this target sits on it. Then decisions 2–5 as public hooks, with the PC GDK
target as their test (decision 6). The private package itself is the engine's owner's to write. **Size: L.**

**Ruled 2026-12-03: decisions 1–6 as recommended**, after the maintainer asked for the production answer and the
split. The production answer is Rust's and Godot's.
- Rust's tier policy counts "non-disclosure requirements" among the "onerous legal/licensing terms" an in-tree target
  may not impose. Each console target it carries says it is "not derived from nor used with any official … SDK".
- Godot's console "export templates … can only be shared privately with approved developers".

The split:
- **kama, public:** the target, its flags, the capability flags and the hooks.
- **The private platform package:** the language's console port (toolchain, runtime arm, std arms, packaging and
  run).
- **kyoten and its own private module:** graphics, input, audio and platform services.

The app lifecycle's mechanism (std::app learning the console suspended it) is the package's. What a game does on
suspend is kyoten's.

**Decision 7:** the leg is the maintainer's Xbox Series X, activated as a devkit once in ID@Xbox. The 2026-12-02 post
lets a member "activate a retail XBOX console as a devkit", so no separate devkit hardware is needed.

**Distribution needs no change to kama.** The private package is a private git repository named as a git dependency
(`{ "git": "git@github.com:<owner>/kama-xbox.git", "version": "^0.1.0" }`). kama fetches it with the system `git`,
which hands the URL on untouched, so the developer's own git credentials decide access. This is the model of Cargo's
git dependencies and Go's private modules. The public registry never lists it.
- Read from the code, not yet tried against a private repository; that is a first step of the build.
- The build also refuses `x86_64-xbox-msvc` by name when no package supplies it.

**Decisions 2–5's build map (prepared 2026-12-08, read at `25b5daac`).** What decision 6's target measured, what the code
holds for each decision, and five sub-decisions the brief did not settle (A–E), **ruled 2026-12-08 as recommended**. The probes are in
`.scratch/kr463/` (README.md, p1–p3.sh), run with kama 0.9.1088.

*The PC GDK, measured.*
- **The install.** The public October 2026 GDK (2610.0.9661) installs with `winget install Microsoft.Gaming.GDK`, the
  GDK README's recommended route, in 141 s. It needs a UAC prompt.
  - It writes 2.12 GB under `C:\Program Files (x86)\Microsoft GDK\`, and free space on C: drops by 5.13 GB.
  - It installs the simplified layout only: `261000\windows\{include,lib\x64,lib\arm64,bin,redist}`.
  - `makepkg` and `wdapp` are in its `bin\`.
  - It sets `GameDK` and `GameDKCoreLatest` and leaves `PATH` alone.
  - The NuGet packages `Microsoft.GDK.Windows` and `Microsoft.GDK.Core` carry the same tree, tools included, for a
    build with no install ("BWOI"). Their MSBuild props only set paths.
- **P1: kama builds a PC GDK program today with no new code.** The target is one the *project* declares:
  - `x86_64-windows-msvc`;
  - the GDK's `include` and `lib\x64` in `cflags`/`ldflags`;
  - `link: ["xgameruntime"]`.

  `XGameRuntimeInit.h` is C++ only (`#error C++11 required`), so the glue is a `.cpp` entry in `csources`. Run without
  a package, `XGameRuntimeInitialize` answers `S_OK`. Microsoft's own advice for a custom build system is the same
  (the stock x64 platform, with `INCLUDE`/`LIB` from `%GameDKCoreLatest%windows\…`).
- **P2: `makepkg genmap` then `makepkg pack /pc` pack it**: a 10.6 MB `.msixvc` in 0.6 s, beside a minimal
  `MicrosoftGame.config` and four logos.
  - This makepkg has no `/lt` or `/nogameos`, which older pages name.
  - It says MSIXVC for PC is deprecated in October 2027 in favour of `/msixvc2`.
  - It looks for the program's PDB beside the program.
- **P3: `wdapp` refuses every command, `list` included, without Developer Mode.** Learn says the same.
  - A PC title needs no registration to run: "You can simply launch your executable directly" (Learn, *Launching on
    PC*). P1 did exactly that.
  - `wdapp launch`'s `WaitToExit` "Blocks until the title exits, then returns the title's exit code", which is how a
    run reads the program's status back.

So the PC GDK is a target any program can declare today. What decisions 2–5 add is a package that supplies it, a
runtime hook, and the packaging and run steps.

*What the code holds* (`src/kama.driver.cpp` unless named):
- **The triple is refused.** `parseTriple` (`:3104-3107`) refuses msvc with any os but `windows`.
  `tools/check-target.sh:663` pins `x86_64-linux-msvc`'s refusal, which stays.
- **The derived set needs no change.** `derivedTargetFlags` (`:3160-3219`) would give `x86_64-xbox-msvc` `OS_XBOX`,
  `ABI_MSVC`, `HOSTED`, `ARCH_X86_64`, `SIMD128`, `PTR64` and `LITTLE_ENDIAN`.
  - It derives neither `CHILD_PROCESSES` nor `FILE_WATCH`, which are positive os lists (`:3200`, `:3206`). So decision 3
    holds with no code.
  - An import of a gated-out name is refused naming the flag (`kama.cemit.cpp:52853-52896`). The reason text is written
    out for wasm and iOS, with a generic one for any other os.
- **clang does not know the os.** `ccTriple` (`:2989-2995`) passes kama's triple through unchanged. Measured:
  `clang --target=x86_64-xbox-msvc -dM -E` defines none of `_WIN32`, `_WIN64` and `_MSC_VER`, where
  `x86_64-windows-msvc` defines all three. As written, every runtime header would take its POSIX arm.
- **Nothing names the Win32 family.** `OS_WINDOWS` is the triple's os alone, and three parts of the compiler key on it:
  - **std**: 112 gates in 12 files, half of them negated, so on `OS_XBOX` each `!OS_WINDOWS` arm switches POSIX code on:
    - `fs` (paths, permissions, listing);
    - `path` (the `\` separator);
    - `process/identity` (SIDs or uids) and `process/process` (`ExitStatus`);
    - `net/unix`, `net/udp`, `asset`, `archive/tar`, and `app` (`quitWindows`).
  - **the emitter**:
    - LLP64: `kamaLayoutModel`'s `windows` argument (`kama.cemit.cpp:26589`), fed `OS_WINDOWS` at `:26627` and
      `os == "windows"` at the driver's `:3214`;
    - `fn uint32 main` (`:42322`);
    - the fiber switch (`:24621`).
  - **the driver**: `isWindows()` (`:2971`, os only) keys the Win32 link libraries (`:19659-19672`), `/STACK`
    (`:19720`), `/SUBSYSTEM` (`:19730`), `.exe`/`.dll` (`:18781`, `:2997`) and `-mno-incremental-linker-compatible`
    (`:19561`). `isMsvc()` (abi only) already covers the hybrid CRT, `/OPT:REF`, the PDB and `lib.exe`.
- **Only the program declares a target.** `targetGroup` (`:5142-5256`) reads `triple`, `cc`, `ar`, `sysroot`,
  `runtime` and `subsystem` from the root manifest only.
  - For a dependency, `loadBuildSettings` (`:7361-7388`) takes the matching entry's flag lists and nothing of its
    toolchain.
  - The set of known flags is the root's (`:8013-8020`), and targets.md *What a dependency contributes* says so.
  - So decision 1's "the package supplies the toolchain" has no route today.
- **The SDK's place.** kama finds the NDK, Xcode and Visual Studio by itself (`findNdkClang`, `findXcodeClang`,
  `findVisualStudio` at `:3879`). A manifest value is literal text. `kama.local.json` merges over a target field by
  field (`:7892-7929`).
- **There is no include hook.**
  - Only the `cflags` span (`:19181-19190`) sits ahead of `-I runtimeDir` (`:19327`). The root's and every
    dependency's `cincludes` come after it (`:19349-19358`).
  - `kama_runtime.h` is the first include of every unit (`kama.cemit.cpp:53930`, `:54126`, `:54197`).
  - `kama_runtime.h:2979` already expects "a console port" to add its own `kama_program_path` branch.
  - The macro name `KAMA_PLATFORM` is taken: it is the compiler's own host string (Makefile:29, driver `:670`).
- **No key runs a command.**
  - `parseManifest`'s keys are a closed set (`:5750-5989`), and nothing a dependency supplies is ever executed.
  - The packaging steps that exist run inside kama beside the link: Android's at `:20287-20319` (`packageAndroidApp`,
    `:14318`) and iOS's at `:20332-20336` (`packageIosApp`, `:15249`). Each is triggered by a project of kind `app` on
    its target (`:17229-17232`).
  - `kama run` dispatches at `:20401-20402`. Each target reads the program's status back in its own way; iOS reads a
    file the runtime writes (`kama_runtime.h:2921-2930`).
  - Assets are the root's alone (`:8305`), held in `g_assetNames`/`g_assetFrom` (`:3450`).

*Prior art, from primary sources* (quotes and links collected 2026-12-08):
- **A console keeps its parent family and adds a narrower flag.**
  - SDL3 defines `SDL_PLATFORM_WINDOWS` on every `_WIN32` build ("This also covers several other platforms, like
    Microsoft GDK, Xbox"). It adds `SDL_PLATFORM_XBOXSERIES`/`XBOXONE`/`WINGDK`, and keeps `SDL_PLATFORM_WIN32` for
    desktop alone. Its Xbox build config reuses the Windows threads and time and stubs processes. SDL2 had no umbrella,
    and its shared code listed every sibling.
  - Rust's `target_family = "windows"` covers the UWP targets, and std narrows the API with
    `#[cfg(not(target_vendor = "uwp"))]`.
  - clang's PlayStation targets keep `__FreeBSD__` and `unix`, and add `__SCE__` plus a per-generation macro.
  - Microsoft's MIT-licensed console CMake toolchain (`Xbox-GDK-Samples`, `gxdk_xs_toolchain.cmake`) sets
    `CMAKE_SYSTEM_NAME WINDOWS` with `-D_GAMING_XBOX -D_GAMING_XBOX_SCARLETT -DWINAPI_FAMILY=WINAPI_FAMILY_GAMES`. The
    `_GAMING_*` macros are documented publicly, and `WINAPI_FAMILY_GAMES` is in the public Windows SDK.
  - LLVM names the Windows os `Triple::Win32`, and has no Xbox or gaming notion. MSVC defines `_WIN32` for every x64
    target. Go and Zig name no Windows family: Zig lists `.windows, .uefi` where the two share a fact.
- **A toolchain is the build's owner's choice.**
  - Bazel lets a dependency's `MODULE.bazel` `register_toolchains`, but the root's registrations outrank it, and the
    root's `--platforms` picks the platform.
  - A Rust custom target is a JSON file the invoker names in `--target`. Cargo reads `.cargo/config.toml` from the
    invoker's directory chain only. No crate can supply a target.
  - CMake's toolchain file "may not be changed by project code".
  - Swift SDKs (SE-0387) are installed per machine and chosen with `--swift-sdk`.
  - Go's `toolchain` and `replace` directives act only in the main module.
  - MSBuild props in a NuGet package flow into the consumer, but "must not" set `TargetFramework`.
  - For the SDK's place: Microsoft's own MSBuild props and CMake toolchains read `GameDKCoreLatest`, and Android's
    `local.properties` holds `sdk.dir` per machine.
- **A platform's header is included first and found by include-path order.**
  - Godot's `core/typedefs.h` says "Include first in case the platform needs to pre-define/include some things" and
    includes `platform_config.h`, which each platform's `detect.py` prepends to the include path. Per-seam overrides
    such as `PLATFORM_THREAD_OVERRIDE` are "required in some proprietary platforms". An out-of-tree platform is a
    folder cloned into `platform/`.
  - Mbed TLS names a config file by macro (`MBEDTLS_CONFIG_FILE`) and replaces a seam per `_ALT` macro.
  - FreeRTOS guards each default with `#ifndef` and fails loudly on a missing required one.
- **A package's code runs in the consumer's build only where the consumer opted in.**
  - Cargo compiles `build.rs` "for and runs on the host machine" with an environment contract (`OUT_DIR`, `TARGET`,
    …). Its post-build hook has been an open issue since 2014, and packaging is a `cargo-<cmd>` on `PATH`.
  - SwiftPM's plugins apply "on-demand by having targets opt into using those plugins", in a sandbox. A command plugin
    is never invoked automatically, and a plugin writing to the package asks the user.
  - Go: "neither fetching nor building code will let that code execute". `go generate` is never run by `go build`.
  - npm 12 (2026-06) stopped running dependencies' install scripts unless they are on an allowlist committed in
    `package.json`.
  - Zig runs a dependency's `build.zig` inside the consumer's build; a sandbox for it is an open issue.

*The sub-decisions:*
- **A. The Win32 family.** **Recommended:** a derived family flag beside the triple's `OS_`, on DARWIN's precedent and
  the shape of every console port above.
  - **The name.** **Recommended:** `WIN32`, after C's `_WIN32` (which every Windows compile defines, Xbox included) and
    LLVM's `Triple::Win32`.
    - `WINDOWS` would collide with the built-in target name SPEC teaches is not a gate.
    - SDL3 uses `WIN32` for desktop alone, which a doc line should note.
  - **`OS_WINDOWS` keeps meaning desktop Windows, and `OS_XBOX` names the console.**
  - **std**: each of the 112 gates is judged. Where the code is the Win32 API it moves to `WIN32`/`!WIN32`. Where the
    console may lack the facility, it stays on `OS_WINDOWS` or takes a capability flag (decision 3). It is never
    guessed.
  - **The emitter** keys LLP64, `fn uint32 main` and the fiber arm on the family.
  - **The driver** gains `isWin32()` and judges each `isWindows()` site. The PE and link-tail spellings follow the
    family. The five desktop link libraries stay desktop's: Microsoft's console toolchain links `xgameplatform.lib`
    and drops `kernel32.lib`, so the package states its own.
  - **`ccTriple`** hands clang `x86_64-windows-msvc` for os `xbox`. Which `_GAMING_*` macros apply is the package's
    to say in its `cflags`.
- **B. A package supplies a target.** **Recommended:** the program adopts it by name.
  - The package declares the target under its own `select.TARGET.<name>`: triple, toolchain, flags and `cincludes`.
  - The program writes `"select": { "TARGET": { "XBOX": { "from": "<dependency>" } } }`, and the package's entry
    becomes the program's target, as if declared there.
  - The adoption is the program's explicit choice of toolchain, which is where Bazel, Cargo, CMake, SwiftPM and Go
    all leave it. A dependency still sets nothing on its own.
  - `x86_64-xbox-msvc` named with no adopted target behind it is refused, naming the adoption.
  - **The SDK's place.** **Recommended:** an environment reference in a target's path values (`$env{GameDKCoreLatest}`),
    as Microsoft's own MSBuild and CMake integrations do. It is refused when unset, naming the variable and the
    package that reads it.
    - The alternative is the package's own program (D) answering the toolchain before the build, as a `-sys` crate's
      `build.rs` does.
    - That alternative is more general, but it runs code before every build, so it costs a cache and a trust step for
      paths alone.
- **C. The `kama_platform.h` hook (decision 4's spelling).** **Recommended:** Godot's shape.
  - The adopted target names a header directory in the package, and kama puts it on `-I` ahead of `runtimeDir` with
    `-DKAMA_PLATFORM_HEADER`.
  - `kama_runtime.h` includes `"kama_platform.h"` first under that macro.
  - Each seam a platform may replace is one `#ifndef KAMA_PLATFORM_<SEAM>` around kama's own arm (Mbed TLS's `_ALT`,
    Godot's `PLATFORM_THREAD_OVERRIDE`).
  - The seams start with two: process start and exit (where `XGameRuntimeInitialize` belongs, under the
    package-owned lifecycle ruled 2026-12-03), and `kama_program_path` (`kama_runtime.h:2979`). The rest join as the
    console package's owner reports them (decision 4).
- **D. The packaging and run step (decision 5's form).** **Recommended:** a kama program in the package, named by the
  adopted target, which kama builds for the host and runs.
  - It runs with a fixed argument contract:
    - `package <artifact> <out>`, with the build type and the assets directory;
    - `run <artifact-or-package> -- <args>`, answering the program's exit status.
  - This is KR-338's shape: "the step is a kama program … so it needs no shell". The generate step and this one should
    be one mechanism.
  - The program's adoption of the target is its opt-in: SwiftPM's per-target opt-in and npm 12's committed allowlist,
    not Zig's run-everything.
  - A step never runs for a target the program did not adopt, and never on `kama check`.
  - **A sandbox is not proposed.** SwiftPM's needs the host OS's sandbox, and Cargo and Zig run unsandboxed. Its
    verdict belongs with KR-338's "what a step may read".
- **E. Where the proof lives.**
  - **An in-tree stub platform package**, a `vendor/` path dependency in a `tests/*.d` fixture plus a guard, proves A–D
    on every CI leg. Its stub step needs no SDK.
  - **The real PC GDK package is first-party, in its own repository**, as `@kama/window` is. It is proven on this box,
    and could be proven on CI through the NuGet packages with no install.
  - Its `run` launches the program directly, which needs no Developer Mode. Its `package` runs `makepkg pack /pc`.

*The change, in order, once ruled:*
1. **A**: the family flag, the std gates, the emitter and driver sites, and `ccTriple`. `parseTriple` admits `xbox` with
   msvc only.
2. **B**: target adoption and the environment reference.
3. **C**: the header hook and its first two seams.
4. **D**: the step and its contract, and `kama run`'s dispatch for an adopted target.
5. **E**: the stub fixture and guard. Then the PC GDK package in its own repository, proven here.

Each is a VERSION bump. **Size** holds at L.

**Ruled 2026-12-08: A–E as recommended.** The family flag is `WIN32`; a program adopts a package's target with
`"from"`, and an SDK path is an `$env{…}` reference; the header hook is `KAMA_PLATFORM_HEADER` with
`#ifndef KAMA_PLATFORM_<SEAM>` seams; the step is a kama program in the package, one mechanism with KR-338's; the proof
is an in-tree stub package, and the PC GDK package lives in its own repository.

**A, built in `0.9.1092`, with a sub-decision ruled 2026-12-08: what std answers where the console's Win32 lacks a call.**
- *Measured (P4, `.scratch/kr463/p4.sh`).* kama's whole runtime compiled under the Windows SDK's Games partition
  (`WINAPI_FAMILY=WINAPI_FAMILY_GAMES`, which Microsoft's console CMake toolchain defines; SDK 10.0.26100, public).
  - 30 functions it calls are not declared there: access lists, SIDs and tokens (`std::fs`'s permissions and owners,
    `std::process`'s accounts), `CreateSymbolicLinkW`, `RegGetValueW` (a profile's home), the job objects (child
    processes) and `VerSetConditionMask`.
  - Winsock with AF_UNIX, files, `ReadDirectoryChangesExW`, known folders, `BCryptGenRandom` and `CommandLineToArgvW`
    are all declared, so those arms took `WIN32` with no change.
  - The ruled text ("stays on `OS_WINDOWS`") would have needed Xbox twins of `Metadata`, `UserId` and `GroupId`, since a
    member cannot be gated, and still could not refuse a `permissions:` open by name.
- *Ruled: one Win32 std arm for the family, the missing calls answering at run time.* This is Rust's standard library on
  its Windows Store targets (`library/std/src/sys/paths/windows.rs`: `#[cfg(target_vendor = "uwp")] fn home_dir_crt()
  -> Option<PathBuf> { None }`; its UWP hard link answers `Unsupported`). On the console, `setPermissions`, a
  `permissions:` open or `createDirWith`, `symlink`, a token's SIDs, an account's name and a profile's home answer
  ENOSYS, as a wasm file lock does (`IoErrorKind::Unsupported` since `0.9.1093`, below). A stat reports no owner and the nine bits from the read-only
  attribute, desktop's answer for an access list it may not read. Whole capabilities stay refused by name (decision 3).
- *As built.*
  - The driver: `isWin32()`, `WIN32` derived beside `DARWIN`, `x86_64-xbox-msvc` admitted and in the catalog, `xbox`
    with any other ABI refused, and clang handed `x86_64-windows-msvc`. The image and link-tail sites follow the family;
    desktop's five system libraries stay desktop's.
  - The emitter: LLP64, `fn uint32 main` and fibers key on `WIN32`.
  - std: all 112 gates moved to `WIN32`/`!WIN32`.
  - `kama_os.h`: `KAMA__WIN_DESKTOP`, from the SDK's own partition test, fences each desktop-only helper behind a
    console arm.
  - Guards: `tools/check-win32-games.sh` (headers under the partition; a console program run on Windows), plus Xbox cases
    in check-target and check-layout-model.
- *Then `IoErrorKind::Unsupported`, ruled 2026-12-08 and built in `0.9.1093`.* Rust's own source was read at master:
  `ErrorKind::Unsupported` is what ENOSYS, ENOTSUP and EOPNOTSUPP map to on Unix and `ERROR_CALL_NOT_IMPLEMENTED` maps to
  on Windows, and Go has `errors.ErrUnsupported`. kama had no such kind, so each missing call above answered `Other`,
  which a program cannot tell from a failure nobody named. The kind is `@nonExhaustive`, so adding one breaks no
  program. Those codes now map to it in every arm, and so does Winsock's `WSAEOPNOTSUPP`, by the table's rule that a
  Winsock code reads as its POSIX twin. The console's missing calls, a wasm file lock and a wasm process query answer
  `Unsupported`. `fs_file_lock`, `process_identity` (on wasm) and check-win32-games (on the console) require it.

**B, built in `0.9.1094`.** The ruling, and the choices made inside it while building:
- *Adoption happens as each manifest's targets are read* (`adoptTargets`), from the package where the install laid it
  out (`.kama/deps/<package>`), found by the program's local name for it. Its entry replaces the program's, its gated
  flags judged by the package that wrote them. `resolveTarget` carries `from` on, and the package's own pass over its
  `select.TARGET` (`loadBuildSettings`) skips the entry it gave, so its flags reach a command once.
- *The adopting entry takes `from` and `default` alone.* Any other key beside `from` is refused at parse. That is one way
  to write it, and an addition of the program's would otherwise read as part of the platform's target. kama.local.json
  merges over the adopted target field by field, as over a declared one, and may adopt on its own.
- *The adopted `link` is added to the program's*, where a declared target's replaces it. A target's replacement is the
  program saying "not on this target" of its own libraries, which a package cannot say for it.
- *Adopting a package's target reaches the package* (`applyReach`; targets.md *What a dependency contributes*). Found
  when the first build dropped every adopted flag: the adopted entries are owned by the package, and a program that
  imports nothing from a package with kama reaches none of it. The platform package's C implements what its target's
  header asks (decision C), so the choice of its target is the reach, whatever the program's kama imports.
- *Refused by name:* a `from` naming no dependency, a target the package lacks, a package entry that adopts in turn, a
  relative path in its toolchain (`cc`, `ar`, `cxx`, `sysroot`) or flags (the dependency rule, judged after expansion),
  and files to ship (`assets`, `shellFile`, the emcc files), which are the root's alone.
- *`$env{NAME}`* expands in the selected target's `cc`, `cxx`, `ar`, `sysroot` and flags, declared or adopted, and in
  the flags each dependency's entry of the same name contributes: a package's entry reads the same whether it is
  adopted or taken by name. An unset or empty variable is refused naming it and the entry. Unselected targets are not
  expanded, so a machine without a console's SDK still builds its other targets.
- *The bare triple's refusal sits with the other missing-toolchain refusals.* A build of `x86_64-xbox-msvc` whose target
  was not adopted, even handed `--cc`, is refused naming the adoption once the program is analysed, as a missing NDK or
  Visual Studio is. `kama check` and `transpile` need no toolchain and answer for it, which check-target's `WIN32`
  derivation and check-layout-model's transpile rely on.
- *Proof:* `tools/check-target-adopt.sh` (every host: the adopted line with `--cc "echo clang"`, once, expanded, with the
  program's `link` and without desktop's; the unset variable, adopted and taken by name; the bare and the program's own
  triple; five malformed adoptions; `default`, and kama.local.json over the adopted target),
  `tests/xfail/target_adopt_not_a_dependency` and `target_adopt_own_key`. check-win32-games and check-layout-model now
  reach the Xbox through an adopted stub package.

**C, built in `0.9.1095`.** The ruling (`KAMA_PLATFORM_HEADER`, `#ifndef KAMA_PLATFORM_<SEAM>`, the first two seams), and
the choices made inside it while building:
- *The key is a target's `platformInclude`*, a folder relative to the manifest declaring the target, as `cincludes` is,
  refused when it holds no `kama_platform.h`. A dependency's entry of the same name contributes none, as it contributes
  no toolchain: the folder reaches a build only in the target being built, declared or adopted.
- *A seam is a declaration in kama and a definition in the package's C.* The header comes before kama's types exist, so
  it carries the macros alone; where kama defines a seam's function, the macro turns that into a declaration, and the
  package's `csources` define it with C linkage. A C file that needs `kama_string` includes `kama_runtime.h`; the GDK's
  glue is C++ (P1), so the guard defines the run in a `.cpp`.
- *Start and exit are one seam, the run*, SDL3's `SDL_RunApp` shape on the GDK (initialize, run `main`, uninitialize,
  return its status). The generated `main` stashes argv and calls `kama_platform_run(argc, argv, kama__program)`;
  `kama__program` holds the pool's start, std::log's flags and `kama_main`. Kama's own arm is
  `return program(argc, argv);`, which a release build inlines, and a debug stack shows two more frames under `main`.
  An exit through `exit` passes the wrapper by, so a platform that must stop there uses `atexit`.
- *Proof:* `tools/check-platform-hooks.sh` (every host: a stub package adopted as `HOST`, its run in C++ returning the
  program's status plus 40 and its `programPath` saying the run had started; the same program without it answers its
  own; a folder with no header refused in an adopted target) and `tests/xfail/platform_include_no_header`.

**D, built in `0.9.1096`.** The ruling (a kama program in the package, named by the target, built for the host and run
with `package` and `run`), three choices inside it ruled 2026-12-08 as recommended, and the choices made while building:
- *Ruled: the contract carries operands on argv and context in the environment*, Cargo's build-script shape: `package
  <artifact> <out>` and `run <artifact-or-out> -- <args>`, with `KAMA_BUILD_TYPE`, `KAMA_TARGET`, `KAMA_TRIPLE` and
  `KAMA_STEP_ASSETS`. An addition to the environment breaks no step that reads only what it knows, where a positional
  argument appended would. The names are not the runtime's `KAMA_ASSET_DIR`, which the step, a kama program, reads for
  itself.
- *Ruled: `package` runs for a project of kind `app` only*, Android's and iOS's rule; a plain program is linked, and
  `kama run` hands the step the program itself.
- *Ruled: `step` is allowed on a declared target as well as an adopted one*, as `platformInclude` is. The ruling's "never
  for a target the program did not adopt" is about a dependency's code, and a program's own step is its own code, which
  is also the shape KR-338's generate step needs. A dependency's entry of the same name contributes none.
- *The key is a target's `step`*, a folder relative to the declaring manifest holding a kama project, resolved beside
  `platformInclude` (`resolveTargetFolders`, which replaced `resolvePlatformInclude`) and refused when it holds no
  `kama.json`.
- *The step builds in a kama of its own* (`buildStep`), `build <step>/kama.json --target HOST -o
  <dir>/.kama-step/<folder>`, since the emitter is not re-entrant; its `.kama-cache/` keeps an unchanged rebuild cheap.
  A run builds it beside the project's `out/` build, so a run and a build share it.
- *The package folder is `<stem>.package` beside what was linked*, emptied before every package so the step never takes
  yesterday's for today's. A build then names it as what it built. A run packages into its own temporary directory, so
  a launched program never holds the project's copy open.
- *Assets are staged into one folder beside what the step is handed*, the folder a native build syncs to, and the
  folder is made when the build has none, so the step always reads a folder.
- *Refused on Android, iOS and wasm* (`resolveBuildConfig`, so `kama check` refuses it too): kama packages and runs those
  itself, and a step there would be a second way answering for the same build.
- *Proof:* `tools/check-platform-hooks.sh` (every host) gained the step, on the stub's `HOST` beside its hooks, as a
  console port has both: `kama check` builds and runs none, an app is packaged with the build's context and assets in a
  debug and a release build, `kama run` hands the step the package or a plain program with its arguments and exits with
  the step's status (the program's 3, plus 40 for the hooks' run, plus 100 for the step's), and a failing step ends the
  build with its status, naming it.
  Plus `tests/xfail/platform_step_no_manifest` and `platform_step_kama_packaged` (`platform_packager_…` since `0.9.1103`).

**E's build map (prepared 2026-12-08, read at `14b165a9`), for rulings.** The ruled E is "an in-tree stub platform
package, a `vendor/` path dependency in a `tests/*.d` fixture plus a guard, proves A–D on every CI leg". Measured, the
fixture half cannot do that:
- **A fixture is built for its leg's target.** `build_one` (`run_tests.sh:348`) hands every positive fixture, `.d`
  included, the leg's `--target`: `wasm`, `x86_64-windows-msvc`, or the Android and iOS triples. An explicit target wins
  over an adopted `default`. So a fixture adopting a stub's target gets the stub's hooks only on the native legs, and on
  the msvc leg it builds the bare triple with no hooks at all.
- **The native legs are covered already.** check-target-adopt (B), check-platform-hooks (C and D) and check-win32-games
  (A and B on `x86_64-xbox-msvc`) are all `check-legs: native`. They run in `./dev check` and on linux-x64, macos-arm64
  and windows-x64. The wasm, ios and msvc legs run no guards.
- **What is proven nowhere:** C's run seam and D's step on the console's own triple and ABI. check-platform-hooks adopts
  `HOST` (mingw on Windows), and check-win32-games' stub `XBOX` target has no `platformInclude` and no `step`.
- **Unmeasured:** whether CI's windows-x64 runner finds Visual Studio, so that check-win32-games runs its console
  program there rather than saying "skipped". The next windows-x64 log answers it, from the guard's own line.

*The decisions:*
1. **The in-tree proof is check-win32-games, not a fixture.** Its stub `XBOX` target gains a `platformInclude` (the run
   seam in a `.cpp`, as the GDK's glue must be, wrapping the program the way `XGameRuntimeInitialize` would) and a
   `step` (package, then run through the package). Then the console's triple builds, packages and runs through every
   hook on the MSVC ABI wherever Visual Studio is found. **Recommended.** It replaces the ruled fixture, which would
   repeat check-platform-hooks on the native legs and prove nothing on the msvc leg.
2. **The PC GDK package's name and repository.** Ruled first-party, in its own repository, as `@kama/window` is. Open:
   the name (e.g. `@kama/gdk`) and where it lives. Creating a repository and publishing are the maintainer's, and the
   scope is the registry's. Its contents follow from P1 and P2:
   - a target on `x86_64-windows-msvc`, with `$env{GameDKCoreLatest}windows/include` and `lib/x64` and `link:
     ["xgameruntime"]`;
   - a `platformInclude` whose `KAMA_PLATFORM_RUN` wraps the program in `XGameRuntimeInitialize` and
     `XGameRuntimeUninitialize`, in a `.cpp`;
   - a `step` whose `package` runs `makepkg genmap`, then `makepkg pack /pc`, and whose `run` launches the program
     directly (a PC title needs no registration, so no Developer Mode).
3. **Where a game's own packaging inputs come from:** its identity, its logos and its `MicrosoftGame.config`. The
   step's contract carries the artifact, the build's context and the assets folder, and nothing of the program's
   manifest. iOS has kama write the plist from the program's `app` keys (KR-281 decision 7). Cargo hands a build script
   `CARGO_MANIFEST_DIR`, and a packaging subcommand reads `[package.metadata.<tool>]` from the manifest. kama.json's keys
   are a closed set, so there is no metadata table today. Candidates, to brief with prior art before ruling:
   - (a) the files ride in the program's assets, read through `KAMA_STEP_ASSETS`;
   - (b) a fifth variable naming the program's project folder;
   - (c) a keyed object in the program's manifest that the platform's step reads.
4. **A CI proof of the real package** through the GDK's NuGet packages (no install, "BWOI"). **Deferred** until the
   package exists: it is proven on this box first, where the GDK is installed.

**Ruled 2026-12-09: decisions 1 and 2.** (1) As recommended: the proof is check-win32-games' stub `XBOX` target,
which gains a `platformInclude` and a `step`, so the console's triple is built, packaged and run through every hook
on the MSVC ABI wherever Visual Studio is found. This is how Rust, Zig and Go prove a target CI cannot run natively:
they cross-build the target's own triple and run it where the ABI allows. (2) The package is **`@kama/gdk_windows`**,
in `cosmic-canopy/kama-gdk-windows`. It was ruled `@kama/gdk-windows`, which kama refuses: a package's last segment is
its root module's name, so it is an identifier, and `-` is not one (packages.md). The maintainer chose `gdk_windows`
on 2026-12-09, kama's own suggestion for that refusal; a repository's name is not checked, so it keeps its hyphens.
The maintainer asked that the PC and console kits never be confused, so the name
follows Microsoft's own split. The public PC half is NuGet `Microsoft.GDK.Windows` (on `Microsoft.GDK.Core`; it was
`Microsoft.GDK.PC` through 2410) and installs under `<edition>\windows\`. The console half is the GDKX, the NDA-only
Xbox extensions under `<edition>\xbox\`. A private console package, when there is one, is `@kama/gdk_xbox`. Either
is a **platform package**, not bindings. It holds the target a game adopts, the run hook (`XGameRuntimeInitialize`
and `XGameRuntimeUninitialize` around `main`) and the step (`makepkg`, then the launch). The GDK's APIs a game calls
(Direct3D 12, GameInput, audio, users, saves, achievements, the store) are the engine's, by the line ruled
2026-12-03 above. Creating the repository is the maintainer's. Decisions 3 and 4 are still open.

**Decision 3's brief (2026-12-09), for rulings: where a game's own packaging inputs come from.**

*Measured at `0.9.1101`:*
- *What the step is handed.* `package <artifact> <out>` on the command line, and `KAMA_BUILD_TYPE`, `KAMA_TARGET`,
  `KAMA_TRIPLE` and `KAMA_STEP_ASSETS` in the environment. Nothing of the program's manifest reaches it, not even the
  `app.id`, `app.label` and `version` kama validates for Android and iOS.
- *What a PC package needs (probe P2, makepkg 2610).* The layout's root holds the executable, `MicrosoftGame.config`,
  and the PNGs the config names (store logo, 150×150, 44×44, splash). The config names the executable by its file name,
  an `Identity` (`Name`, `Publisher`, a four-part `Version`), and the display strings. Microsoft wants one config per
  GDK platform (Desktop, Xbox One, Scarlett).
- *Where the assets go.* The program's assets are staged in `<out dir>/assets`, which the program reads at run time and
  which kama hands the step as `KAMA_STEP_ASSETS`. A `select.TARGET` entry may name assets of its own.

*What others do:*
- **The GDK's own projects** keep `MicrosoftGame.config` as a file in the project, one per platform, with its logos
  beside it. Microsoft's MSBuild rules copy it into the output folder and run `makepkg localize` there
  ([packaging for PC](https://learn.microsoft.com/gaming/gdk/docs/features/common/packaging/overviews/packaging-getting-started-for-pc),
  [MicrosoftGame.config](https://learn.microsoft.com/en-us/gaming/gdk/docs/features/common/game-config/microsoftgameconfig-overview)).
- **Cargo** hands a build script `CARGO_MANIFEST_DIR` (the package's folder) and `CARGO_PKG_NAME`, `CARGO_PKG_VERSION`
  and the rest, and the script reads its inputs relative to that folder. Its packagers split two ways:
  - [cargo-wix](https://github.com/volks73/cargo-wix) keeps `wix/main.wxs` in the project. `cargo wix init` writes it
    once, and from then on it is the project's own file.
  - [cargo-bundle](https://github.com/burtonageo/cargo-bundle) reads `[package.metadata.bundle]`
    (`identifier`, `icon`, `resources`), a table Cargo itself ignores. Its README warns that the table's format may
    change.
- **.NET's MSIX** keeps `Package.appxmanifest` as a file in the project, and Go's fyne keeps `FyneApp.toml` beside the
  module. Flutter's `msix` package instead reads an `msix_config` table in `pubspec.yaml`, and writes the manifest from
  it.
- **kama itself**, for the platforms it packages: `app` holds the identity kama checks (`id`, `label`, `version`,
  `orientation`), and anything beyond those keys is a file the block names (`app.ios.plist`, `app.android.manifest`).

*The candidates:*
- **(a) The files ride in the program's assets.** Then the config and logos ship inside the folder the game reads at
  run time, on every target unless a `select.TARGET` entry splits them off. The step has to lift them out of it into
  the layout's root. That mixes packaging inputs with run-time data, and no prior art above does it.
- **(b) The program's folder, and its identity, in the step's environment.** This is Cargo's shape:
  `CARGO_MANIFEST_DIR` plus `CARGO_PKG_*`.
  - The platform package documents its own convention, such as `gdk/MicrosoftGame.config` with the logos beside it.
    That is cargo-wix's `wix/main.wxs` and the GDK's own project shape, and kama names no GDK file.
  - The identity kama already validates reaches the step resolved through `select`, `inherits` and a workspace. A step
    can then check the config's `Version` against `version`, or write a first config from `app` as `cargo wix init`
    does, without parsing kama.json itself.
- **(c) A keyed object in the program's manifest that kama does not interpret.** This is Cargo's `package.metadata`
  and Flutter's `msix_config`. It opens kama.json's closed key set to a table kama cannot check, so a misspelt key is
  silent. It re-encodes a format that already exists (the config's XML) as JSON. And a game's packaging would then be
  said in two places, the table and whatever files the table names.

- **(d) Settings the platform package declares and the program sets in its kama.json.** This is how Bazel rule
  attributes and Gradle plugin extensions work, and GitHub Actions' declared `inputs`. The package's target declares
  each setting its step takes, with a type and whether it is required. The program sets them on the entry that adopts
  the target. kama refuses an unknown setting, a missing required one and a missing file when it loads the manifest, so
  `kama check` and the editor catch a typo before any build. It resolves the paths and hands them to the step.

**Ruled 2026-12-09: (d), and the step reads its whole context from one file.** The maintainer asked for the project's
setup to stay in kama.json and for no environment variable that is not explicitly listed somewhere discoverable. (b)
hid the convention outside kama.json, and (c) could not be checked. So D's four variables (`KAMA_BUILD_TYPE`,
`KAMA_TARGET`, `KAMA_TRIPLE`, `KAMA_STEP_ASSETS`) retire into the same file, one channel for everything a step reads.
D shipped in `0.9.1096`, and only kama's own guards use it. Decision 4: deferred, as recommended.

**E3's build map (2026-12-09, read at `0.9.1101`), ruled as recommended 2026-12-09, with the names the maintainer
chose.** Sizes M. The code sites, all in `kama.driver.cpp`:
- *Parsing.* The target-entry parser (the `step`/`platformInclude` arms, ~5260) gains `packagerInputs`. An adopting
  entry takes `from`, `default` and now `packagerInputs` (the B ruling's closed list, ~5296). On a declaring entry
  each input is an object; on an adopting entry each is a value.
- *Checking.* `adoptTargets` (~7850) already reads the package's entry for every adopting target at every manifest
  load, so the check lands there and runs for `check`, `build`, `run` and the editor alike. Each input the program
  sets must be one the package declares, and of its type. Each required one must be set. A `file` or `folder` must
  exist, resolved against the program's kama.json with `validRelPath`'s rules, as `assets` is.
- *Handing over.* `runStep` (~13113) writes the context file and stops setting the environment. `buildStep` is
  unchanged.
- *Proof.* check-platform-hooks' stub packager reads the file instead of the environment, and gains the refusals.
  check-win32-games' stub declares a required `gameConfig` file and its packager copies it into the package. New
  xfails cover an unknown input, a missing required one and a missing file. docs/targets.md's section is rewritten
  around the file.

*Decisions, all ruled 2026-12-09:*
1. **Spelling: D's `step` becomes `packager`, and what it takes is `packagerInputs`.** The maintainer found `step`
   said nothing of what the folder holds, and rejected `settings` and `stepInputs` as unclear: what is set is the
   input to one program, the platform's packager, which packages a build and starts it. One key, declared where the
   target is declared and set where it is adopted. Declaring: `"packagerInputs": { "gameConfig": { "type": "file",
   "required": true, "about": "the program's MicrosoftGame.config" } }`. Setting: `"packagerInputs": { "gameConfig":
   "gdk/MicrosoftGame.config" }`. One concept, one name, as a Bazel attribute is declared by the rule and set by name
   in the target. D shipped in `0.9.1096` and only kama's own guards use it, so the rename breaks no project.
2. **Types: `file`, `folder` and `string`**, plus `required` (default false) and `about`, a line kama prints when it
   refuses. No default values, since a packager decides what an unset input means. Paths may not leave the program's
   folder, by the rule `assets` keeps. Numbers and booleans wait until a platform needs one.
3. **Discoverable.** A refusal lists every input the target declares, each with its type, whether it is required,
   and its `about`. The package's kama.json is the reference. A `kama query` listing waits for a consumer.
4. **The file and the command line.** kama writes `<out dir>/.kama-packager/context.json` and runs
   `<packager> package <context.json>` after an app's link, or `<packager> run <context.json> -- <args…>` for
   `kama run`. The file holds:
   - `buildType`, `target`, `triple`;
   - `artifact` (the program kama built), `package` (the folder to package into, or the one it made), `assets`;
   - `app` (`id`, `label`, `version`), for a kind `app` only;
   - `inputs`: each set input by name, a path made absolute.
   Everything but the program's own arguments in one place. It is JSON, which std reads (`JsonValue`, or a derived
   `Deserializable`). KR-338's generate step, ruled to be the same mechanism, takes its context the same way.
5. **A program's own declared target.** A program that declares its own packager has no one to set inputs for it,
   so `packagerInputs` values on its own declaring entry are refused. Its packager is its own code.
6. **Overrides.** A machine's own value goes in kama.local.json, on the target's entry there, and wins per
   input. No command-line flag sets one: a build reads its setup from the manifest and its local sibling, as every
   other project setting is read.

**E3 built in `0.9.1103`**, as mapped. A local value lands on the target's entry with no `from`, since kama.local.json
merges field by field over the adopted target. One defect D shipped is fixed with it: the package folder took the
project's name, so `-o out/game` packaged into `out/<name>.package`, and it is now named for the artifact. The proof:
- check-platform-hooks reads the context strictly through `JsonValue`: its seven keys, and `app` for an app alone. It
  sets inputs in kama.json and in kama.local.json, refuses a declaration there, and has `kama check` refuse an unknown
  input.
- check-win32-games' `XBOX` packager requires `gameConfig` and copies it into the package.
- xfails `packager_input_unknown`, `packager_input_required`, `packager_input_missing_file` and
  `packager_input_own_target`.

**`@kama/gdk_windows` seeded and proven on the Windows box, 2026-12-09, at `0.9.1111`.** It was seeded by
`kama seed`, beside the kama checkout. Since 2026-12-10 it is at `cosmic-canopy/kama-gdk-windows` (`main` = `857c514`,
tag `v0.1.0`), and kama `v0.9.1111`, the floor it declares, is a release with a Windows build. `kama publish --dry-run`
gives the same archive at `0.9.1111` and at `0.9.1118` (20 files, `sha256-e412e457…`). What is left is the registry
publish, which is the Mac's, since the registry lives there. Its parts:
- **Target.** `GDK_WINDOWS`, on `x86_64-windows-msvc`. It reads the GDK's `windows` headers and libraries through
  `$env{GameDKCoreLatest}` and links `xgameruntime`.
- **Run hook.** `c/run.cpp` calls `XGameRuntimeInitialize` before `main`. When that fails it prints the HRESULT and
  exits 1, and `E_GAMERUNTIME_DLL_NOT_FOUND` names a machine with no Gaming Runtime.
- **Packager.** It lays out `content` with the program, the config named by `gameConfig` and every image the
  config names. Then it runs `makepkg genmap` and `pack /pc`, with `/symbolpaths` set to the program's folder.
- **`run`.** It starts the program: a PC title needs no registration.

`examples/hello` ran end to end against GDK 2610:
- `kama check`;
- `kama build -o out/hello.exe`, which wrote the `.msixvc`, the symbol bundle and a passing validator log;
- `kama run`, which packaged into a temporary folder and printed the title's line, exit 0.

The first build exposed a defect, fixed in `0.9.1111`. On Windows a relative `-o` made the packager's path
relative, and cmd.exe split that path at its `/`. check-platform-hooks now builds with a relative `-o`.

makepkg reports that MSIXVC for PC titles is deprecated from October 2027, in favour of MSIXVC2. That is the
package's to adopt, since the packager chooses the format, and kama's contract does not change for it.

<a id="s5-stack-bound"></a>

### A computed stack bound per entry point (KR-336)

SPEC § *The stack* states each target's stack: 8 MiB for a 64-bit native `main`, 2 MiB on 32-bit, 256 KiB on wasm. The
one check a project can make is the C compiler's per frame (`-Wframe-larger-than=N -Werror=frame-larger-than` in its
`cflags`), and a frame guard does not bound a chain. **Measured `0.9.860`:** ten functions, each holding an
`InlineArray<int32>#(7000)` (28,000 bytes, under a 32 KiB guard) and calling the next, build clean on both targets;
natively the program prints `sum 45`, and under node the wasm build fails with "Stack overflow detected. You can try
increasing -sSTACK_SIZE (currently set to 262144)". Nothing at build time said so. On Windows the guard cannot be set
below about 132 KB at all once `std::fs` is imported, since kama's own path frames are 64 KiB by design
(`docs/platforms/windows.md`). A web game is where this bites: the browser's stack is the small one, and what overruns
it is a chain of systems, engine modules and kama's own calls, on a path someone happens to take.

**The ask, from a game engine on kama and seconded by another project as wanted but not blocking:** the worst-case
stack depth of each entry point (`main`, each isolate, each `parallel_for` worker, and each pool job once KR-3 builds
them), computed from the call graph with kama's runtime frames counted, reported against the stack the target states
with the chain that exceeds it, as `@noheap` reports a chain. A recursion leaves the bound unknown, which is KR-79's
*no recursion*; this is that property with a number on it. It needs each function's frame size, which only the C
compiler knows: clang's `-fstack-usage` writes it per function (`.su` files), and the call graph kama builds already
holds the edges. Indirect calls (a `fnptr`, a contract slot) bound only by their targets' maximum, as `--no-heap` treats
a contract slot. Open for the design pass: whether it is a property a program declares, a build report, or a target's default, which wants
KR-79's design pass first.

**What others do.** GCC's `-fstack-usage` writes each function's frame, and `-fcallgraph-info=su` (GCC 10) writes the call
graph beside it. Clang and emcc have `-fstack-usage`. A tool after the build sums the deepest path: GNATstack for Ada and C,
`cargo-call-stack` for Rust (on nightly's `-Z emit-stack-sizes`). No mainstream compiler refuses a program whose bound
exceeds the stack it was given.

**Measured on the Mac, 2026-11-07:** both C compilers kama drives write the sizes, host clang and emcc 6.0.13 for wasm, into
`<output>.su`. A `--release` wasm build of the same chain fails too, as `RuntimeError: memory access out of bounds`. At
`-O2` a callee the C compiler inlines is counted in its caller's frame and again in its own, so a sum over kama's graph
overcounts it: safe, but pessimistic. Two more questions for the design pass: how an inlined frame is counted (GCC's
call-graph file says, and clang has none), and that a bound belongs to a build, not to the source, since the sizes change
with target and optimization level.

**Asked to be scheduled, 2026-12-08, by the engine that reported it.** It now guards each frame at 64 KiB, a quarter of the
256 KiB stack its web build pins, a size chosen for the developers who will build on it: four frames at the guard fill the
stack where eight did at the old 32 KiB, and the computed bound is the check that lets a per-frame guard stay roomy.

**Ruled 2026-12-08 (the maintainer): scheduled, in NOW directly after KR-3's step 4, on the Mac.** A brief comes first: KR-79's
design pass settles the surface (a property a program declares, a build report, or a target's default; per function or per
build; how a contract slot and a `fnptr` cross it), and this bound is the first property built on it. After step 4 because
the bound counts each pool job, whose entry points the held `Job<R>` and `stack:` define.

<a id="s6"></a>

## 6. Concurrency — what is left above the primitives

The language primitives are done ([SPEC.md](SPEC.md#concurrency-)). The higher-level **job system and
event-loop scheduler are libraries** on them (Go/Erlang-style block-on-channel, deliberately **not**
`async/await` function-colouring) — see the engine track (§8) and
[WEB_FRAMEWORK_READINESS.md](WEB_FRAMEWORK_READINESS.md).

**The pool the job system is built from can now be sized to the machine** — `cpuCount()` plus
`parallel_spawn` shipped 2026-08-29 ([SPEC.md](SPEC.md#concurrency-)), so the library can construct itself
at the right width instead of hardcoding one. What remains for that row is scheduling, not spawning: a
fixed pool where one job blocks ties up 1/K of capacity no matter how K was chosen, and **head-of-line
blocking is the job system's problem to solve.**

- **General shared memory ("hybrid") stays out; one shape of it shipped (`0.9.730`–`0.9.733`).** Co-equal
  shared-memory threading is still not planned, because it reintroduces the hazard the model removes. What shipped is
  `Locked<T>`/`ReadWriteLocked<T>`: a lock that owns its value, reachable only inside a `borrow` window that can neither
  wait (`@parks`) nor take another lock — SPEC *Shared mutable state* — and `ConcurrentMap`, a map sharded over many
  (`0.9.736`, SPEC *A concurrent map*). The other seams stay as they are: `Atomic<T>`, immutable `Shared` and disjoint
  `parallel_for`.


<a id="s6-fibers"></a>

### Fibers and thread-per-core: blocking-shaped I/O for many connections (KR-3)

**The design is [docs/design/fibers.md](design/fibers.md)** (2026-10-22): what the tree has, what nine other runtimes
do, fifteen decisions each with a recommendation, the registration measurement, what this brief had wrong, and an
eleven-commit implementation map. In short: one isolate per core, each a cooperative fiber scheduler over its own
`Poller`; a fiber never leaves its isolate, so it needs no `Sendable` bound, no colouring and no `Pin`, and freedom
from data races keeps holding by construction.

**Ruled 2026-10-22: all fifteen as recommended**, each to be verified as it lands. By number, each argued in the design:
1. Thread-per-core with fibers, in std, as part of the isolate: the first `spawn fiber` makes an isolate a scheduler,
   and its `scope` runs it.
2. The switch: own asm per architecture on POSIX (measured on arm64 at about 21 ns a round trip, 25–35 times cheaper
   than `swapcontext`), the OS Fiber API on Windows, an unmodelled arch refused. Stacks are a 256 KiB reservation with
   a guard page, stated by `spawn fiber(stack:)`, with an overflow diagnostic.
3. **No park inside a lasting access to `Shared` storage**, a compile-time walk on `--no-heap`'s engine (`@parks`
   is the leaf). This replaces "exclusivity per fiber", which was inverted, and it leaves the switch nothing to save —
   amended 2026-10-25, building it (`0.9.743`): the leaf is a real fiber switch read off the call graph, since
   `@parks` now also marks waits that switch nothing (`println`), and the roots are every isolate entry, `main`
   included, whose reach includes a fiber spawn, since fiber 0 parks too (fibers.md decision 3, *As built*).
4. wasm: fibers over JSPI, which every engine now ships unflagged, as the second phase.
5. Two schedulers: per-isolate fibers for I/O, and a sized job pool for CPU work whose jobs may not park.
6. Registration, measured on epoll and kqueue (`bench/poller/`): readability edge-triggered once on both, and every other
   change batched into the next wait, so a park costs no system call. One-shot costs 8–13% on epoll, and an unbatched
   kqueue re-arm 6%. AFD stays one-shot. It is internal: the public `Poller` stays level-triggered.
7. Transparent: the same `TcpStream.read` parks on a fiber (Loom, Go, Eio), not Zig's explicit `Io` parameter.
8. Channels become fiber-aware, joins park, and regular files and DNS go to an offload pool (with KR-202); a pipe parks as a socket does (built `0.9.786`).
9. `spawn fiber f(b: …)`, the isolate's fn-plus-one-bundle. A `Fiber<R>` handle whose join yields `R` — amended
   2026-10-25: the join CONSUMES the handle, `R r = give f.join();` (Rust's `JoinHandle::join(self)`), so a
   second join is a compile error. A panic still aborts the process.
10. A fiber `spawn` may sit anywhere in its `scope`, which keeps a runtime list of live children (an accept loop).
11. A timer heap per scheduler (high-resolution on Windows, as Go did in 2024), per-operation deadlines, and
    cooperative cancellation as `Err(Cancelled)` — amended 2026-10-26: a socket deadline is Go's, an absolute
    `Instant` kept on the socket (`setReadDeadline`/`setWriteDeadline`/`setAcceptDeadline(at: Optional<Instant>)`, a
    `ConnectOptions` deadline through `connectWith`), persisting until reset and failing a late call even with data
    queued; one meaning on a thread (a one-socket poll for the time left). One `sleep`: `std::time::sleep` parks.
12. Cooperative. I/O is polled every N runs (Go uses 61), and there is a `yield()`.
13. Descriptor lifetime: DEL before close, deferred record frees, and deregistration on `give` — corrected
    2026-10-26: nothing runs at a hand-off (`Sendable` is a marker; a bundle is a byte copy), so the isolate that next
    uses or drops a socket registered elsewhere DELs it from that queue itself and hands the record back to its home
    scheduler, which frees it on its next turn. A duplicated descriptor shares the mode, so the POSIX fiber path passes
    `MSG_DONTWAIT`.
14. Sanitizer fiber annotations and an lldb OS plugin, in the first commits.
15. MCU and `@noheap`: parking allocates nothing; no park inside `@onPanic`. Fibers on bare metal are KR-233 —
    corrected 2026-10-26: a socket's first wait registers it, which allocates, and the `@noheap` walk is program-wide,
    so a program that runs fibers anywhere refuses `@noheap` socket I/O and `sleep` everywhere (KR-245), and since
    step 6 channel waits and joins, which reach the scheduler's timer heap and its loop.

Steps 1–6 shipped `0.9.737`–`0.9.751` (fibers.md §8 records each, and the as-built notes under decisions 1, 3, 7, 8, 9,
10 and 13). Step 5 was ruled 2026-10-26 and built `0.9.745`–`0.9.748` (fibers.md decisions 7, 11, 13 and 15): `Poller.wait`
parks too, on its own descriptor on epoll and kqueue and through step 7's offload pool on AFD and `poll(2)`; two fibers
on one socket came as `split` in `0.9.845`. Step 6 (`0.9.751`) made channels and isolate joins park, with no new surface.

**Step 7, where it starts (read 2026-10-27; re-probe before building).** Decision 8's third part: work that blocks and
has no readiness to wait on runs on a small per-process pool of threads while the fiber parks, and the pool's completion
wakes it through `kama_sched_wake`, the remote queue channels use since step 6. Nothing of a pool exists yet:
`parallel_for` spawns its isolates per call.
- **Regular files.** `File.read` and `write` are `kama_read`/`kama_write` (`lib/std/fs/fs.kama` ~475, ~487; `kama_os.h`
  ~2039 POSIX, ~399 Windows), and `read` of a regular file never reports `WouldBlock` on any OS. Which calls go to the
  pool is a decision: the data calls, and the metadata calls that can stall on a network filesystem (`open`, `stat`,
  a directory read).
- **DNS (with KR-202).** `std::net::resolve` (`lib/std/net/addr.kama` ~318) is `kama_resolve_host` (`kama_os.h` ~4209,
  `getaddrinfo` ~4226), which blocks for seconds and takes no timeout. On a fiber it parks while the pool resolves, and
  a deadline lets the fiber leave while the late answer is dropped, which is KR-202's shape.
- **`Poller.wait` on AFD and `poll(2)`.** `kama_poller_wait_parked` (`kama_os.h` ~4452) parks on the Poller's own
  descriptor where there is one (epoll, kqueue) and blocks the thread where `kama_poller_fd` is -1.
- **`offload(…)`.** A foreign C call that blocks stalls its core; decision 8 names an explicit
  `std::concurrent::offload(…)` that runs it on the pool, as tokio's `spawn_blocking` does. Its spelling is language
  surface and wants a ruling: a function taking an entry and one bundle, as `spawn` does, or a statement form.
- **Rulings owed before code:** the pool's size and growth (libuv's is 4 threads, `UV_THREADPOOL_SIZE`; tokio's grows to
  512 blocking threads), the `offload` spelling, which file calls go to the pool, and whether a thread with no
  scheduler keeps calling inline (the recommendation: yes, no pool hop where nothing else could run).

**Ruled 2026-11-04: KR-3 in full is next on the Mac, unhurried, over as many sessions as it takes.**
The aim is threading in a good place for its consumers, so no step is narrowed or deferred to finish sooner. A downstream
engine has asked for jobs, which is why it moved up, and that request does not outrank the design.
- **Scope:** steps 7 to 11, and what those decisions left unbuilt: KR-296 (decision 11), KR-297 (decision 12), KR-202 (inside
  step 7), zero-copy `sendFile` on Windows (inside step 8, shipped `0.9.903`), and closing KR-255 on step 9's rerun. The other rows of the fibers arc stay queued.
- **Who:** step 8 and step 7's `Poller.wait` over AFD belong to the Windows box, since this Mac could only test them through
  CI. The Windows box also holds defects and blockers meanwhile.
- **Order:** one brief for both pools' spelling first, then step 9, then 7, 10, KR-297, KR-296 and 11. The order is not critical
  to correctness: step 9 relies only on steps 4 and 6, both shipped. Writing the one brief is what keeps it from costing the
  design anything. **What it costs:** building 9 first is untried, and the process-wide thread start and stop written for it
  gets adapted for 7.
- **Where the job pool lives:** kama code in `std::concurrent` (`lib/std/concurrent/`), not a package, since its no-park rule is
  in the compiler. `spawn job` beside `spawn` and `spawn fiber`, or a library call, is the brief's question: KR-255's record
  only sketches the first.

**Written 2026-11-04: [the pools' brief](#s6-pools), rulings owed.** **That brief must also answer,** from a game engine on kama that runs the subsystems of a frame phase in parallel, with the
compiler proving their access (reported 2026-11-04, each reproduced on `0.9.844`):
1. **Handing out work must be cheap enough for a barrier per phase.** `parallel_for` starts and joins its threads on every call.
   Measured on `0.9.844` (release, M4 Mac, 1,024 elements, the minimum of 5 runs of 1,000 calls): 15 µs at 1 worker, 23 at 2, 33 at
   4, 70 at 10, 100 at 16. The reporter measured far more on Windows (`0.9.793`): 0.15 ms at 1, 1.34–1.38 at 16, 1.83 at 20. A dozen
   barriers a frame at 16 workers is 7% of a 60 Hz frame on the Mac, and all of it on Windows.
2. **The pool must run borrowing work.** Decision 5's unit is "a `Sendable` job", moved in, and a moved job cannot borrow a frame's
   stores, so the proof the compiler gives `scope` and `parallel_for` would be lost where the performance is, leaving `UnsafePtr`.
   The ask: a `scope`'s children and a `parallel_for`'s workers run on the pool's threads, as Rayon's `scope` does. **This reopens
   decision 5** ("`parallel_for` stays the data-parallel layer"), and may leave `spawn job` with little to do: the pool could be
   what the existing forms run on. It also has to answer what a child loses by not being an isolate on its own thread: its stack
   (`spawn(stack:)`), per-thread state, and how a panic ends it.
3. **No heap allocation per hand-out.** `parallel_for` under `@noheap` is refused ("heaps a per-worker argument bundle"), and the
   reporter wants allocation up front, with `@noheap` as the proof.

And children sharing a read-only borrow (shipped `0.9.858`), a `spawn` over several places (shipped `0.9.859`) and KR-315 (parts chosen at run time)
are the same design: what a child may borrow from a phase's data, and what proves it. **Not settled here:** when the reporter first
needs the pool, which it leaves to a measurement, so it does not set the order on its own. How the job-entry rule identifies a job is
this brief's as well, if `spawn job` survives.

<a id="s6-pools"></a>

### The job pool and the offload pool: one brief (KR-3)

**Status: brief written 2026-11-04 on `0.9.845`, revised 2026-11-05 on `0.9.850`, measured on Windows 2026-11-05 on `0.9.852`. Ruled 2026-11-05: all 17 decisions as recommended below, each option named here refused.
The game engine that asked audited it the same day, on `0.9.852`: nothing in it conflicts with a design the engine has decided, its answers to KR-326 and KR-327 are in those rows, and its needs are added to KR-320, KR-325, `trySend` (built `0.9.1106`) and KR-79.** It answers what `s6-fibers` left to
it, for
step 9 (the job pool) and step 7 (the offload pool) together, with readers sharing a `const ref`, a `spawn` over several places and KR-315. Everything marked *measured* comes from
`bench/jobs/` and can be rerun, the compiler's half from `bench/jobs/probes/` (the readers' scratch patch landed in `0.9.858`); results are in
`docs/benchmarks/jobs-*.tsv`. Everything else says *predicted*.

**Revised 2026-11-05, after the maintainer asked whether this still fits a general-purpose language.** It did not, in three places,
all shaped by the frame loop that prompted the brief: decision 5 refused a `parallel_for` that reads a file, decision 4 made a process
multi-threaded before `main`, and decision 7 took away per-worker state with nothing in its place. Decisions 4, 5 and 7 change,
decisions 2, 8, 14 and 15 are corrected, and decisions 16 and 17 are new. `cpuCount()`'s limits (Linux `0.9.852`, Windows `0.9.855`) and KR-325 came out of the same probes, and so did a data race `parallel_for` let through, fixed in `0.9.851`.

**What changes from what was ruled or said, plainly.**
- **"Jobs must not park" (decision 5, ruled 2026-10) goes in part.** A job may wait on the OS, and may not wait on another task. That
  ruling was for a separate job pool; moving `parallel_for` onto the pool would have carried it onto every data-parallel loop.
- **Decision 5 is reopened and two of its sentences go.** "`parallel_for` stays the data-parallel layer" goes: it runs on the
  pool. "Its unit
  is a `Sendable` job" goes: the unit is a record on the caller's stack, and it may borrow.
- **Decision 5's "a channel the job completes" contradicts its own rule.** `Sender.send` reaches a fiber switch (measured below),
  so the no-park
  rule refuses it. A fiber waits at a `scope`'s brace instead, which needs no channel and no heap.
- **What the maintainer was told is wrong in one part.** "A library in `std::concurrent`, with `spawn job` as a possible language
  form" becomes: the pool
  is kama code in `std::concurrent`, and `spawn job` is a language form it cannot do without (decision 2).
- **KR-255's `Job<uint32>` sketch is replaced** by the `scope` above; the held `Job<R>` remains for work that outlives a block
  (decision 3).

**The answer, in one example.** A frame phase: tasks that differ, then an even split. Every borrow is proven at compile time; no
line of it allocates.

```kama fragment
fn void step(ref World w, float32 dt) {
    scope {                                                  // the brace is the barrier
        spawn job integrate(p: ref w.pos, v: ref w.vel, dt: dt);   // writes pos, reads vel (`const ref` in its signature)
        spawn job steer(a: ref w.ai, v: ref w.vel);                // reads vel too: two readers share it
        spawn job mix(e: ref w.emitters);
    }
    parallel_for (ref Chunk c in w.chunks, chunks: cpuCount() * 4) { c.settle(); }
}
```

The bytes of `parallel_for`, today and proposed (the first is what `0.9.845` emits; the second is predicted):

```c
// today: per worker, a heap bundle, a heap control block and a thread
kama_isolate_t __pfh0[__pfk0];
for (int __pfw0 = 0; __pfw0 < __pfk0; ++__pfw0) {
    kama_kama_pf_arg0* __pfa0 = kama_alloc(sizeof(kama_kama_pf_arg0), _Alignof(kama_kama_pf_arg0));
    __pfa0->slice = View__slice(&__pfv0, __pff0, __pfc0, "win.kama", 8);
    __pfh0[__pfs0++] = kama_isolate_spawn(&kama_kama_pf_tramp0, __pfa0);
}
for (int __pfj0 = 0; __pfj0 < __pfs0; ++__pfj0) kama_isolate_join(__pfh0[__pfj0]);

// proposed: one record on this frame, and no allocation
kama_kama_pf_ctx0 __pfx0 = { __pfv0, __pfch0 };
std__concurrent__poolRun(&kama_kama_pf_chunk0, &__pfx0, __pfk0);
```

#### What was measured

**The prototype is `bench/jobs/pool.c`,** a prototype of the hand-out path, not the runtime: records on the forker's stack; a
hand-out from a thread outside
the pool is one group on a list, its chunks claimed by a `fetch_add`; a fork on a worker goes on that worker's fixed Chase-Lev
deque. TSan-clean in every
combination of spin, help and shape. A checksum over the work has to agree across every arm in a round: 0 disagreements in 1,372
runs (M4).

**A phase with real work: microseconds per barrier, once every 1.39 ms (12 in a 60 Hz frame), workers idle between.** M4 (4P+6E),
7 rounds interleaved, median, p99 in
brackets, the pool sized to the machine at 10 threads. The serial cost is 59 µs in the first table and 1,004 µs in the second.

| chunks | `parallel_for` today | pool, 50 µs spin | pool, 2 ms spin | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` |
|---|---|---|---|---|---|---|
| 2 | 62 (75) | **47** (50) | 68 (243) | 51 (55) | 60 (85) | 54 (62) |
| 4 | 73 (102) | **38** (55) | 41 (128) | 78 (155) | 108 (166) | 104 (150) |
| 10 | 102 (125) | **39** (56) | 22 (104) | 108 (166) | 109 (170) | 98 (157) |
| 16 | 134 (159) | **36** (60) | 20 (66) | 105 (171) | 102 (169) | 88 (163) |
| 40 | 307 (362) | **38** (60) | 18 (97) | 101 (171) | 102 (166) | 81 (162) |

| chunks | `parallel_for` today | pool, 50 µs spin | pool, 2 ms spin | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` |
|---|---|---|---|---|---|---|
| 2 | 547 | **524** | 772 | 529 | 535 | 529 |
| 4 | 328 | **304** | 448 | 352 | 383 | 379 |
| 10 | 281 | **260** | 224 | 295 | 291 | 270 |
| 16 | 279 | **235** | 231 | 266 | 283 | 256 |
| 40 | 361 | **209** | 203 | 247 | 255 | 232 |

CPU burned beyond the one core the caller spins on, at 10 chunks and the shorter phase: today 0.2 cores, pool 0.4, **2 ms spin
8.6**, Rayon 0.5-0.7.

**What it does to a frame.** Twelve of the shorter phases at 10 chunks: today 1.22 ms (7.3% of 16.7 ms), pool 0.47 ms (2.8%),
Rayon 1.30 ms. An ideal split of the same work is 0.07 ms.

**Four things this says.**
1. **Long spinning is a loss, and that is what lets a pool be simple.** A 2 ms spin gets the best median at 10 chunks and over on
   short phases, 18-22 µs against 36-39, by burning 8.6 of 10 cores
   continuously. It loses outright at low chunk counts (772 against 524 at 2), and its p99 reaches 1,687 µs. libgomp's default
   spin is 300,000 iterations for the same reason, and a GCC
   report (PR 43706) records it slowing work that shares its cores. The recommendation is a 50 µs spin and no knob (decision 6).
2. **A static split is set by the slowest thread.** At 1 ms and 10 chunks on 4P+6E nothing is near the ideal 100 µs, and 40 chunks
   on the same threads take 209 µs against 260, which says a chunk on a slower core
   holds the barrier (inferred from that, not measured per core). So the count a hand-out states is a real decision, and more
   chunks than threads must be cheap, which they are not today (361 µs at 40, thread per chunk). See decision 13.
3. **A hand-out stops paying for itself below about 40 µs of work on this machine.** The 59 µs phase settles at 38 µs however many
   chunks it has, where an even split would reach 6, so about 30 µs goes to waking sleeping workers
   (inferred). That is the OS's wake, and only spinning avoids it. A phase below it should run serially, which `chunks: 1` states
   at no cost (0.3 µs).
4. **Rayon is ahead in one shape, and it is stated.** Back-to-back barriers with no work and the caller already on a worker: 0.1
   µs at 2 chunks and 2.8 at 10, against the pool's 2.1 and 3.9 from outside
   it, with workers spinning throughout. From outside the pool, where a frame loop lives, Rayon takes 12.5 and 14.8 µs. On
   recursive forks the pool ties: fib(36) forking down to fib(10) takes 4.10 ms on 9 workers
   against Rayon's 4.03 on 10, and 4.26 on 9. A bare central list lost this by 100 times (441 ms) on the first attempt, which is
   why workers have deques.

**Linux arm64, with OpenMP and Go** (a VM of 6 vCPUs, not nested, 5 rounds, median, 820 runs, 0 checksum disagreements; `bench/run
jobs`). Serial 57 µs, then 1,009 µs:

| chunks | `parallel_for` today | pool, 50 µs spin | pool, 2 ms spin | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 2 | 87 | **59** | 52 | 84 | 117 | 87 | 58 | 75 |
| 4 | 98 | **54** | 32 | 90 | 135 | 97 | 45 | 67 |
| 6 | 142 | **55** | 26 | 92 | 142 | 57 | 97 | 60 |

| chunks | `parallel_for` today | pool, 50 µs spin | pool, 2 ms spin | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 2 | 580 | **557** | 672 | 583 | 624 | 589 | 538 | 652 |
| 4 | 367 | **359** | 380 | 387 | 424 | 395 | 312 | 413 |
| 6 | 388 | **368** | 280 | 396 | 412 | 346 | 359 | 424 |

**Where the pool is behind here, and it is stated:** OpenMP at 4 chunks, by 20% and 15%, and at 2 chunks by 3%; Rayon's `scope` at
6 chunks and 1 ms, by 6%. I do not know why OpenMP leads at 4 and not at 6 (97 against 55): a team the size of the hand-out wakes
nobody it does not need, which is the first thing to look at when this is built. *Answered by step 2's gate (build map item 5):
OpenMP wakes every thread it will use at once, where this pool woke two and let them wake more; the pool now wakes a group's
workers at once when it can use three or fewer, and meets OpenMP at 4 chunks.* Go is close on short phases. On recursive forks
the pool leads, 3.56 ms against Rayon's 5.38 (*corrected by the gate: that was gcc's leaf, not the pool. gcc turns one of fib's
two calls into a loop and `pool.c` was built by gcc, where kama and Rayon build with LLVM; against each arm's own serial fib the
pool trails Rayon, KR-363*), and a short phase barely gains from sleeping workers in this VM (54 µs against 57
serial), where a wake crosses a hypervisor. Bare metal is unmeasured.

**wasm under node** (`jobs-wasm.tsv`, 5 rounds, main on a pthread as a browser build runs it): a phase of about 60 µs serial takes
322 µs today at 4 chunks and 58 on a pool; with no work, 243 and 2.4. So a pool removes the cost and gains no speed on a phase
that short, the same floor as above.

**Windows, where the reporter's numbers are worst** (`jobs-windows.tsv`: Windows 11 on an AMD Ryzen AI 9 465, 10 cores and 20
threads, Balanced power plan; `0.9.852`; msys2 UCRT64's gcc 16.2, Rust 1.99 and Go 1.27; 7 rounds, median, p99 in brackets, 1,988
runs, 0 checksum disagreements; the pool sized to the machine at 20 threads, parked on `WaitOnAddress`). Serial 74 µs, then 917 µs:

| chunks | `parallel_for` today | pool, 50 µs spin | pool, 2 ms spin | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 2 | 262 (459) | **91** (194) | 98 (2,051) | 93 (202) | 98 (207) | 84 (190) | 102 (242) | 94 (239) |
| 4 | 389 (583) | **66** (126) | 145 (2,054) | 75 (142) | 93 (155) | 77 (150) | 97 (183) | 85 (234) |
| 10 | 713 (1,022) | **59** (129) | 144 (2,045) | 108 (201) | 124 (237) | 107 (201) | 96 (184) | 78 (190) |
| 16 | 1,047 (1,405) | **59** (128) | 138 (2,038) | 107 (238) | 119 (245) | 117 (247) | 115 (204) | 75 (184) |
| 20 | 1,252 (1,704) | **59** (118) | 163 (2,048) | 103 (232) | 118 (258) | 115 (245) | 129 (218) | 74 (203) |
| 40 | 2,405 (3,083) | **58** (122) | 152 (2,038) | 112 (273) | 125 (288) | 127 (340) | 206 (342) | 78 (213) |

| chunks | `parallel_for` today | pool, 50 µs spin | pool, 2 ms spin | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 2 | 739 | **638** | 756 | 598 | 587 | 592 | 638 | 623 |
| 4 | 632 | **351** | 435 | 382 | 385 | 389 | 428 | 459 |
| 10 | 766 | **199** | 295 | 242 | 259 | 240 | 223 | 251 |
| 16 | 1,088 | **167** | 348 | 212 | 219 | 208 | 205 | 235 |
| 20 | 1,330 | **151** | 227 | 201 | 211 | 202 | 201 | 225 |
| 40 | 2,491 | **136** | 280 | 199 | 207 | 191 | 251 | 208 |

**What it says.**
1. **The reporter's number is the thread start, and the pool removes it.** `parallel_for` today costs about 65 µs a chunk here with
   no work (650 µs at 10 chunks, 1,071 at 16, 1,275 at 20, 2,499 at 40), 9.4 to 10.7 times the M4's, which is what was predicted;
   the reporter's 1.34-1.38 ms at 16 and 1.83 at 20 on `0.9.793` are the same slope on another machine. Twelve of the shorter phases
   at 10 chunks take 8.55 ms today, **51% of a 60 Hz frame** (7.3% on the M4); on the pool 0.71 ms (4.3%), Rayon 1.29, OpenMP 1.15,
   Go 0.94. An ideal split is 0.09.
2. **The pool with a 50 µs spin leads every phase from 4 chunks up, and stays flat as chunks pass threads:** 58-59 µs on the shorter
   phase from 10 to 40 chunks, where Rayon takes 103-127, OpenMP 96-206 and Go 74-78; 136-199 µs on the 1 ms phase against 191-259
   for the others. On the shorter phase its p99 is the lowest in every row from 4 chunks: 118-129 µs, where Rayon's is 142-155 at
   4 chunks and 201-340 from 10.
3. **A wake costs about 50 µs here, against about 30 on the M4** (inferred as there): the shorter phase settles at 58-59 µs from 74
   serial, where an even split would reach 4-7. So a hand-out pays for itself above about 60 µs of work on this machine, and
   `chunks: 1` below it.
4. **A 2 ms spin loses outright,** to the 50 µs spin in every row of both tables (138-163 µs against 59 on the shorter phase from 10
   chunks), and to Rayon in most of them, its p99 at 2.0-2.6 ms
   throughout, burning 17.5 of 20 hardware threads. On the M4 it won the median from 10 chunks; here every spinning worker shares a
   core with another hardware thread, the caller's among them, so spinning slows the work it waits for (inferred, not measured per
   core). Decision 6's 50 µs and no knob hold more strongly on this machine than on the one that chose them. *Not borne out by
   the gate's rerun here (2026-11-16, `s6-pools`): on today's `pool.c` a 2 ms spin wins the median from 2 chunks, 64 µs against
   120 at 2 and 33 against 54 at 10, burning 17 to 19 threads, with a p99 of 658 µs at 16. Decision 6 stands on the burn; what
   the spin buys here is KR-396.*
5. **Where the pool is behind, and it is stated:** at 2 chunks, Rayon's `scope` by 8% on the shorter phase (84 against 91) and
   Rayon by 7-9% on the 1 ms phase (587-598 against 638), with Go 2% ahead there; and back-to-back barriers with no work, where
   Rayon with the caller on a worker takes 1.1 µs at 2 chunks and 5.0 at 10, and Go 1.9 and 3.6, against the pool's 5.4 and 8.9
   from outside it (Rayon from outside, 15.1 and 16.4). **Recursive forks:** the pool leads, fib(36) forking down to fib(10) in
   2.46 ms on 20 threads against Rayon's 3.59 (*doubtful since step 2's gate: `pool.c` was built by gcc here too, whose fib leaf
   is 1.75 times clang's on Linux arm64. Rerun 2026-11-16 with `nested-serial`, every leaf built by LLVM: the pool trails,
   kama 5.86 times against Rayon's 7.52, KR-363*).
6. **What each burns** beyond the caller's core, at 10 chunks on the shorter phase: today 0.9 (its thread starts), pool
   0.3, 2 ms spin 17.5, Rayon 0.0-0.5, OpenMP 0.0, Go 0.1. The CPU is the child's `GetProcessTimes`, as `run.py` reads it on Windows.

`kama#2` against `kama`, paired by round: median 0.998, every pair within 0.79-1.28 but two, both in round 2, of unknown cause (a
monitor of other processes' CPU covered rounds 3-7 and found none over a quarter core): one run of each took three times its usual
(1,192 µs against 385, 1,647 against 720), and no median moves. Go's arm reads QueryPerformanceCounter on Windows, as Rust's `Instant` and the C arms' `clock_gettime` do: Go's own monotonic
clock there advances with the timer interrupt, and read a barrier as 0 µs or a whole tick.

**On a phone, measured 2026-11-13 (KR-281's P7; the record and its conditions are in [`s5-ios`](#s5-ios)).** These
phases ran inside a 120 Hz display tick on an iPad (M1, 4P+4E), back to back, 12 a tick. Decision 6's 50 µs spin and
the `cpuCount()` size hold there. By the kernel's energy estimate the pool spends less than the serial frame in every
arm (3.85 J against 5.70 a block on the 1 ms phase), because it spreads the work onto the E cores. What does not hold is
the workers' QoS. Darwin starts them at `default`, below the main thread's `user-interactive`, and on the short phase
that leaves them at 2.21 ms a tick against 1.04 at the caller's QoS. On the M4 the QoS changes nothing.

#### What a child loses by not being an isolate on its own thread

| | a `spawn` child today | a job on the pool | evidence |
|---|---|---|---|
| its stack | stated, 8 MiB by default, `stack:` raises it | **nothing lost**: 8 MiB by default, `stack:` runs it on a pooled stack through the switch KR-3 already owns | measured: 100,000 frames over 50 MiB on a 64 MiB stack, 26-50 ns a job; overflow reports through the guard page |
| module `static`s | a fresh copy at the initialiser | **refused**: a job cannot reach one (decision 7) | measured: `main=7 first=100 second=100` |
| a panic | aborts the process | **nothing lost**: aborts the process | read: `kama_panic` |
| `@onPanic` | per thread | **nothing lost**, and a hand-out stays refused inside one (decision 9) | measured: refused today only because it allocates |
| the `Shared` access record and the lock record | per thread | **nothing lost**: a chunk's writes to its elements consult neither, and it cannot name another thread's `Shared` | read from the emitted C and the `Sendable` gate; re-probe with ASan when built |
| waiting on another task | allowed, and hangs if that task is queued behind it | **refused** where the graph can see it (decision 5) | measured, per call, below |
| waiting on the OS | allowed | **allowed**, and it holds one worker until it returns (decision 5) | measured: `probes/parfor_files.kama` compiles and runs today |
| running fibers | allowed | **refused**: no scheduler on a pool thread | by the same walk |

#### The audit against GOALS.md

| decision | #1 library in kama | #3 alloc | #3a-c safety, kinds | #4 one way | #5 explicit | fits practice? |
|---|---|---|---|---|---|---|
| 1 what runs on the pool | yes | none per hand-out | unchanged | **one** data-parallel form | `spawn job` greppable | **no on one point:** a source break on what `parallel_for` may do |
| 2 a language form | the pool yes, the proof no | — | the proof stays safe | a third `spawn` word beside `fiber`, and decision 15 is a fourth | yes | yes, as `spawn fiber` |
| 3 held `Job<R>` | yes | heap, visible, refused under `@noheap` | `Sendable` moved | same shape as `Fiber<R>` | yes | yes |
| 4 one process pool | yes | at its first hand-out; up front when `@noheap` code hands out | — | one | **partly:** started implicitly, at a hand-out the program wrote | yes for hosted programs, as Rayon, Java and OpenMP; before `main` under `@noheap` |
| 5 no waiting on a task | — | — | proof of no hang, not of no stall | — | names the chain | yes, the walk kama already has; the OS wait is every pool's answer |
| 6 what a barrier does | yes | none | — | one per caller kind | — | yes |
| 7 statics refused | — | — | stronger than the isolate's | — | names the chain | **no:** other pools give per-worker state; decision 16 answers the need instead |
| 8 `stack:` kept | yes | a stack per stated size, cached | guard page | one clause | yes | yes |
| 9 panic | — | — | a new refusal, to stay sound | — | — | yes |
| 10 shared readers | — | — | same proof `parallel_for` rests on | no new spelling | **partly:** the signature says `const`, as a call's does | yes |
| 11 several places | — | a stack record | each place judged alone | removes a rule | yes | **no:** rewrites "the bundle is the boundary" |
| 12 chosen parts | — | none | checked at run time, as `xs[i]` | no new API | the index is visible | yes |
| 13 `chunks:` | — | — | — | — | the name says what it is | a rename, 26 fixture files, no peer |
| 14 pool in kama | **yes** | — | a bounded `unsafe` seam | — | — | **no:** every sibling seam is C, and measured no slower; no private OS symbol |
| 15 offload pool | yes | a stack record, or held | — | same family, and its line against `spawn` is the thinnest here | greppable | yes |
| 16 bind a chunk | — | none | a view, as the element's is | one more binding on one form | the chunk is in the source | yes: `par_chunks`, OpenMP's split |
| 17 a view to a job | yes: parallel algorithms in std | none | prefix rule on the host | — | yes | yes: `split_at_mut` |

No goal is traded against the best measured answer anywhere here. Where the pool is behind another runtime is stated above.

#### The decisions

**Decision 1 — what runs on the pool.**

| | pool form | a thread form beside it | a pool job may block? |
|---|---|---|---|
| Rust | Rayon `scope`, `par_iter` | `std::thread::scope` | yes, and it stalls a worker |
| C++ | TBB, OpenMP | `std::thread` | nothing checks |
| Java | parallel streams on the common pool | `Thread`, virtual threads | through `ManagedBlocker`, which may add a spare thread |
| C# | `Parallel.For` on the thread pool | `Thread` | the pool adds threads when starved, and Microsoft's guidance is not to block |
| Unity | `IJobFor` | managed `Thread` | nothing checks |
| Go | one scheduler for everything | none | yes: a blocked goroutine costs little |

**Every language with a pool but Go keeps a thread form beside it. Why:** a thread may wait for another, and a sized pool's job waiting
on a queued sibling hangs. Go can do without because its scheduler adds threads around a blocked goroutine. So `spawn` stays `std::thread::scope` and `parallel_spawn`
stays a thread per element, and neither moves.

**Recommended: `parallel_for` moves to the pool, and `spawn job` is new.** `parallel_for` already forbids what a pool cannot do:
"an element may not wait on another element's progress" (SPEC), and `parallel_spawn` is already where to go
if it must. Moving it silently speeds every existing use.

- **Option A (recommended). Sacrifice:** a source break, in four parts, and the count below does not measure them, because no peer has
  a `parallel_for` in code at all: the corpus cannot say what a general program does here.
  1. A body may no longer wait on another task (decision 5). SPEC already forbids it, unchecked, and it hangs; a bounded `send` to a
     consumer on its own isolate is legal today and does not hang, and it is refused too.
  2. `workers: 64` no longer runs 64 blocking calls at once: `chunks: 64` runs as many as the pool has threads. **This one compiles
     and goes slower,** so the rename in decision 13 is what makes a reader look at it. Many waits at once are fibers, or
     `parallel_spawn` over workers draining a channel.
  3. A body may not reach a module `static` (decision 7).
  4. A body may not call through a plain `fnptr` (decision 5).

  In-tree, after the rename: 0 of 13 fixtures (14 sites read one by one; `fiber_isolate_join` sleeps in one, which now passes;
  `isolate_stack` states `stack:`, which decision 8 keeps; none touches a module `static`).
- **Option B: `parallel_for` stays and a pooled twin arrives. Sacrifice:** two data-parallel forms, and the one that looks obvious
  is 2.6 times slower on a real phase and 33 times on a trivial one, at 10 chunks. GOALS #4.
- **Option C: `spawn` moves too, whenever the walk proves it waits on nothing. Sacrifice:** a debug `send` silently moves a task
  off the pool, a performance cliff with no text at the site. GOALS #5.

Consistent with practice on everything but the break, and pre-1.0 allows it.

**Decision 2 — a language form, not a library call.** A `ref` cannot be stored (GOALS 3e), so a safe library cannot hold a borrow in a
queue. `std::thread::scope` and `rayon::scope` rest on lifetimes, which kama rules out on purpose. **Closures are not the reason, and
this paragraph first said they were:** a closure in kama would capture by move or by `Shared` (§2's verdict, 2026-09-07) and add no
borrowed capture, so adding them would leave this decision where it is. What the lack of them costs here is a named function per
task, and a functor type for a library's own algorithm: `probes/parfor_functor.kama`, a generic `parMap<F: Mapper>` carrying state,
runs today with a direct call. TBB began in that shape. The proof lives in `scope`, so the form has to as well. A library spelling means `UnsafePtr`, and the compiler's proof
stops there, which is what the reporter asked to avoid. **Recommended: `spawn job`, contextual as `fiber` is (the lexer's
lookahead),
so `job` stays usable as a name.** A direct statement of its `scope`, as an isolate's is, so the count is read off the block and
the records sit on the frame; a count known only at run time is `parallel_for`. **Sacrifice:** a third `spawn` word, and a job in
a loop is refused where a fiber's is allowed. Four
artifacts, as every grammar change.

**Decision 3 — the held form.** `Job<R> j = spawn job decode(a: give asset); … R r = give j.join();`, the shape of `Fiber<R>`, for
work that outlives a block: decode started in one frame and collected three later, which is Unity's `JobHandle`. A moved
`Sendable` bundle, on the heap, refused under `@noheap` where it
is seen. A join runs the job on the spot if no worker has taken it. **Verdict: scheduled,** after the scope form. **Sacrifice:**
one more type; a long held job occupies a worker that a barrier may want, which is the priority question below.

**Decision 4 — one process pool, started at its first hand-out.** *Revised 2026-11-05: this first recommended starting it before `main`
in any program holding a form.*

| | pool | when its threads start | who sizes it |
|---|---|---|---|
| Rayon | global, plus any you build | first use | `build_global`, `RAYON_NUM_THREADS` |
| Java | `commonPool`, plus any you build | first use | a system property |
| OpenMP | one, per team | first region | `OMP_NUM_THREADS` |
| Unity | one | engine start | `JobsUtility.JobWorkerCount`, lowered while running, up to a maximum |
| Go | one scheduler | **in every program, before `main`:** *measured,* 5 threads at `main` with `GOMAXPROCS` 6 (Go 1.27.3, Linux arm64, 6 vCPUs), and more on demand | `GOMAXPROCS`, settable while running |

- **A (recommended): at the first hand-out, or at `setJobThreads(count: n)` if the program calls it first.** `cpuCount()` threads counting
  the caller; `count: 1` makes every form run on its caller, in order, so one binary can run serial and parallel. **A program whose
  `@noheap` code reaches a hand-out starts the pool before `main`,** since that code cannot, and the walk knows it from what the
  program says: `@noheap` already means "allocate before here". **What it gives:**
  - A program that never reaches a form at run time pays nothing, and a program sizing the pool first starts nothing twice.
  - A process stays single-threaded until it does otherwise. *Measured* (`probes/before_main/`): `unshare(CLONE_NEWUSER)` succeeds
    single-threaded and answers `EINVAL` with one other thread, which is why a Go container runtime does that work in a C constructor
    (runc's `nsexec`); a thread started before `fork` is gone in the child (5 threads, then 1); and a sandbox applied per thread
    (seccomp without `TSYNC`) would miss threads already running.
  - **wasm pays far more than native, and only if it uses the pool.** *Measured under node:* the first thread takes 13 ms, and ten more
    take 8-15 ms on the caller and 66-77 ms until all run (4 runs), against about 15 µs a thread on the M4. Before `main`, every page holding
    a form anywhere would pay that at load. Browsers are unmeasured.

  **Sacrifice:** a thread start the program did not spell, at a hand-out it did: about 150 µs at 10 threads here, and about ten
  times that on Windows, where a thread's start and join measured 9.4-10.7 times the M4's (`jobs-windows.tsv`), and 8 MiB reserved per thread with a few pages touched. One load and a branch
  on every hand-out (*predicted* under a nanosecond). A program that wants the cost elsewhere calls `setJobThreads` at its start.
- **B: before `main` in any program holding a form (the first recommendation). What it gives:** no cold first hand-out, and one rule, not
  two. **Sacrifice:** everything A lists, in every run of every program whose code holds a form, including a package's rarely taken path.
  Go is the precedent, and runc's constructor is what that precedent costs.
- **C: a pool handle passed to each form. Sacrifice:** a parameter through every signature, the shape decision 7 refused from Zig,
  and a library cannot parallelize inside without asking for one.
- **Rejected: a hand-out under `@noheap` on an unstarted pool runs on its caller.** No heap, but a loop silently serial because a start
  was forgotten, which is the cliff option C of decision 1 was refused for.

**The bytes** (*predicted*): the hand-out above, behind `if (!started) poolStart();`, and with no branch at all when the program starts
the pool before `main`. Both arms keep the walk honest: the start is reached only where it may allocate.

**To build with it, none of it in the first version of this brief:** workers start with every asynchronous signal blocked, so a signal a
program expects on its own thread does not land in a worker, and `SIGSEGV` and `SIGBUS` stay open for the overflow handler. `pthread_atfork`
returns the child's pool to unstarted, as `kama_fiber.h` already registers one. Priorities (a long held job competing with a barrier)
are **not in this design**: KR-320 holds that verdict, since a pool has to exist before a priority can be measured. **The pool's size rests on
`cpuCount()`, which counts what the process may use, on Linux since `0.9.852` and on Windows since `0.9.855`.**

**Decision 5 — a job may not wait on another task; it may wait on the OS.** *Revised 2026-11-05: this first refused anything that reached
`kama_fiber_switch`.* That refused the plainest parallel program there is, and the probe says so: `probes/parfor_files.kama`, a
`parallel_for` calling `readFile` per path, compiles and runs today, and `readFile` reaches a switch (`probes/reach_readfile.kama.refused`
names the chain). It would have had no replacement before step 7, and kama alone in the table in decision 1. One rule was covering
two different harms:

| a job waits on | what it costs the pool | can it hang the pool? |
|---|---|---|
| another task: a channel, a join | every worker can end up waiting on work queued behind it | **yes** |
| the OS: a file, `sleep`, a socket | one worker, until the call returns | no: the call returns without the pool's help |

**Recommended: the walk's leaves are the task waits,** `kama__channel_park`, `kama__isolate_park`, `kama_isolate_join`, `kama_sched_scopeWait`
and a fiber's join, on the lock walk's `kRuntimeWaits`. A job entry is identified as a thread entry is, by its trampoline's prefix
(`__kama_job_`, with `kama_kama_pf_tramp`). A contract call is judged against every implementer. A nested pool form is no wait, since the
waiter takes work.

| a job may | refused |
|---|---|
| `println`, `logInfo`, allocation, `monotonicNow`, `Atomic`, a `Locked` window, `tryRecv`, **`File.read`, `readFile`, `sleep`, `TcpStream`, `Poller.wait`** | `Sender.send`, `recv`, `recvTimeout`, an isolate's join, `spawn fiber` |

- **Why any rule, when Rayon has none:** projects report deadlocks from a job waiting on what a waiting worker's frame holds, and Java and C#
  add threads to cover it. kama has a whole-program walk, and a refusal naming the chain beats a hang. It also turns SPEC's unchecked "an
  element may not wait on another element's progress" into a compile error, where today it hangs in silence.
- **`trySend` moves into scope,** as a job's only send (built `0.9.1106`). A `Locked` collection is the other way out.
- **A blind call (`fnptr`, a bound function) is refused,** as both existing walks refuse it, with `@noparks fnptr` on the named type as the
  way through. On the model of `@noheap fnptr`, the marker is part of the type and checked where a function is bound to it: a proof,
  not a promise. **Sacrifice:** a table of plain function pointers needs the marker; contracts and generics need nothing.
- **Sacrifice of the rule:** what October's ruling gave. A job that blocks holds a worker in silence: a frame can stall on a slow read, and a
  fiber parked at a brace waits longer, since it takes no chunks. The width is the pool's, so a hundred slow requests are fibers, not
  `chunks: 100`. **A program that wants the proof asks for it per function, with KR-79's *no blocking syscall*,** which is that row's own
  example and now has a use; until KR-79 ships, nothing offers it. **Stated residuals,** as `Locked` states its own: a job blocked on
  a socket or pipe whose other end is another job, or a fiber at a brace, hangs; so does a foreign C call that waits on one; a spin on an `Atomic`.
- **Option: refuse every park (the first recommendation). Sacrifice:** no file, no `sleep` and no socket in any `parallel_for`, a
  rule no other language has, for a harm that is a stall and not a hang. It is the right proof for a frame loop and the wrong default for
  a language.
- **Not in this design: a spare thread when a job blocks,** as Go, Java and C# have. Rayon has none. Reopened on a measurement.

**Decision 6 — what a barrier does, by who is waiting.**

| caller | does | why |
|---|---|---|
| a fiber | parks, and takes no chunks | a chunk would stall every other fiber on its core, on a 256 KiB stack; the last chunk wakes it through `kama_sched_wake` (*predicted*: one park and one wake on top) |
| a thread outside the pool | takes its own chunks, then waits | helping others risks a long stranger under a short join. Its own chunks alone rule out a deadlock: nothing waits on a chunk nobody took |
| a worker (a nested form) | takes work of its own tree; an idle worker any (*amended `0.9.904`*) | it ruled "any work", or it idles with work about, as Rayon's does. Any work let a chunk of another isolate's tree, waiting in the OS on this tree's caller, hang both; isolated, `pool.c` measured no cost in any shape, and kama 3% on a fine-grained recursion (`s6-pool-recursion`) |

A bounded 50 µs spin before sleeping, with no knob: a knob was rejected above on the numbers, and a caller that wants workers hot
can call a phase more often. **A verdict on the knob: a non-goal,** reopened on a measurement where 20 µs a barrier matters more
than 8.6 cores.
**Rayon's real deadlock cannot happen here:** a waiting worker picks up a job that needs a lock its own frame holds (reported
against Rayon repeatedly), and kama already refuses a join inside a lock window at compile time (`checkLockWindows`). The pool's
wait joins that list.
**A job never runs on a fiber** (a fiber never helps, a job cannot start one). The walk needs no cut for it now that its leaves are task
waits. **Sacrifice:** nesting piles frames on a worker's stack, as Rayon's does.

**Decision 7 — module `static`s: a job cannot reach one, and decision 16 replaces what that took.** A chunk may run on the caller, so it
would see *main's* copy and could change it, on one chunk out of k; on a worker it would see whatever the last job left. *Measured
today:* a `spawn` child starts at the initialiser, and a `parallel_for` worker has its own copy for all its elements
(`probes/parfor_scratch.kama.refused` printed `1 4 1 4 main=0`, and is refused since `0.9.885`), **which is what per-worker scratch is today, and the first version of this decision
took it away with "pass it in, one per chunk", though `parallel_for` has no way to pass one.** Unity's own documentation says jobs get no
protection here and that it intends to prevent it by static analysis. **Recommended: refused, read or write, by the `@foreignEntry` walk,
naming the chain,** so a job's result cannot depend on which worker ran it. In std that touches one static, `uuid.kama:58` (so a job cannot
make a v7 UUID until that is carried in). **Sacrifice:** a library that keeps a `static` cannot be called from a job. **Option: per-worker
statics, as every other pool has (`thread_local!`, `threadprivate`). Sacrifice:** a result that depends on scheduling, which is the bug a
world hash exists to catch, and one chunk on main's copy unless the caller's chunks move too.

**Decision 8 — `stack:` is kept.** `spawn job(stack: n) f(…)` and `parallel_for (…, stack: n)` run on a stack of that size on a
pool thread, through `kama_fiber_switch`, with its guard page and handler. **Measured** (`kama_fiber.h` from C, on a 64 MiB
stack): 100,000 frames deep, 26 ns a job with a kept stack, 50 ns freed to the idle list, ASan-clean. Rayon has only a pool-wide
`stack_size`, so kama is alone here, **because** it owns a switch and a Rust
library does not (the `stacker` crate is the nearest). The overflow message names the job's clause. **Sacrifice:** a mapping per
stated size, on Windows through the Fiber API (*unmeasured there*), and **it inherits KR-238:** where shadow stacks are enforced, on Linux
x86-64, the switch refuses with a message, so a stated stack that works on a thread today would refuse until that row ships. **Option: refuse `stack:`, send deep recursion to `spawn`.
Sacrifice:** `isolate_stack` and the clause go, for nothing measured.

**Decision 9 — a panic, and `@onPanic`.** A panic aborts the process on any thread, unchanged. **A new refusal:** a hand-out
inside an `@onPanic` region stays refused. Today that holds only because `parallel_for` allocates (*measured*); once it does not,
a `longjmp` past the barrier would leave workers holding pointers into a dead frame. It goes on the region's walk, with an xfail.
**Sacrifice:** none anyone had.

**Decision 10 — readers share (shipped `0.9.858`).**

| | what shares a read | what makes a type safe to |
|---|---|---|
| Rust | `&T` across `thread::scope`, Rayon | `T: Sync`, a second trait, since `Cell` is `Send` but not `Sync` |
| Swift | any `Sendable` | one protocol, with `@unchecked` for a class that locks |
| Unity | `[ReadOnly]` on a container | the safety system, at run time |
| C++ | anything | nothing checks |

**Kama would have one contract where Rust has two. Why that is right here:** Rust needs `Sync` because safe code can mutate
through `&` (`Cell`, `RefCell`). In kama `const` is deep: *measured*, a write through `const this` is refused, through an `Owned`,
through a collection, and through a non-`const` method. The only safe interior mutability is `Atomic` and `Locked`, which are safe
to share. And **`parallel_for` already rests on this:** *measured,* eight workers
reading one captured `Sendable` resource through a `const fn` compile today and are TSan-clean. Readers sharing adds no new exposure; it
removes an inconsistency.

*Measured with a scratch compiler (the conflict test in `isolatePrep` reads the parameter's constness and a reader passes another
child's freeze, about a dozen lines):* two readers of one place, and a reader of a place beside a reader of its field, are
accepted; eight readers each making 200 passes over a `DynamicArray`, a `Map` (`get` and `valuesConst`) and a `string` are
TSan-clean; and these stay refused: writer beside reader in both orders, a whole-place reader beside a writer of its field, a
write in the scope body, and a type that is not `Sendable`. A scan of `lib/std` found no `const fn` that writes through `unsafe`.
**Recommended: `Sendable` alone, no new spelling, and the message fixed** (it calls a read a write). `c: const ref c` stays
unparsed: the signature says it, as a call's does. **Stated rule:** an `unsafe` body writing under a `const fn` of a `Sendable`
type must make that write safe to race; `parallel_for` already asks that, unstated. **Sacrifice:** `ref` at the call site does not
show that the child only reads.
Size S. Consistent with practice. **Shipped `0.9.858`, one step wider than the patch:** a reader child passes every freeze
whose holder only reads (another reader, a window over a `ConstView`, a `foreach` that writes nothing, a `match` arm reading
in place), and one whose holder may write refuses it by name, where it had said "growing or reseating".

**Decision 11 — several places (shipped `0.9.859`).** `spawn integrate(p: ref this.pos, v: ref this.vel, dt: dt);`. "One parameter because the
bundle *is* the boundary" protects nothing for a borrow: `parallel_for` already passes every capture as its own `ref`, in a
generated record. **Recommended: an entry takes any number of parameters, for every `spawn` form:** each `ref` held to the prefix
rule as its own child, each `give` to its own `Sendable` gate, and a value copied in, which today needs a `const ref`.
**Sacrifice:** SPEC's rule is rewritten, and a generated record replaces the one pointer, on the frame for a scope child and on
the heap for a held one. **Option: borrows only, a moved bundle stays single. Sacrifice:** a job cannot take a moved buffer and a
borrowed table together, for nothing the rule protects. *Predicted* to cost nothing at run time: a record the same size as the
arguments. **As built, one correction:** "on the frame for a scope child" holds for an isolate child only, whose record sits beside
its handle until the join, one allocation fewer than the moved bundle's box. A fiber child's record is boxed, as a moved fiber
bundle always was: the spawn only queues the fiber, and in a loop the next pass would overwrite a frame record before it ran
(`fiber_several_args` holds that down). One `ref` parameter still passes the place's address, with no record. Building it found
a compiler crash, fixed with it: `spawn w();` against an entry with no parameters read a parameter that was not there, in both
forms, on every version to `0.9.858`; it is now legal.

**Decision 12 — KR-315, parts chosen at run time.** **This differs from the plan's lean,** a checked "pick" type: it needed a new
view kind and a sorted index list, and a smaller answer does more.

- **A fixed set of tasks:** `spawn step(col: ref cols[i]); spawn step(col: ref cols[j]);` is accepted over a contiguous std
  container, the indices checked distinct when the scope runs, trapping as `xs[i]` traps; constant equal indices refused at
  compile time. The body may not touch `cols` until the brace, as for any child. Rust's `get_disjoint_mut` answers a `Result`;
  kama's index already traps, so this reads as an index does.
- **A count known only at run time:** `parallel_for (ref Column c in cols, chunks: n) { if (!c.wanted(region)) { continue; } … }`,
  which exists today, and which cheap chunks make balance. Rayon's `par_iter_mut().filter()` is the same shape.

**Sacrifice:** a trap, not a compile error, when two indices are equal; a program that cannot rule that out checks first. A user
`operator[]` is excluded, since it could map two indices to one element. **Seen, no ask yet:** `parallel_for` binds an element,
not an index, so a system over two stores needs both in one element: KR-322.

**Decision 13 — `workers:` becomes `chunks:`.** On a pool the clause no longer starts anyone. `workers: 40` on 10 threads runs 10
at a time, and 40 is what balances an uneven machine (*measured* above), so the name would lie. Still mandatory, still capped by
length. **Sacrifice:** a rename across 26 fixture files and the docs; no peer has one. **Option: keep the word. Sacrifice:** a
name that says the opposite of what a reader needs. Rayon's `with_min_len`, Unity's `innerloopBatchCount` and TBB's grainsize each
state a size, not a count; kama keeps a count, since `cpuCount() * 4` is what is meant, and the size follows from length.

**Decision 14 — the pool in kama, and what that needs.** The ruling put it in kama code while every sibling seam is a C header.
*Measured* (`bench/jobs/pool_kama.kama`, the fork path on `Atomic`, `UnsafePtr` and a module `static`, with no C): fib(36) takes
**4.165 ms against the C arm's 4.151**, and 3.26 against 3.41 with one worker. **So the ruling stands, and it costs nothing
here.** It needs two things `Atomic` lacks: **`wait` and `notify`** (C++20's, on futex, `__ulock` and `WaitOnAddress`), which is
useful public surface anyway, and a seq-cst fence, which it can do without. The module loads only for a program holding a form, as
`spawnsFiber` gates fibers, or importing `Atomic` would start threads. **On macOS, no private symbol:** nothing in the tree calls `__ulock_*` today, and this would have been the first, in every binary with a
form, in the way of KR-281's App Review. **Recommended:** `os_sync_wait_on_address`, public since macOS 14.4 and iOS 17.4, weak-linked, and
under it a hashed table of `pthread` condvars, as libstdc++ does where it has no futex. **Sacrifice:** a slower wake on macOS 14.0-14.3
(*unmeasured*), and an arm CI's macOS 26 runs only when forced. **Option: raise the floor to 14.4. Sacrifice:** those users. The
prototype in `bench/jobs/` uses `__ulock_*`, which is fine for a bench. *Refined 2026-11-07 by step 2's W3 (below):* each thread sleeps
on its own word, or below 14.4 on its own condvar, queued in one table keyed by address.

**Decision 15 — the offload pool (step 7).**

| | threads | grows | |
|---|---|---|---|
| libuv | 4 by default, at most 1024 | no | shared by file and DNS work |
| tokio | up to 512 | yes, idle ones exit | "very large by default", for I/O that cannot be async |
| Java | spare threads up to 256 | by `ManagedBlocker` | |
| Go | up to 10,000 | yes | |

- **Spelling, for step 7's ruling: `spawn offload f(…)`, the same family and the same reason as decision 2,** as a scope child or
  a held `Offload<R>`. **Its line against `spawn` is the thinnest in the vocabulary:** on a fiber, a `spawn` child's join already parks
  (SPEC, `fiber_isolate_join`), so `spawn` already runs a blocking call off a fiber. What `spawn offload` adds is reuse and a cap, without
  which a thousand fibers each blocking on one call are a thousand threads. The pool itself is needed whatever this word is, for files and DNS. It may block on anything, since that is its purpose, and a fiber parks at the brace. It holds no job's
  rule; only `spawn fiber` is refused, since it has no scheduler.
- **Separate threads from the job pool,** since its work blocks. **Sacrifice, stated:** up to cores (I/O) + cores (jobs) + the
  offload pool's in one process.
- **Size: grows on demand to a cap, and idle threads exit,** tokio's shape: 512 on 64-bit, 64 on 32-bit and wasm,
  `setOffloadThreads(count:)` to change it. *Unmeasured:* the cap is a precedent, not a number from here.
- **Which calls: all of a regular file's, data and metadata,** on a fiber; DNS with KR-202; `Poller.wait` on AFD and `poll(2)`
  (the Windows box's). **A thread with no scheduler keeps calling inline:** nothing else could run.

**Decision 16 — `parallel_for` may bind a chunk, new 2026-11-05.** Per-chunk state is what a general data-parallel form lacks once statics go:
scratch memory, and any sum.

```kama fragment
parallel_for (ConstView<int32> part in xs, chunks: cpuCount() * 4) {
    int64 s = 0;                                       // this chunk's own, on its stack
    foreach (const ref int32 e in part) { s = s + cast<int64>(e); }
    total.fetchAdd(delta: s);                          // one add per chunk
}
```

*Measured:* a body binds an element today, so a sum is an `Atomic` add per element, because a write to a captured local is refused. Over
10,000,000 `int32` on the M4, `--release`, 7 rounds interleaved, min (`probes/parfor_atomic_sum.kama`): **a serial loop takes 0.57 ms, and
`parallel_for` with `Atomic` takes 268 ms, 468 times slower** (the serial loop vectorizes; the gap is not all contention). The binding did
not parse through `0.9.890`; it ships in `0.9.891`, where the same sum takes 0.35 ms (build map item 4).

| | a chunk | per-worker or per-chunk state | a reduction |
|---|---|---|---|
| Rust (Rayon) | `par_chunks_mut` | `for_each_init` | `fold`, `reduce` |
| C++ | TBB's `blocked_range` | `enumerable_thread_specific` | `parallel_reduce`, OpenMP's `reduction` |
| C# | `Partitioner` | `localInit` | `localFinally` |
| Go | a slice per goroutine | a local | by hand |

**Recommended: bind a chunk, and no reduction clause.** One binding answers scratch and reduction both, where a clause answers one and needs a
list of operators. std can then offer `parallelReduce` as an ordinary generic function over a functor, as `parfor_functor` shows. The
lowering already holds the slice (*predicted:* the same bytes, the body run once per chunk). **Sacrifice:** a second binding on one form, four
artifacts, and a result that follows `chunks:` if the body is sensitive to where a chunk ends. **Option: `reduction:` and `init:` clauses.
Sacrifice:** two clauses and an operator list, for less. Size S-M, and it belongs beside KR-322, which reshapes the same binding. Early exit
needs nothing new: `break` stays refused, and an `Atomic` flag with `continue` skips what is left.

**Decision 17 — a view may go to a scope child, and `splitAt` makes two, new 2026-11-05.** Recursive fork-join over data is the other half
of what a pool is for: parallel sort, merge, reduce. The brief's `fib` proves the pool does it, and **safe kama cannot write it over data:**
*measured,* a `View` is refused as a `spawn` argument, as a borrow for a window the child could outlive (`probes/view_to_spawn.kama.refused`;
until `0.9.859` it was refused for not being `Sendable` and not being given), and
by `ref`, since a view is already a borrow (`probes/view_ref_to_spawn.kama.refused`), and `View.slice` is `unsafe`.

```kama fragment
fn void sortPar(View<int32> v) {
    if (v.length() < 4096) { sortUnstable(v: v); return; }
    isize m = partition(v: v);
    borrow v.before(at: m) as l, v.after(at: m) as r {          // two disjoint views, safe: the spelling wants its design
        scope { spawn job sortPar(v: l); spawn job sortPar(v: r); }
    }
}
```

**Recommended: a view parameter on a scope child, its element `Sendable`, held to the prefix rule through the host it borrows; and a safe split
giving two views in one window.** Rayon's is `rayon::join` over `split_at_mut`; Java's `ForkJoinTask` passes indices over one array, with no
proof; Cilk spawns over pointers. For every `spawn` form, with decision 11. **Sacrifice:** the `borrow` window's rule that one host gives one
view grows a named exception. Size M?, *predicted*, and only the pool form needs it first. **Option: leave it out. Sacrifice:** a parallel sort is
`unsafe`, in std and in everyone's code.

#### The whole vocabulary, once this is built

| you want | reach for | runs on | may wait on | count known | what it costs |
|---|---|---|---|---|---|
| many things waiting at once: connections, timers | `spawn fiber` | this thread, taking turns | anything; a wait parks it | any, in a loop too | a pooled stack; about 8 KiB touched |
| one even split of a container | `parallel_for` | the job pool | the OS | at run time | nothing per hand-out |
| a few different CPU tasks, or a recursion | `spawn job` | the job pool | the OS | written in the block | nothing per hand-out; `Job<R>` a heap block |
| one blocking call, without stalling a fiber | `spawn offload` | the offload pool | anything | written in the block | a queue; `Offload<R>` a heap block |
| a thread of its own: a service, its own statics, a scheduler | `spawn` | a new thread | anything | written in the block; held as `Isolate` | a thread start |
| one thread per worker, running beside the code after it | `parallel_spawn` | a new thread each | anything | the container's length | a thread start each |

`scope { }` is every child's barrier. Between them: `Channel`, `Atomic`, `Locked`, `ReadWriteLocked`, `ConcurrentMap`. Six forms, **four spelled
`spawn`, where the first version of this brief said "a third `spawn` word" and did not add `spawn offload`.** Rust has about seven across three
libraries (`thread::spawn`, `thread::scope`, tokio's `spawn` and `spawn_blocking`, Rayon's `spawn`, `scope` and `par_iter`). Go has one, on
growable stacks and a runtime that adds threads, and sits behind the pool on barriers above.

#### What this does not close, and what it touches

**Not measured, and owed before any of this ships as a claim about general programs.** Every shape above is a short barrier or a recursion.
The build's gate adds: long jobs (seconds), where the pool should only match; two isolates sharing the pool; a job blocked on a file while
others wait; bare-metal Linux, and Linux on x86-64 (Windows on x86-64 is measured above). *Step 2's gate measured the first three on the M4
and Linux arm64 (build map item 5), and Windows reran it 2026-11-16; bare-metal Linux and Linux on x86-64 stay owed by the Windows box.*

| row | what changes for it |
|---|---|
| KR-79 reachability properties | gains a use: a proof that a job does no OS wait is its *no blocking syscall*. `@noparks` is one more hardcoded walk for it to absorb. The engine that asked would add one for replay: a simulation step reaches no outside input (no clock, file, socket, environment, `cpuCount()` or OS randomness) |
| KR-238 CET | a job's `stack:` inherits its refusal (decision 8) |
| KR-245 `@noheap` per isolate | unchanged in kind; a hand-out under `@noheap` on a fiber isolate parks at the brace, which is to be walked with it |
| KR-255 CPU bursts | closes on the rerun |
| KR-265 virtual clock | must not advance while a job or an offload is out, the trap tokio's paused clock has with `spawn_blocking` (*predicted*) |
| KR-296 cancellation | a cancelled fiber still waits at its brace, since a job holds its frame |
| KR-312 deadlock report | a fiber at a brace is not stuck while a job is out; a job blocked on the OS looks the same as one running |
| KR-322 `parallel_for` index | reshapes the same binding as decision 16: design them together |
| KR-233 fibers on bare metal, KR-19 | no threads there: `count: 1` is the natural meaning, unprobed |
| KR-24 hot reload | a held `Job<R>` may run code an unload removes (*predicted*); a `scope` child cannot outlive its brace |
| KR-281 and Android: phones and headsets | P and E cores, and battery against a 50 µs spin, unmeasured; KR-281 needs decision 14's public wait |
| KR-35 VM | `Atomic.wait` joins what a second back end must provide; the pool itself comes along in kama |
| KR-25, KR-26, KR-309 the engine's packages | their consumers; nothing here names them |
| SPEC, `agents/AGENTS.md`, `docs/agents.md`, tree-sitter, the Zed and Helix pins | *Concurrency* rewritten, `workers:` gone everywhere, `spawn job` in every grammar |

Rows that stay independent of this brief: KR-254, KR-317, KR-297, zero-copy `sendFile` on Windows (shipped with step 8), KR-202 (with step 7). New from this review: `cpuCount()`'s Windows half (a defect, fixed in `0.9.855`) and KR-325 (a thread cannot be named, pinned or prioritized, and there is no verdict on `Condvar`, `Semaphore`, `Barrier` or `Once`). KR-326 (an arena-backed store cannot reach a task, which `spawn job` meets too) and KR-327 (no single-threaded wasm build of a program holding a form) carry the engine's answers from its audit (above).

#### Build order, once ruled

Each with fixtures on native, san, TSan and wasm, mutation-tested, behind a measured gate against the arms above.
1. Done: readers sharing a `const ref` (`0.9.858`) and a `spawn` over several places (`0.9.859`), each useful alone.
2. Done: `Atomic.wait` and `notify` (`0.9.871`), then the pool in `std::concurrent` and `parallel_for` on it, `chunks:`, decision 16's chunk binding, the
   `@noheap` proof and the `@onPanic` refusal (`0.9.884` to `0.9.891`, and the wake in `0.9.898`), behind the gate in step 2's build map, item 5.
3. Done: `spawn job` (`0.9.1049`), decision 17's views (`0.9.1061`–`0.9.1062`) and `stack:` (`0.9.1090`). Its build map, with the two rulings
   it needed (2026-11-28), is below step 2's.
4. The arena's own soundness, checked since `0.9.1107` (ruled ahead of KR-326, 2026-12-09); KR-326's design; `trySend` and `sendTimeout`, built `0.9.1106`; KR-315's element places; the held `Job<R>`.
5. Rerun `skew:12` with the burst offloaded, which closes KR-255, in its new shape: `scope { spawn job mix(b: ref buf, into: ref h); }`.
6. Then step 7, 10, KR-297, KR-296, 11, as ruled. KR-296 inherits a constraint: a cancelled fiber still waits at its brace, since
   a job holds its frame.

#### Step 2 begins: `Atomic.wait` and `notify`, ruled 2026-11-07

Decision 14 ruled where a sleeping thread's wait comes from:
- the public `os_sync_wait_on_address`, weak-linked;
- a condvar below macOS 14.4;
- no `__ulock_*`.

The surface itself is W1 to W6 below, **ruled as recommended on 2026-11-07**. The first draft had W1 to W5. Re-probing it
before the ruling changed four of them, and each correction is stated where it lands.

Measured by `bench/jobs/wait.c` and `bench/jobs/wait_cxx.cpp` (the C++ library as shipped) on an Apple M4 with macOS 26.4:
the median of 7 to 9 interleaved rounds. Linux and Windows are not measured yet; both files build on Windows, `wait.c`
with `-lapi-ms-win-core-synch-l1-2-0` under zig.

| arm, ns | a notify nobody waits on | a hand-off: a round trip, both threads awake | CPU beyond the table's on a 50 µs wait |
|---|---|---|---|
| libc++'s `atomic::wait`, as shipped | 3.2 | 68 | +9.3 µs |
| the OS's wake on the cell, every time | 94.7 | 1,807 | |
| the cell, plus a waiter count per bucket: libc++'s mechanism without its spin | 0.9 | 1,783 | |
| the table, no spin | 1.1 | 1,825 | 0 |
| **the table, polling the cell for up to 1 µs first (W6)** | **1.1** | **60** | **+1.7 µs** |
| the table, polling 4 µs, then yielding to 64 µs: the shape libc++ documents | 1.1 | 62 | +48.5 µs |
| the table, each thread asleep on its own condvar: below macOS 14.4 | 1.1 | 1,951 | |

**The first draft claimed parity with C++ from the cell-plus-count row, which never spins.** libc++ itself hands off 27
times faster than the table without a spin, because it polls before it sleeps. W6 answers that.

What it is for, the pool's idle worker and its fork:

```kama fragment
Atomic<uint32> epoch = Atomic.make(value: 0);
uint32 seen = epoch.load();
seen = epoch.wait(whileEquals: seen);     // a worker with nothing queued sleeps until the epoch moves
epoch.fetchAdd(delta: 1);                 // a fork
epoch.notifyAll();
```

| | wait | wake | timeout | cells | a green thread |
|---|---|---|---|---|---|
| C++20 `std::atomic` | `wait(old)`, no early return | `notify_one`, `notify_all` | none; P2643 proposes `try_wait_for` and `try_wait_until` (adoption not confirmed here) | every `T`, through a proxy word where the OS cannot wait | — |
| Rust | none in std; the `atomic-wait` crate's `wait(&AtomicU32, u32)` may return early | `wake_one`, `wake_all` | none | 32-bit | — |
| Zig `std.Thread.Futex` | `wait(ptr, expect)`, may return early | `wake(ptr, max)` | `timedWait` | 32-bit | — |
| JavaScript `Atomics` | `wait(ta, i, v, t)` answers `"ok"`, `"not-equal"` or `"timed-out"`; refused on a browser's main thread | `notify(ta, i, count)` | relative | 32 and 64-bit | — |
| Go | none on atomics | — | — | — | the runtime parks goroutines in a semaphore table keyed by address |
| Java, Swift | none on atomics; Java parks a thread with `LockSupport.park` | — | — | — | — |

**W1: the surface.** Ruled:

```kama fragment
public fn T wait(T whileEquals)                                          // the first other value it loads; never early
public fn Result<T, WaitError> waitUntil(T whileEquals, Instant deadline)
public fn void notifyOne()
public fn void notifyAll()
```

`WaitError` is `@nonExhaustive`, with the one variant `TimedOut`, so KR-296's `Cancelled` is additive.

- An early wake stays inside, as in C++, so a caller writes no loop.
- The value seen is returned, which saves the reload every caller makes.
- **The deadline is an `Instant`,** which is decision 11's ruling for sockets, for decision 11's reason: a relative
  timeout restarts on every call. `wait` returns at the first change, so a caller waiting for anything more specific
  loops by construction. With a `Duration`, this countdown would wait up to 50 ms for each worker that checks in:

  ```kama fragment
  Instant by = monotonicNow() + Duration.fromMillis(ms: 50);
  uint32 left = pending.load();
  while (left != 0) {
      match (pending.waitUntil(whileEquals: left, deadline: by)) {
          case Ok(value: now): { left = now; }
          case Err(error: e): { return Result::Err(error: e); }
      };
  }
  ```
- **It answers a `Result`, not an `Optional`.** A discarded `Optional` compiles without a word, while a discarded `Result`
  is refused (probed on `0.9.860`), so a timeout cannot go unseen. `recvTimeout` answers a `Result` too: the first draft
  said its `Optional` "follows `recvTimeout`", and it did not.
- There is **no `waitExplicit`**. The load that ends a wait is one instruction under either order: on Apple's arm64 it is
  `ldar` seq-cst and `ldapr` acquire, and on x86-64 a plain `mov` for both (compiled 2026-11-07). A weaker order would
  save one load's ordering next to a 1.8 µs sleep, which is inferred, not measured.

**Sacrifice:** `recvTimeout` takes a `Duration` and `waitUntil` an `Instant`, so a reader meets both shapes. A one-shot
timeout writes `monotonicNow() + d`, as a socket's deadline does. There are two waits where C++20 has one.
**Option: `Optional<T> waitTimeout(Duration)`. Sacrifice:** a timeout that can go unseen, and a loop whose bound
restarts at every change. **Option: every write notifies. Sacrifice:** a fence on every atomic write in every program,
which no peer pays.

**W2: every `Atomic<T>`, compared bitwise as `compareExchange` is.** That is the integers, `bool`, the floats and
`UnsafePtr`. The OS can wait on 4 bytes on Linux, 4 or 8 on Apple and wasm, and 1 to 8 on Windows. W3 makes the width
irrelevant, since no waiter sleeps on the cell. A change and a change back between two loads goes unseen, as in C++; an
epoch counter cannot meet that. **Option: 32-bit cells only, refused at the call as `fetchAdd` is on a `bool`,** as Zig,
Rust's crate and the futex do. **Sacrifice:** a `bool` flag or a 64-bit counter cannot be waited on, and a limit of one
platform becomes a limit of the language.

**W3: a waiter sleeps in one table keyed by the cell's address, never on the cell.**
- Every waiter, thread or fiber, queues in a bucket of a fixed table and sleeps on its own word.
- A notify reads the bucket's waiter count, and stops there when it is zero: a hash, a `dmb ish`, one load and a `cbz`.
- The table is 256 buckets of one cache line each, under `kama__xlock`: `os_unfair_lock`, `SRWLOCK` or a
  `pthread_mutex_t`. That is 16 KiB of zeroed static storage, which the emitter defines once in every hosted program
  that imports `Atomic`. It adds no bytes to the file and touches no page until something waits or notifies. The first
  draft said "only a program that waits", which overstated it.

Against libc++'s mechanism, the table costs 0.2 ns on an idle notify, and 2.4% on a round trip that sleeps. With W6, a
hand-off does not sleep. C++ waits on the cell because a thread is the only thing in C++ that waits. kama also has fibers,
which cannot sleep in the OS, and a cell wait would need a second path for them. Go's semaphore table, WebKit's
ParkingLot and Rust's `parking_lot` took the table for the same reason. Without the count, every idle notify is a system
call, which is why `pool.c` carries a `WAITER` bit of its own.

One mechanism answers four needs:
- a fiber (W4);
- every width (W2);
- macOS before 14.4: the word a thread sleeps on becomes its own condvar, 7% slower here. That was measured on 26.4;
  14.0 to 14.3 themselves are not measured;
- no private symbol.

**This refines decision 14 and does not reverse it.** The weak-linked `os_sync_wait_on_address` and the condvar beneath it
are still the two ways a thread sleeps. What changes is that the thread sleeps on its own word rather than the cell, and the
condvar is the thread's own rather than a hashed one.

**Option: wait on the cell where the OS can, use a proxy word elsewhere, and keep a separate list for fibers. Sacrifice:**
three paths, each with its own tests, to win 2.4% of a sleep.

**W4: on a fiber, `wait` parks the fiber.** On an isolate that runs fibers, the waiter record holds the fiber, on the
fiber's stack, and `notify` wakes it with `kama_sched_wake` from any isolate, under the bucket's lock, which is what keeps
the fiber alive through the wake. That is the channel's design (KR-3 step 6), with the cell's address as the queue.
Without it, a fiber waiting on a cell its sibling sets hangs the thread, since the sibling never runs. Go parks every
wait. Wasm has no fibers until step 10, so a waiter there is a thread. **Sacrifice:** a notify that finds a fiber pays
the scheduler's remote wake.

**W5: what the walks make of it.**
- `wait` is marked `@parks` at its seam, as every std wait is, so a lock window refuses it, as it refuses `recv`.
- It is a switch on a fiber (W4), so the park rule sees it.
- To decision 5's job walk it is a **task wait**, since only another task changes the cell, so a job that reaches it is
  refused, as `recv` is. `notify` waits on nothing.
- `@noheap` holds: the table is static, and a waiter record is on the waiter's stack, or its thread's on the condvar
  fallback.

**A wait that nothing could end, by target.** The first draft panicked on bare metal too, which was wrong: an `@interrupt`
handler changes a cell there, reaching it today through a `static UnsafePtr<Atomic<T>>` (probed `--target embedded`).
- **Wasm without threads:** a wait that would sleep panics, *"nothing in this program can change it"*. There is no other
  thread, no fiber and no interrupt, so the hang is certain. A notify is a no-op.
- **Bare metal:** it polls the cell. KR-233 makes the poll WFE and the notify SEV.
- **Native:** it sleeps. A wait that nothing can end hangs, as `recv` does, and KR-312's report is for both.
- **Stated residual:** on a browser's main thread, which may not block, emscripten's futex spins instead of sleeping.

**W6: a thread polls the cell for up to 1 µs before it queues; a fiber never polls.**
- The poll is bounded by time, reading the clock every 16 polls, with `isb` on arm64 and `pause` on x86-64. A process
  with one CPU skips it.
- A fiber never polls, since the code that changes the cell may be a sibling that cannot run while it spins. Go's
  `semacquire` does not spin either.
- *Measured:* a hand-off in 60 ns against libc++'s 68 ns, and 1.7 µs of CPU beyond the table's on a wait that does
  sleep, against libc++'s 9.3. Polls of 1, 2 and 4 µs all reach about 60 ns here, so 1 µs is the cheapest that does.
- The bound is a constant in the runtime header, recorded with this measurement, as libc++'s 64 polls, 4 µs and 64 µs
  are. It is not a parameter.

| | before it sleeps |
|---|---|
| libc++ | 64 polls, then polls to 4 µs, then yields to 64 µs |
| libstdc++ | 12 polls, then 4 yields |
| Rust std's futex `Mutex` | 100 polls |
| Go's `semacquire`, Java's `park` | nothing; a goroutine parks at once |

**Option: no poll. Sacrifice:** 27 times behind libc++ on a hand-off. **Option: libc++'s length. Sacrifice:** 28 times
the CPU on every wait that sleeps, which is the battery cost KR-281 names. **Option: a typed `spin:` parameter.
Sacrifice:** a choice no peer offers, at every call. A caller that wants longer polls `load()` first, as the pool does.

**Audit against GOALS.**
- **#1:** the pool, and KR-325's `Once`, `Semaphore` and `Barrier`, become kama code over it instead of C seams.
- **#3:** nothing new is shared; `Atomic` stays the one shared mutable cell. The storage is static or on a stack, and W4
  closes a hang.
- **#4:** one wait and one timed wait, with no ordering twin and no loop at the call.
- **#5:** a wait names what it waits on, returns what ended it, and shows its deadline at the call; a notify is written.

The production answer is C++'s surface with decision 11's deadline, over Go's mechanism, with a poll shorter than
libc++'s. *Measured:* parity or better than libc++ on the M4, for a hand-off and for an idle notify. *Unmeasured:* Linux
and Windows. **Size M:**
- the header, and the seam in `lib/std/concurrent/atomic.kama`;
- fixtures over threads, fibers, the widths, the floats and the deadline;
- the lock-window xfail;
- checks for the panic on wasm without threads, the bare-metal poll, and the weak link at the 14.0 deployment target;
- TSan, and a measured gate of the kama build against `wait_cxx.cpp`.

**Built in `0.9.871`; the gate, measured 2026-11-07.** `bench/jobs/wait_kama.kama` was run against `wait_cxx.cpp` and
`wait.c`'s `spin1000` and `table` arms on the M4, `--release` and `-O2`. Each figure is the median of nine interleaved rounds:
200,000 hand-offs, 20,000,000 idle notifies and 4,000 slow waits a round. CPU is from the children's rusage.

| | a hand-off, ns | an idle notify, ns | CPU per 50 µs wait, ns |
|---|---|---|---|
| **kama `Atomic.wait`** | **61.8** | **0.4** | **53,349** |
| libc++'s `atomic::wait` | 65.7 | 3.3 | 61,730 |
| the C model, `spin1000` | 57.7 | 1.2 | 53,485 |
| the C model, no spin | 1,840 | 1.2 | 51,679 |

Against libc++, kama is at parity or better on all three:
- a hand-off 6% faster;
- an idle notify at an eighth of the cost. It inlines into the caller, which the C arms' function pointers prevent;
- 8.4 µs less CPU on every wait that sleeps.

The hand-off is 7% behind the C model of the same table and poll; why is not measured. An
earlier run on the build before the rebase measured 65.9, 74.1 and 62.7 ns for the first three rows: this box drifts,
so only the interleaved comparison within one run is the claim. Linux and Windows are not measured yet. For Windows,
`wait.c` links under zig with `-lapi-ms-win-core-synch-l1-2-0` (measured); `-lsynchronization`, the Windows SDK's name,
does not link there.

What building it found, against the ruling above:
- **A bare-metal build could not import `std::concurrent` at all.** A defect, fixed with the rest of std on bare metal in
  `0.9.879`–`0.9.881` (SPEC *Building*): there `wait` polls and never names the clock, and `waitUntil` reads the board's
  `@monotonicClock`. Since `waitUntil` takes an `Instant`, every program importing `Atomic` also compiles `std::time`'s
  units, a few units more for a hosted build. `kama_wait.h` compares a cell by its width rather than calling `memcmp`.
- **`WaitOnAddress` is looked up, not linked.** The first build linked `synchronization` into every Windows program, and
  `check-target` and `check-windows-trims` failed: mingw-w64's kernel32 leaves the three functions out "for
  compatibility with older versions of Windows", and zig's mingw-w64 has no `synchronization` import library. They are
  resolved once from `api-ms-win-core-synch-l1-2-0.dll` through `GetModuleHandleW` and `GetProcAddress`, as libc++ and
  Microsoft's STL resolve them. A Windows build imports neither (measured on x64 and arm64 builds through zig). That the
  lookup succeeds at run time is for CI's Windows leg to show.
- **The table is 32 KiB on glibc's arm64,** whose mutex is 48 B and takes a bucket past one cache line. It is 16 KiB
  everywhere else.
- **The scheduler's park hooks are shared now.** The channel's `kama__channel_here`, `self`, `by`, `switch` and `wake` are
  `kama__park_*`, defined once in `kama_sched.h` for whichever of `kama_channel.h` and `kama_wait.h` asks.
- **A `notify` stays legal in a lock window.** Its bucket lock is a leaf, never held while another is taken, and
  `atomic_wait_threads` notifies from one. A `wait` is refused there (`xfail/atomic_wait_in_lock_window`).
- **Mutations.** Five were caught:
  - the count before the second look, which hangs the ping-pong;
  - the fiber path, which hangs `fiber_atomic_wait`;
  - a compare by value, which `atomic_wait_float_bits` answers wrongly;
  - `@parks`, without which the xfail compiles;
  - the deadline's path, which hangs both deadline fixtures.

  One was not: the notify's fence, which survived three runs. With the poll, a hand-off rarely reaches the queue. arm64
  lets a store pass a later load of another address, as x86's store buffer does, and that reorder is the lost wake the
  fence prevents, but three runs on the M4 never showed it. TSan does not model fences, so no leg here can catch it.
  The fence is what the C11 model requires. **Stated residual.**

#### Step 2's build map: the pool and `parallel_for` on it, prepared 2026-11-08

Prepared on `0.9.881` for the session that builds it; every anchor below is a line of that version. The 17 decisions above are ruled and
this changes none of them. It orders the work, names where each piece lands, and states what preparing it found.

**What is there today.**
- `emitParallelFor` (`src/kama.cemit.cpp:7952`) lowers the form to one heap `kama_kama_pf_argN` bundle and one `kama_isolate_spawn` per
  chunk (`:8505`), joined at the brace. The body is `kama_kama_pf_bodyN(view, captures…)`, synthesized through the `foreach (ref …)`
  lowering (`:8396`). It refuses `@noheap` at `:7961` and bare metal at `:7959` (`threadTargetRefusal`, `:22790`), and demands
  `import { std::concurrent::Isolate }` at `:8036`.
- `workers:` is checked in a parser action (`src/kama.y:1608`), not lexed: tree-sitter reads a clause label as an identifier
  (`tree-sitter-kama/grammar.js:942`). So the rename moves no grammar artifact. It touches 40 test files, 12 under `bench/jobs`, and 5 docs.
- The walks already know a worker by the `kama_kama_pf_tramp` prefix: `checkParkWindows` (`:37792`) and `checkOnPanicRegions` (`:37907`).
  `checkForeignEntryStatics` (`:38247`) is decision 7's base, `checkLockWindows`' `kRuntimeWaits` (`:37675`) decision 5's leaf list, and
  `@noheap fnptr` (`:36472`) the model for `@noparks fnptr`.
- The sources to write the pool from: `bench/jobs/pool.c` (482 lines: the group list, the deques, the 50 µs spin) and
  `bench/jobs/pool_kama.kama` (254: the Chase-Lev deque on `Atomic` in kama). `bench/jobs/jobs.kama` and `run.py` are the gate's arms.

**One correction to the build order above, found preparing it.** Step 2 lists the pool, `chunks:`, decision 16, `@noheap` and `@onPanic`,
and step 3 puts decision 5's walk and decision 7's statics with `spawn job`. **`parallel_for` needs both on the day it moves.** Today
every chunk is a thread of its own, so a chunk waiting on another chunk's progress happens to finish. On a pool sized to the machine, it
hangs once chunks outnumber threads. And a chunk the caller runs sees `main`'s statics, where today each worker has its own copy
(`probes/parfor_scratch.kama.refused`). Decision 1's source break already lists both for `parallel_for`. So they come first, on today's lowering:
there they turn SPEC's unchecked rule into a compile error, and step 3 extends them to `spawn job`.

**The commits, in order.** Each bumps VERSION and carries fixtures on native, san and wasm, with `./dev test tsan` for the pool.
1. **`workers:` becomes `chunks:` (decision 13). Shipped `0.9.884`,** with the two fixtures named for it renamed and
   `xfail/parfor_workers_label` for the old spelling; 46 kama files, recounted, where the brief said 57 with the docs.
   `parallel_spawn` keeps refusing the clause, by its new name. No change at run time.
2. **The job walk, on today's `parallel_for` (decisions 5, 7 and 5's blind call). Shipped `0.9.885`;** the record is SPEC's
   *Data parallelism* and *Function pointers*. What building it found:
   - **The roots are recorded at the lowering, not read by prefix:** `parallel_spawn`'s workers share `kama_kama_pf_tramp`
     and are isolates. A chunk body's blind calls and statics were charged to its spawner (`_currentFunc`), so the walk
     would have missed them; the body now owns its facts (`_chunkBody`).
   - **The channel leaves are its waits,** `kama__channel_wait`/`_wait_until`, since `kama__channel_park` exists only in a
     program with fibers. A nested `parallel_for` stays legal by a join of its own, `kama_isolate_join_chunks`, at which the
     walk stops.
   - **`@noparks` is checked at the bind as a job root,** as a bind to `@foreignEntry` makes a foreign entry, so the proof
     covers decision 7 too: a job calling through the pointer cannot reach a `static` the bind let through. A call through a
     field is read off the C, so a `@noparks` signature's call carries `KAMA_NOPARKS_SLOT`, and one that is also `@noheap`
     a combined marker: two nested would put `))(` after the member, which the scanner does not read as a call.
   - **A `BindableFunctionPtr` cannot be used in a chunk:** none can be handed in (not `Sendable`), and one made inside is
     refused at its drop, whose release runs the receiver's destructor through a pointer. Following it would want an edge
     from each signature's bindable drop to the release thunks its binds install. Unscheduled until a job needs one.
   - **Recount:** 1 fixture of the corpus affected, against the brief's 0: `parfor_capture_shapes` calls through a captured
     `fnptr`, now `@noparks`. `probes/parfor_scratch.kama` is refused, as decision 7 intends, and kept as `.refused`.
   - 15 xfails (`parfor_job_*`, `noparks_*`) and the positive `parfor_job_reach`; every leaf, both blind-call paths, the
     markers, the nested cut, the fact owner and the bind roots were mutation-tested.
3. **The pool, and `parallel_for` on it (decisions 4, 6, 9 and 14).** A kama file in `std::concurrent`, plus the seam below. A hand-out
   from outside the pool posts one group whose chunks are claimed by `fetchAdd`; a nested one goes on the worker's deque. A barrier
   polls 50 µs, then `Atomic.wait`: a fiber parks (W4 already does) and takes no chunks, a thread outside takes only its own chunks, a
   worker takes any. The pool starts at the first hand-out, or at `setJobThreads(count:)`. `count: 1` runs every chunk on its caller,
   in order. **On bare metal that is the only mode,** since `cpuCount()` is 1 there: the refusal comes off `parallel_for` (not off
   `spawn` or `parallel_spawn`), `xfail/bare_metal_parallel_for` becomes a positive, and `check-mcu` runs one on QEMU. **`@noheap`:**
   `:7961` stays for `parallel_spawn` only, a hand-out allocates nothing, and a program whose `@noheap` code reaches a hand-out starts
   the pool before `main`. **`@onPanic`:** a hand-out inside a region is refused (decision 9). The lowering becomes the brief's bytes:
   a context record on the frame, `kama_kama_pf_chunkN(ctx, i)` and one call into the pool. **Shipped `0.9.889`;** the record is
   SPEC's *Data parallelism* (*The job pool*). What building it found:
   - **The loader adds the pool's file as an import no source writes:** a file holding a `parallel_for` imports
     `std::concurrent::{jobRun}` in `loadProgramUnits` only, so it binds no name the program could collide with. So a
     `parallel_for` needs no import any more (`xfail/parallel_for_needs_concurrent` is now the positive `parfor_no_import`).
   - **The emitter calls the pool by its private C name,** `std__concurrent__kF_jobs__jobRun`, and refuses the form by name if the
     build did not load it. Every walk stops there (`kJobHandOut`): the job walk, as at a nested join; the lock walk, as at a wait;
     `@onPanic`, as a refusal; `@foreignEntry`'s statics and `@noheap`, as a cut. A chunk is reached through the edge its caller
     names, as the probe found.
   - **A nested hand-out splits in halves,** each upper half one record pushed on the worker's deque, as Rayon's `join` does,
     where `pool.c` pushed k - 1 records at once: kama has no variable-length array to hold them on the frame.
   - **A worker is a `@foreignEntry` region:** the seam starts it through a `fnptr`, so the crossing must say who runs it, and the
     region's rule holds: each of its statics is assigned only inside it.
   - **`@noheap`:** `main` calls `kama__pool_before_main()`, whose body the emitter writes once the walks have run, at the end of the
     entry's unit, and adds to the call graph, or what no root reaches would leave it out of a multi-file build. A build with no
     `main` refuses a `@noheap` body that reaches a hand-out. **Such a program cannot size its pool,** since `setJobThreads` runs
     after it starts: KR-356.
   - **`stack:` keeps a thread per chunk** until decision 8 runs a stated stack on a pool thread, so its lowering, its walks and its
     bare-metal refusal are unchanged.
   - **A defect in shipped `Atomic.wait`, fixed here:** a fork's child inherited a bucket lock another thread held, and its first
     wait or notify in that bucket never returned (the probe's mode 6). `kama_wait.h` empties its own table in the child, armed by
     the first wait that queues, so the fix covers a program that forks with no pool too (`tests/pool_fork.d`).
   - KEYWORDS.md still said `workers:` in two rows after `0.9.884`; corrected.
   - **Measured on the M4 (10 cores), one binary, the two forms interleaved call by call** (a pooled loop, then the same loop with
     `stack:`, which keeps a thread per chunk; 400 to 1,000 calls, medians, three runs agreeing within 2%): with almost no work
     per element the hand-out costs 10 µs at 2 and 10 chunks and 15 µs at 40, against 45, 88 and 248 µs; with a little
     xorshift per element, 171, 173 and 133 µs against 200, 189 and 290 at 4, 10 and 40 chunks. The arms of `bench/jobs`
     (Rayon, OpenMP, `pool.c`) are commit 5's gate. ThreadSanitizer on macOS found nothing in the pool's fixtures, five runs
     each, nor in 300 rounds of nested hand-outs; `check-mcu` runs `embedded_board`'s `parallel_for` on a Cortex-M3 on QEMU;
     each fork reset, the `@noheap` cut, the start before `main`, the `@onPanic` refusal, the job walk's cut and the lock
     window's leaf were mutation-tested.
4. **Decision 16, a chunk binding:** `parallel_for (ConstView<T> part in xs, chunks: n)` and `View<T>`. A grammar change, so four artifacts,
   then the Zed and Helix pins as a second commit. **Shipped `0.9.891`;** the record is SPEC's *Data parallelism*. What building it found:
   - **The bytes are the element form's, as predicted,** less the compiler's loop: the chunk function and the record on the frame are
     unchanged, and the body takes the chunk's view as a by-value view parameter, which the window rules already hold. It cannot be
     rebound to a view from outside, since none can be captured (a view is not `Sendable`), nor to one that dies first.
   - **Whether the workers write is the view's kind, which only the emitter resolves,** so the parser marks a chunk binding and
     `parforReads` answers for every reader, the outer loop's capture scan of a nested one included.
   - **A `ConstView<T>` chunk of a `View` goes through the view's own `view()`,** as a container's does. The read-only path checked a
     container for the `viewMut` grant while its message named `Viewable<V>`; it asks for `view` now, which a `View` grants.
   - **A defect on the way, fixed first (`0.9.890`):** the outlined body cleared the map from a `foreach (ref …)` binding to its
     operand and never restored it, so after a `parallel_for` a view of a local could be returned through that binding.
   - **Measured** (`probes/parfor_atomic_sum.kama`, 10,000,000 `int32`, M4, `--release`, 7 rounds interleaved, min, three runs): the
     serial loop 488–506 µs, an element and an `Atomic` add each 250–303 ms, a chunk summing into a local and adding once 346–365 µs:
     1.4 times the serial loop, which 40 MB of reads bounds, and some 800 times the element form.
   - 1 positive (`parfor_chunk`: every operand kind, `stack:`, a nested split, an empty container) and 6 xfails.
5. **The gate and the docs. Shipped `0.9.898` and `0.9.899`:** the gate below and the wake it changed (`0.9.898`), then SPEC's
   *Concurrency* table and `agents/AGENTS.md`'s rule (`0.9.899`). `docs/agents.md` owes nothing: it documents the tooling, not the
   rules, and a chunk binding answers `kama query --def` and `--refs` as any local does.

**The gate** (`bench/jobs`, `docs/benchmarks/jobs-pool-{m4,linux,wasm,windows}.tsv`; Windows below the findings). `jobs.kama` and the same shapes and work in `pool.c`,
Rayon, OpenMP and Go, interleaved in each round, with `check` agreeing across arms in every round: 0 disagreements in 3,038 runs on
the M4 (10 cores, 4P+6E, 7 rounds) and 2,170 on Linux arm64 (a VM of 6 vCPUs, not nested, 5 rounds). kama runs twice as its own
noise floor, paired median 1.000 on the M4 and 0.999 on Linux, its 10th to 90th percentile 0.94 to 1.08. The arms beside kama: the
same loop with `stack:`, which keeps a thread per chunk, so *before the pool* comes from the same compiler in the same run; `pool.c`
with kama's wake, and with the tree wake kama had until `0.9.898`; Rayon from a worker, from outside and through `scope`; OpenMP and
Go on Linux only. Beyond the brief's shapes: `long` (three calls of about a second), `two` (two isolates each running the 100 µs
phase on one pool), `blocked` (the 100 µs phase beside an isolate whose hand-outs, one chunk per pool thread, each sleep 2 ms in the
OS until the caller is done) and `nested-serial` (each arm's fib(36) with no fork).

**Three things made it fair, each found reading it:**
- **`pool.c` is built with clang,** as kama and Rayon build with LLVM: gcc turns one of fib's two calls into a loop, which was the
  brief's recursion lead (corrected above; KR-363).
- **Every arm starts its threads before its clock.** `pool.c` and Rayon did; kama, OpenMP and Go start theirs at the first hand-out,
  which fell inside the first timed call. Natively that is about 150 µs over 2,000 calls, and an interleaved A/B on `tight` could
  not tell it from noise.
- **On wasm both builds have 8 Workers ready and pools of one size** (`KAMA_PTHREAD_POOL=8`, `BENCH_POOL=$(nproc)`), where
  `pool.c`'s had them and a pool of 4, and kama's had neither and a pool of 6. Unfair, kama looked 2.3 to 5.4 times slower with no
  work and 22 to 24% with some; fair, the difference is the tail below. A page that hands out pays the Workers' start at its first
  hand-out unless its build sets `KAMA_PTHREAD_POOL`: 13 ms, and 66–77 ms until all run (decision A, above).

**What the gate changed: the wake, `0.9.898`.** It answers the brief's open question, why OpenMP led at 4 chunks on Linux. The pool
woke two workers and let each wake two more, a tree; libgomp wakes every thread its team will use, at once. A group now wakes no
more workers than it can use: all of them from its caller when that is three or fewer, and otherwise two, which wake up to two more
each as they pin it. `pool.c` with each wake, in the gate: 45.0 → 35.9 µs at 2 chunks and 37.3 → 28.6 at 4 on the M4's 100 µs phase,
52.8 → 41.3 at 4 on Linux's (360 → 312 on its 1 ms phase), and level from 10 chunks on the M4. It costs one thing: back-to-back
hand-outs with no work at 40 chunks on the M4, 7.8 µs against 6.5, in both runs. TSan found a race in the first version, the caller
reading the group's wake count after listing it, where a worker may already have written it; the caller now counts first, and a
mutant that reads late is caught 3 runs of 3.

**The tables.** Mean µs a barrier, the median over rounds, p99 in brackets. *Before the pool* is `parallel_for` until `0.9.889`.

**The M4, the 100 µs phase** (each arm's serial run about 56 µs):

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` |
|---|---|---|---|---|---|---|
| 1 | **55.8 (66.0)** | 86.6 (98.0) | 56.3 (63.0) | 59.4 (66.3) | 81.8 (90.1) | 62.3 (75.3) |
| 2 | **36.9 (44.0)** | 59.8 (72.0) | 35.9 (45.0) | 53.4 (57.4) | 62.7 (92.8) | 53.3 (66.5) |
| 4 | **28.2 (34.0)** | 72.1 (96.0) | 28.6 (32.0) | 77.3 (152) | 108 (167) | 103 (148) |
| 10 | **39.7 (78.0)** | 101 (125) | 37.6 (79.0) | 110 (169) | 108 (171) | 98.5 (161) |
| 16 | **36.2 (68.0)** | 134 (159) | 35.6 (72.0) | 102 (174) | 103 (174) | 87.1 (155) |
| 40 | **36.4 (64.0)** | 298 (360) | 37.2 (60.0) | 102 (170) | 102 (163) | 79.8 (150) |

**The M4, the 1 ms phase:**

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` |
|---|---|---|---|---|---|---|
| 1 | **1,004** | 1,027 | 1,004 | 1,005 | 1,028 | 1,007 |
| 2 | **511** | 548 | 510 | 530 | 536 | 529 |
| 4 | **296** | 328 | 296 | 354 | 384 | 379 |
| 10 | **263** | 281 | 260 | 295 | 294 | 268 |
| 16 | **234** | 280 | 236 | 267 | 283 | 257 |
| 40 | **210** | 363 | 210 | 246 | 255 | 232 |

**Linux arm64, the 100 µs phase** (serial about 57 µs):

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 1 | **61.6 (74.5)** | 117 (149) | 57.4 (68.5) | 60.2 (72.5) | 115 (132) | 79.2 (88.6) | 57.8 (68.0) | 95.8 (111) |
| 2 | **57.9 (69.5)** | 88.2 (113) | 56.1 (66.8) | 84.6 (95.9) | 118 (147) | 87.8 (101) | 56.2 (66.2) | 74.5 (85.5) |
| 4 | **42.2 (51.0)** | 98.1 (147) | 41.3 (49.9) | 91.6 (148) | 136 (184) | 95.0 (136) | 41.8 (106) | 66.7 (79.9) |
| 6 | **52.1 (138)** | 146 (226) | 51.2 (137) | 92.5 (172) | 146 (201) | 56.1 (108) | 92.3 (166) | 60.2 (75.1) |
| 16 | **49.8 (140)** | 390 (609) | 49.3 (140) | 115 (217) | 113 (245) | 48.6 (113) | 100 (145) | 62.2 (77.5) |

**Linux arm64, the 1 ms phase:**

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 1 | **1,009** | 1,087 | 1,011 | 1,010 | 1,078 | 1,029 | 1,009 | 1,217 |
| 2 | **541** | 579 | 541 | 583 | 622 | 588 | 538 | 652 |
| 4 | **313** | 368 | 312 | 386 | 423 | 394 | 313 | 413 |
| 6 | **367** | 387 | 366 | 399 | 411 | 345 | 362 | 425 |
| 16 | **317** | 600 | 317 | 362 | 367 | 298 | 439 | 379 |

**Two isolates, each running the 100 µs phase on one pool,** a barrier of either; the M4, then Linux arm64:

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` |
|---|---|---|---|---|---|---|
| 1 | **57.2 (65.0)** | 97.2 (107) | 56.4 (63.0) | 59.3 (67.6) | 80.6 (94.6) | 75.4 (83.3) |
| 2 | **40.8 (48.0)** | 70.9 (105) | 42.9 (49.0) | 63.5 (122) | 89.8 (185) | 88.5 (166) |
| 4 | **74.2 (137)** | 109 (141) | 86.1 (139) | 104 (164) | 118 (178) | 109 (162) |
| 10 | **46.1 (103)** | 156 (188) | 48.6 (99.0) | 101 (171) | 112 (174) | 99.6 (171) |
| 16 | **43.0 (101)** | 201 (252) | 48.5 (88.0) | 95.0 (166) | 108 (173) | 93.6 (168) |
| 40 | **39.6 (84.0)** | 520 (584) | 45.8 (87.0) | 94.1 (160) | 108 (173) | 89.2 (159) |

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 1 | **61.9 (77.7)** | 130 (145) | 58.1 (75.0) | 61.0 (76.4) | 121 (151) | 77.1 (89.0) | 60.0 (75.4) | 103 (116) |
| 2 | **55.1 (72.8)** | 112 (161) | 53.4 (70.2) | 94.9 (136) | 160 (1,393) | 97.2 (170) | 54.9 (92.7) | 71.0 (88.3) |
| 4 | **55.9 (148)** | 203 (330) | 52.7 (135) | 104 (183) | 168 (1,407) | 65.2 (134) | 97.9 (143) | 65.0 (92.7) |
| 6 | **62.6 (161)** | 297 (469) | 63.6 (161) | 95.6 (203) | 205 (1,439) | 74.2 (183) | 112 (165) | 57.2 (87.3) |
| 16 | **60.6 (160)** | 875 (1,308) | 63.3 (158) | 68.8 (202) | 173 (1,448) | 69.7 (182) | 152 (812) | 57.1 (87.1) |

**The 100 µs phase beside an isolate whose chunks sleep 2 ms, one per pool thread** (`blocked`); the M4, then Linux arm64:

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` |
|---|---|---|---|---|---|---|
| 1 | **56.7 (67.0)** | 87.0 (128) | 56.8 (67.0) | 63.1 (145) | 1,315 (3,311) | 62.5 (79.1) |
| 2 | **55.5 (67.0)** | 61.9 (121) | 55.1 (67.0) | 104 (3,066) | 1,934 (3,274) | 114 (3,053) |
| 4 | **55.4 (68.0)** | 72.2 (127) | 55.4 (67.0) | 300 (3,135) | 2,013 (3,258) | 176 (3,114) |
| 10 | **55.2 (67.0)** | 102 (144) | 55.2 (65.0) | 387 (3,168) | 2,022 (6,319) | 114 (3,075) |
| 16 | **54.9 (65.0)** | 133 (194) | 54.9 (66.0) | 339 (3,168) | 2,010 (6,309) | 113 (3,055) |
| 40 | **54.7 (66.0)** | 302 (390) | 54.8 (66.0) | 342 (6,205) | 2,174 (6,358) | 90.5 (166) |

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 1 | **63.1 (81.9)** | 123 (166) | 59.2 (78.3) | 65.0 (166) | 1,273 (3,161) | 74.1 (89.9) | 59.3 (75.4) | 98.9 (116) |
| 2 | **61.0 (76.4)** | 96.8 (161) | 57.2 (72.0) | 124 (2,707) | 1,844 (3,432) | 228 (3,052) | 71.3 (97.9) | 72.6 (98.5) |
| 4 | **60.2 (75.1)** | 119 (234) | 57.0 (70.9) | 242 (3,045) | 1,957 (3,453) | 136 (2,863) | 61.2 (117) | 70.6 (97.5) |
| 6 | **60.0 (74.5)** | 170 (312) | 56.5 (71.5) | 238 (3,139) | 2,180 (5,242) | 105 (2,700) | 84.8 (139) | 68.4 (98.0) |
| 16 | **59.2 (75.4)** | 421 (701) | 56.6 (72.1) | 270 (3,255) | 1,852 (6,173) | 101 (2,728) | 99.9 (149) | 64.6 (95.5) |

**wasm under node,** a hand-out with no work (`tight`, 1,000 calls) and a phase of about 60 µs (`frame`, 300 calls), 5 rounds:

| shape | chunks | kama | `pool.c` |
|---|---|---|---|
| tight | 1 | **1.5 (4.9)** | 1.2 (5.1) |
| tight | 2 | **4.4 (22.5)** | 2.1 (9.0) |
| tight | 4 | **5.2 (23.0)** | 2.7 (12.3) |
| frame | 1 | **60.9 (75.5)** | 60.4 (100) |
| frame | 2 | **57.0 (71.9)** | 55.8 (88.6) |
| frame | 4 | **58.6 (116)** | 57.7 (84.7) |

**What it says.**
1. **Against the thread per chunk it replaces,** on every shape but `long`: the 100 µs phase takes 37 µs against 60 at 2 chunks and
   36 against 298 at 40 on the M4, and 50 against 390 at 16 on Linux; a hand-out with no work 2.6 µs against 23 at 2 chunks, and 8.5
   against 242 at 40.
2. **Against its prototype, level in every phase with work:** the 100 µs phase within −2 to +6% on the M4 and +1 to +3% on Linux
   from 2 chunks, the 1 ms phase within 1%, `blocked` and `two` level. Linux's one-chunk row, 61.6 µs against 57.4, and `blocked`'s
   5 to 7% there, which is the same loop on the caller, are where one five-instruction loop lands: kama's release build passes
   `-fwrapv`, which moves the chunk function 12 bytes, and the same C with `-fwrapv -falign-loops=64` takes `pool.c`'s 56.9 µs, as
   it does without `-fwrapv`. The instructions are the same, one for one, and any change to the code ahead of a loop deals C the
   same card. Behind where nothing else costs anything, back-to-back hand-outs with no work: KR-362.
3. **Against Rayon, OpenMP and Go from outside a pool, where a frame loop lives,** kama leads or is level at every chunk count on
   both phases, Linux's one-chunk rows aside (item 2), but for one: Rayon's `scope` on Linux's 1 ms phase at 6 and 16 chunks, 345
   and 298 µs against 367 and 317, 6% ahead as the brief found, since its tasks balance a vCPU the hypervisor takes away, which a
   static split cannot. Rayon from outside, the frame loop's case, takes 108 µs against 28 on the M4's 100 µs phase at 4 chunks.
   OpenMP is level at 1 to 4 chunks (42.2 against 41.8 at 4 on the 100 µs phase, where the brief had it 20% ahead) and behind at 6
   and 16 (92 and 100 against 52 and 50). Go trails everywhere.
4. **Two isolates on one pool** are level with `pool.c`, in a shape that varies more between runs than within one (on the M4 ahead
   by up to 14% in this run, and behind by up to 12% in the first), and lead every Rayon arm on the M4, 2.2 to 2.7 times from 10
   chunks. On Linux they lead Rayon, and OpenMP from 4 chunks, which gives each caller a team of its own, twelve threads on six
   vCPUs; Go leads at 6 and 16 chunks by 6 to 9%, since two callers each take their own chunks beside five workers, seven threads on
   six vCPUs (KR-363, where a pool one smaller is measured beating Go). *Revised 2026-11-10:* a pool one smaller beats the full
   one there with a single caller too, and natively on the M4 it does not, so the lead is mostly six threads on six virtual CPUs.
5. **A chunk blocked on the OS holds its thread, and another caller's hand-out still finishes:** kama's phase takes its serial time
   at every chunk count, 55 µs on the M4 and 59 to 63 on Linux, its p99 unchanged, since its caller takes its own chunks while every
   worker sleeps. Rayon's outside caller waits for a sleeper, 1.3 to 2.2 ms with p99s of 3.3 to 6.4 ms, and its other two arms wait
   less often and as long. OpenMP and Go, whose callers share no thread with the sleepers, take 59 to 100 µs on Linux. Work that
   waits on the OS belongs on the offload pool (`spawn offload`, step 7), not in a chunk.
6. **Long jobs are level at 1 to 4 chunks** on both machines, and at 6 on Linux, within 0.5%; at 10 on the M4 Rayon on a worker
   takes 150 ms against 156. Every pool takes 174 to 177 ms at 16 chunks on the M4's 10 threads, and 238 to 239 on Linux's 6,
   against 151 and 224 for a thread per chunk (and OpenMP's 225, whose team at 16 is 16 threads): 16 chunks on 10 threads are two
   waves of a static split, which the OS's time slices balance and a pool does not; 40 chunks take 154. So a long phase states its
   chunks as a multiple of the pool's threads, or many times them.
7. **A recursion started outside the pool trails Rayon's,** fib(36) forking down to fib(10) from `main` speeds up 5.38 times against
   Rayon's 5.98 on the M4 and 3.88 against 4.43 on Linux, each against its own serial fib; `pool.c` 5.44 and 3.98. KR-363.
8. **Back to back with no work,** Rayon with its caller on a worker leads, as the brief stated: 0.1 to 5.0 µs against kama's 2.6 to
   8.5 on the M4. On Linux OpenMP leads at 2 to 6 chunks (0.8 to 1.5 µs against 1.3 to 2.3) and Go by 0.1 to 0.5 µs; OpenMP takes 91
   µs at 16. Against `pool.c`, KR-362.
9. **wasm:** a phase of about 60 µs is level with `pool.c`, 57.0 to 60.9 µs against 55.8 to 60.4, kama's p99 lower at 1 and 2 chunks
   and higher at 4 (116 µs against 85); a hand-out with no work trails by 2.3 to 2.5 µs, from a tail (KR-362). kama's wasm release
   built at `-Oz` then (its level until `0.9.965`), and `pool.c` at `-O3`.

**Windows, the gate rerun 2026-11-16** (`jobs-pool-windows.tsv`: Windows 11 on an AMD Ryzen AI 9 465, 10 cores and 20 threads,
hybrid: four cores of efficiency class 1 and six of class 0, as Windows reports them (item 3); Balanced power plan; kama `0.9.965`; msys2 UCRT64's clang 23.1 for `pool.c`, gcc 16.2 for OpenMP, Rust 1.99, Go 1.27; 7 rounds,
3,003 runs, 0 `check` disagreements). kama against itself, paired: median 0.999, 10th to 90th percentile 0.90 to 1.10 (0.93 to 1.06
outside `tight`). The box had 300 to 450 MB of its 12 GB free throughout, with bursts of paging in rounds 3, 5 and 7; the medians
over seven rounds carry it. **OpenMP sits out `blocked` on Windows:** on 2026-11-14 that run deadlocked beside its sleeping chunks
and held the bench for 7 hours, a libgomp process that could not be torn down; `run.py` now kills any run past 120 s and goes on.

**Windows, the 100 µs phase** (serial 73 µs):

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 1 | **73.3 (83.1)** | 218 (570) | 73.8 (86.6) | 73.4 (86.4) | 107 (182) | 76.2 (90.9) | 80.5 (95.0) | 92.9 (292) |
| 2 | **113 (189)** | 265 (371) | 120 (188) | 99.5 (184) | 106 (208) | 87.6 (169) | 93.1 (190) | 107 (240) |
| 4 | **81.2 (154)** | 381 (513) | 85.1 (161) | 76.5 (141) | 92.9 (171) | 77.3 (150) | 88.2 (159) | 94.3 (231) |
| 10 | **41.7 (76.0)** | 719 (858) | 53.7 (115) | 98.1 (182) | 112 (191) | 97.6 (185) | 95.8 (152) | 89.4 (209) |
| 16 | **41.5 (108)** | 957 (1,092) | 53.1 (110) | 96.7 (201) | 108 (209) | 105 (223) | 114 (184) | 84.1 (212) |

**Windows, the 1 ms phase:**

| chunks | kama | before the pool | `pool.c` | Rayon, caller on a worker | Rayon, caller outside | Rayon `scope` | OpenMP (gcc) | Go |
|---|---|---|---|---|---|---|---|---|
| 1 | **908** | 1,041 | 909 | 909 | 953 | 910 | 926 | 955 |
| 2 | **801** | 739 | 796 | 651 | 629 | 652 | 653 | 714 |
| 4 | **536** | 587 | 473 | 368 | 363 | 376 | 407 | 482 |
| 10 | **194** | 755 | 193 | 233 | 249 | 235 | 214 | 253 |
| 16 | **157** | 1,050 | 161 | 200 | 214 | 197 | 195 | 228 |

**What it says on Windows.**
1. **From 10 chunks kama leads every arm but its prototype on every shape with work:** the 100 µs phase in 41.7 µs at 10 chunks
   against Rayon's 98 to 112, OpenMP's 96, Go's 89 and a thread per chunk's 719; the 1 ms phase in 194 and 157 µs at 10 and 16,
   level with `pool.c` and ahead of the rest's 195 to 253; two isolates on one pool in 36.7 µs a barrier at 10 and 16 chunks,
   against Go's 64 to 67, Rayon's 89 to 101 and OpenMP's 92 to 122. It is ahead of `pool.c` on the 100 µs phase and with two
   isolates (41.7 against 53.7, 36.7 against 51.5), which is measured and not explained.
2. **At 2 and 4 chunks it trails,** and a short phase in two chunks takes longer than its serial run, 113 µs against 73. The 1 ms
   phase takes 801 and 536 µs at 2 and 4 chunks, where Rayon takes 629 to 652 and 363 to 376 and OpenMP 653 and 407. That is the
   wake, item 3.
3. **The wake's cap of three loses on this machine.** Since `0.9.898` a caller wakes exactly the workers its group can use when
   they are three or fewer. The tree wake it replaced takes 0.74 of kama's time on the 100 µs phase at 4 chunks and 0.60 on the 1
   ms, and a worker that spins 2 ms instead of sleeping 0.57 to 0.74 at 2 and 4 chunks, burning 16 to 19 threads. A follow-up
   (`jobs-wake-windows.tsv`, 7 rounds) puts `pool.c`'s every wake beside kama on the 1 ms phase, each paired against kama:

   | wake | 2 chunks | 4 chunks |
   |---|---|---|
   | kama against itself | 0.98 | 1.02 |
   | `pool.c`, kama's wake | 0.94 | 1.01 |
   | one per chunk | 0.92 | 0.99 |
   | a chain | 1.03 | 0.99 |
   | the tree | 1.01 | 0.71 |
   | every sleeper | **0.73** | **0.67** |

   Waking every sleeper is steady too, its median 527 µs at 2 chunks against its best round's 521, where kama's best was 490 and
   its median 714. **Why, measured after a reboot** (`pool.c`'s `BENCH_WHERE`): this CPU is hybrid, and a 1 ms phase's chunk
   takes about 230 µs on a core of efficiency class 1 and 345 to 410 on one of class 0. Windows runs a worker woken alone mostly
   on the slower cores: at 4 chunks, under kama's wake, 1,374 to 1,531 of about 2,160 worker chunks ran there, and one of them
   held the barrier in 694 to 720 of 720. When every sleeper or the tree wakes, the fast cores' workers, awake sooner, claim the
   chunks first, and 223 to 312 ran on the slow cores. KR-396.
4. **A chunk blocked on the OS holds its thread, and the other caller still finishes,** as on the M4 and Linux, but kama takes 83 to
   86 µs against `pool.c`'s 76 to 79 and Go's 73 to 94, its p99 221 µs at every chunk count. At one chunk nothing is handed out,
   so the difference is in the sleeping isolate beside the phase, and how Windows wakes kama's 2 ms sleeps against C's is not
   measured. Rayon takes 148 to 1,672 µs from 2 chunks, with p99s of 2.6 to 5.1 ms.
5. **Long jobs are level:** every arm within 5% of kama at every chunk count, and kama within 3% of itself.
6. **The recursion trails Rayon's by more than elsewhere:** fib(36) forking down to fib(10) from `main` speeds up 5.86 times against
   Rayon's 7.52, each against its own serial fib, every leaf built by LLVM (25.6 to 26.1 ms). `pool.c` with kama's rule takes 6.41,
   so kama trails its prototype by 9% and the prototype trails Rayon by 15% (`jobs-nested-windows.tsv`, 9 rounds). KR-363.
7. **Back to back with no work,** Rayon with its caller on a worker leads, 0.08 µs at 1 chunk and 1.1 to 5.3 at 2 to 16, then Go,
   1.3 to 4.2. kama takes 0.27 and 4.9 to 7.7, level with or ahead of `pool.c`, so KR-362 does not show here, inside that shape's
   noise of 0.95 to 1.24. OpenMP under winpthreads takes 6.3 to 62.

**Owed by the Windows box:** Linux x86-64, with the hardware counters KR-362 wants; bare-metal Linux; and
`probes/pool_seam/run.sh` here, whose `seam.c` asks two of its questions of `fork` and `SIGUSR1` and so needs those gated off
before it builds on Windows.

**What the brief left open, probed 2026-11-09 on `0.9.888`.** These are implementation choices, not surface, and each answer is
mine, not a ruling. The probe is `bench/jobs/probes/pool_seam/`: workers that C starts detached and never joins, each running kama that
holds heap only its own frame reaches and sleeps in `Atomic.wait`, as a pool worker will. `run.sh host|linux|wasm` covers macOS on the M4,
Linux arm64 in the container (native, ASan with LeakSanitizer, TSan) and wasm under node; Windows owes the same run.
- **Where the pool's state lives: one process-wide C global, as first recommended, and the job walk stops at the hand-out.** The root
  is defined once by the emitter, as `kama_wait.h`'s table is, and set by a compare-exchange so two first hand-outs start one pool. A
  worker's own state may stay in module statics: a `static` is `_Thread_local` and its initializer must be a compile-time constant
  (`static int32 x = seven() * 6;` is refused), so a thread the seam starts sees each one at its initializer, as a `spawn` child does.
  **New:** a nested hand-out runs the pool's code on a chunk's thread, and the job walk refuses both things that code does there: it reads
  a module `static` (`xfail/parfor_job_std_static` is a std one) and its barrier sleeps in `Atomic.wait` (`xfail/parfor_job_atomic_wait`).
  So the walk stops at the pool's hand-out, as it stops at `kama_isolate_join_chunks` today. That is sound because the pool is std's
  code, its statics are per thread on purpose, and each chunk it runs is a root of its own.
- **Who holds the workers: nobody, they are never joined,** as with Rayon's and OpenMP's global pools. Returning from `main` and calling
  `exit(7)` with 8 workers asleep both end the process at once with its code, on every leg measured. LeakSanitizer reports nothing, and
  is live: it does report a block lost beside the workers. TSan's run takes about 1 s longer, which is its own `atexit_sleep_ms`. On
  wasm, 1 and 8 workers take 70-103 ms, which is a wasm run's floor.
- **Signals: block every asynchronous signal around `pthread_create`, and leave the synchronous ones open.**
  - The test: `main` blocks `SIGUSR1` around a `kill` of its own process, 50 times.
  - With workers on the starter's mask, a worker ran the handler 50 times of 50 on macOS and on Linux. Started masked, `main` ran it
    50 of 50.
  - With `SIGSEGV` blocked too, a worker's stack overflow lost kama's message. Linux killed the process with a bare segmentation fault.
    On macOS the worker never came back and the process kept running.
  - So the mask leaves `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL` and `SIGTRAP` open, and a worker arms the overflow handler as an isolate's
    thread does (`kama__stack_isolate`).
- **`fork`: the child handler resets the pool, and `Atomic.wait`'s table as well.**
  - After a `fork`, the child's state still counted 4 workers, and none answered within 300 ms (the parent's 4 did). Without the reset,
    a child's first hand-out would post work to threads it does not have.
  - **New:** a waiter holds a bucket lock of `kama_wait.h`'s table for a moment while it queues, and the pool's workers wait constantly.
    A `fork` while another thread held that lock left it held in the child, and the child's `notify` never returned. Linux ended it at
    the alarm. macOS killed it with signal 9, since the owner of the `os_unfair_lock` was gone.
  - So the `pthread_atfork` child handler returns the pool to unstarted and every bucket to unlocked and empty: the records queued there
    belong to threads the child does not have. POSIX allows a threaded process's child only async-signal-safe calls before `exec`;
    glibc's `malloc` and `kama_fiber.h:435` already make the same allowance.
- **The call into a chunk: the brief was wrong, and the graph needs nothing new.** It said the graph has no edge to a chunk the pool
  calls through a `fnptr`. It does, from the caller: `scanCBodies` records a function a body NAMES as an edge, call or not. So the lowering's
  call into the pool, naming `kama_kama_pf_chunkN`, carries every walk from the caller into the chunk, as
  `kama_isolate_spawn(kama_kama_pf_trampN, …)` does today. Commit 2 already records the job walk's roots at the lowering instead of by
  prefix. What changes is a name: each walk that knows `kama_kama_pf_tramp` (`checkParkWindows`, `checkOnPanicRegions`,
  `checkJobChunks`) learns the chunk's.
- **What an import costs: nothing worth gating.**
  - Closure pruning compiles only the files that define what an import names, plus the siblings those name. A type error planted in a
    142-line stand-in for the pool (`pool_kama.kama`'s, in `std::concurrent`) did not fail a program importing only `Atomic`.
  - The file's parse is the whole cost (`import_cost.sh`, medians of 25 interleaved runs): `kama check` 85.5 ms without it and 86.2 with
    it, `kama build` 213.6 and 214.4.
  - Two consequences for commit 3. The pool's top-level names must be no identifier another `std::concurrent` file uses, or the closure
    pulls the file in. And a `parallel_for` names nothing in the file, so the loader adds it to a program that holds a form: that is
    decision 14's gate.

**Found by the probe and fixed in `0.9.888`:** a wasm program that spawned, and whose own C used an atomic or a thread-local, failed to link.
`-pthread` reached the link alone, and a `csources` file compiles as a job of its own (`tests/csources_threaded.d`).

#### Step 3's build map: `spawn job`, prepared 2026-12-02

Prepared on `0.9.1043` for the session that builds it; every anchor below is a line of that version. The 17 decisions are ruled and this
changes none of them. Two things they left open are ruled here.

**R1, ruled 2026-11-28: a `spawn job` child starts at its own line, and the brace waits for it.** Preparing this found that `jobRun` blocks
until every chunk has run (`lib/std/concurrent/jobs.kama:73`, `handOut` `:278`), so the pool has no way to start a child now and join it
later. The other answer was to hand every child of a scope out together at the brace. Why not:
1. **The caller's own share stays parallel.** In `scope { spawn job sortPar(v: l); sortPar(v: r); }` the caller sorts one half while a
   worker sorts the other, the core of every recursive split. Started at the brace, the caller would finish `r` first and then run `l`
   itself, since a batch of one runs on its caller (`:285`): a serial program, with nothing at the call site to say so. GOALS #5.
2. **One meaning for `spawn`.** `spawn` and `spawn fiber` start their child at its line. GOALS #4.
3. **Code after a spawn is real work,** so a scope takes the longer of caller and child, not their sum.
4. A caller that waits in the OS on what its child produces (a pipe) never returns if the child starts at the brace. *Corrected
   2026-12-02: this is weaker than it was put.* A child starts at its line only if a worker is free to take it, so with every worker
   busy such a program waits for one, and with every worker blocked it hangs. It joins decision 5's stated residuals. A child whose
   pool has no workers runs at its line, on its caller, so this program runs there and its mirror image (a child waiting on its
   caller) hangs. R1 rests on reasons 1 to 3.

**What R1 costs:** each child is posted alone, one lock and one wake, where a batch pays those once a scope. *Unmeasured*; the gate (commit 3)
measures it. A gap found there is closed inside the pool (consecutive children posted together), never by moving when a child starts.

**R2, ruled 2026-11-28: KR-326's design comes after the scope form and before the held `Job<R>`.** Until then `spawn job` refuses an
arena-backed store, as `spawn` does.

**What is there today.**
- **The word.** `contextualWord` (`src/kama.l:661`) reads `spawn`, looks past it and sets `fiberAt` (`:684`); the identifier rule (`:399`)
  returns `FIBER` at that byte. Four grammar rules take it (`src/kama.y:1478-1479` held, `:1579-1580` bare), with a hint at `:3238`. No kama file
  in `tests`, `lib`, `examples` or `bench` spells `spawn job` or declares a function named `job`.
- **The node.** `IsolateNode` (`src/kama.ast.h:550`) has `bool fiber`, read in 11 places in `src/kama.cemit.cpp`.
- **The lowering.** `emitIsolate` (`:23922`) forwards a fiber to `emitFiber` (`:24091`), refuses a spawn that is not a direct statement of
  its scope, and puts handle and record on the frame. `spawnArgs` (`:23786`) and `bundleBorrow` (`:23579`) hold every argument rule.
- **The brace.** `emitScopeCleanup` (`:7284`) waits for the scope's fibers, then joins `Scope::taskChildren` (`src/kama.cemit.h:2593`). Every
  exit path calls it, and a child is registered after it is emitted, so a `return` between two spawns joins only the first.
- **The pool's records are already visible to every unit:** the project's `.gen.h` defines `JobGroup` and `JobTask` in full and declares
  `jobRun` (read in the emitted C of a `parallel_for`). So a caller's frame can hold a record with no new mechanism.
- **Every walk that names the hand-out** (`kJobHandOut`, `:8392`): `notePoolBeforeMain` (`:40308`), `@noheap`'s reverse edges (`:40379`),
  `checkLockWindows` (`:40606`, worded at `:40619`), `parkSeam` (`:40651`), `checkOnPanicRegions` (`:40805`, `:40821`, `:40853`),
  `checkForeignEntryStatics` (`:41182`) and `checkJobChunks` (`:41256`). **Every one that knows a chunk by prefix:** `checkParkWindows`
  (`:40683`), `checkOnPanicRegions` (`:40811`) and `checkJobChunks` (`:41254-41263`).

**What preparing it found.**
- **`isolatePrep` (`:23858`) cannot be reused whole.** Its first two checks refuse bare metal and demand an import of the isolate seam. A job
  wants neither: bare metal runs it on the core, as a `parallel_for` there, and the loader brings the pool (`jobForm`, `src/kama.y:638`;
  `jobPoolImport`, `src/kama.driver.cpp:1382`, `:2235`). So it needs a prep of its own, as `fiberPrep` is, over the shared `spawnArgs`.
- **The pool needs no new structure.** `jobPost` from outside the pool is a `JobGroup` of one chunk, listed, with one wake; `jobJoin` is
  `groupChunks`, which takes the child if nobody did, then `jobBarrier`. A fiber skips `groupChunks` and parks. On a worker, a post is one
  `JobTask` pushed on its deque (run on the spot if the deque is full, as `split` does) and a join is `workUntil`, which already takes only
  its own tree. Pops need not come in spawn order: what is on the deque is all one tree's. With no workers, the post runs the child.
- **`jobPost` is a hand-out to the walks as much as `jobJoin` is:** a post may run the child, and starts the pool. So both names join
  `kJobHandOut` in every place above, and `@noheap`'s before-`main` start follows from the post.
- **The order at the brace: fibers, then jobs, then isolates.** Jobs before isolates, so the caller takes what no worker has before it
  blocks. Fibers first is only a choice: a root that runs fibers parks at a job's join, which runs them.
- **The trampoline is named per entry, `__kama_job_<sym>(void* rec, int32_t i)`,** unlike a chunk's, so `_jobRoots` (`src/kama.cemit.h:2197`) holds
  one row an entry, at its first spawn's line, and `checkJobChunks` must skip the trampoline as the subject, where it skips a chunk's two bodies.
- **The word's other homes:** the VS Code grammar (`editor/vscode/syntaxes/kama.tmLanguage.json`, held by `tools/check-syntax.sh:158`) and
  `tree-sitter-kama/queries/highlights.scm`, beside `grammar.js:811` and `:980`. `docs/KEYWORDS.md` gives `fiber` no row and the "nine contextual"
  count leaves it out, so `job` follows it: `spawn`'s row and SPEC's contextual paragraph (`docs/SPEC.md:9257`).

**The commits, in order.** Each code commit bumps VERSION and carries fixtures on native, san and wasm, with `./dev test tsan` for the pool.
1. **`spawn job` in a scope. Shipped `0.9.1049`;** the record is SPEC's *Tasks that differ*. The four grammar artifacts, `jobPost` and `jobJoin`, the lowering, the walks, the docs. `parallel_for`'s path
   stays byte-identical. The held form (`Job<R> j = spawn job …`) stays a refusal that names step 4, and `stack:` one that names decision 8.
   - **Positives:** the brief's frame phase, readers sharing, several places, `give`, a job's own scope, from a fiber (it parks),
     `setJobThreads(count: 1)` in order, an early `return` and `break`, `@noheap`, a generic entry, `contextual_job_name`,
     `job_entry_named_job`, and a bare-metal run in `check-mcu`.
   - **xfails:** in a loop, in a nested block, outside a scope, held, a bare entry that returns a value, each task wait reached (`recv`,
     `send`, a join, `spawn fiber`, `Atomic.wait`), a `static` read and written, a plain `fnptr`, `@onPanic`, a lock window, a view argument
     (until commit 4), and `spawn_named_job`.
   - Every new leaf, prefix and cut is mutation-tested, as step 2's were.
   - **Docs:** SPEC *Concurrency*, with an xfail marker on every negative claim; KEYWORDS; `agents/AGENTS.md`; `docs/ENGINE_READINESS.md`'s
     four mentions of `spawn job` as the next step.
   - **What building it found,** against this map:
     - **A defect in the rule it inherits, fixed first (`0.9.1048`):** a child was judged against its own scope's `ref` children alone, so a
       nested scope's child, a later `spawn`'s by-value argument, and what a `parallel_spawn` splits or captures could each race with it.
     - **The brace joins newest first,** where the map said nothing. Workers take groups oldest first, so a caller joining oldest first waited
       on a taken job while its own later ones stood untaken: with one worker, `spawn_job_newest_first` hangs.
     - **A job posted from outside the pool is its own tree.** The thread's tree, as a hand-out's, brings back `0.9.904`'s hang inside one
       isolate, since the caller now runs on beside its child: `spawn_job_wait_own_tree` hangs on every run of that mutant. A worker's child inherits
       its tree. The cost, a worker waiting in one job's tree that cannot take its sibling, is the gate's to measure.
     - **The record is a `JobChild` of 112 bytes** (its pool, a `JobGroup`, a `JobTask`), and keeps the pool it was posted to: in a fork's child
       `jobPool()` is another, and unlisting from it would corrupt it.
     - **Whether the caller is a fiber is asked at the join:** a `spawn fiber` after the post makes it one (`spawn_job_then_fiber`).
     - **A chunk its caller runs on a fiber,** which could park there, came out of checking the park rule's cut, and is `parallel_for`'s
       as well; fixed `0.9.1058` (SPEC *Data parallelism*, `count: 1` on a fiber).
     - `parallel_for`'s emitted C is unchanged but for `JobThreadsError`'s text.
2. **The Zed and Helix pins,** as after every `tree-sitter-kama/` change.
3. **The gate.** A `tasks` shape in `bench/jobs`: the brief's three tasks in one scope at the two phase sizes, kama's `spawn job` against Rayon's
   `scope` and `join`, OpenMP's `task`, Go's goroutines with a `WaitGroup`, and kama's own `parallel_for` at `chunks: 3`, interleaved, on the M4
   and Linux arm64. `parallel_for`'s own numbers must not move. Windows reruns it on the Windows box.
   **Measured 2026-12-02 on `0.9.1049`** (`docs/benchmarks/jobs-tasks-{m4,linux}.tsv`; shapes `tasks-100us` and `tasks-1ms` in `run.py`, the arms
   `kama-job`, `rayon-join` and `omp-task` new). The M4 (10 cores), 7 rounds interleaved, 532 runs; Linux arm64 (the bench VM, 6 vCPUs, not
   nested), 5 rounds, 180 runs; 0 checksum disagreements. Mean µs a scope, the median over rounds, and each arm against `parallel_for` paired
   by round, with kama's own second run as the noise floor:

   | | M4, 100 µs | M4, 1 ms | Linux, 100 µs | Linux, 1 ms |
   |---|---|---|---|---|
   | `parallel_for`, `chunks: 3` | 88.9 | 546.8 | 85.4 | 591.9 |
   | its second run | 1.024 | 0.999 | 0.974 (0.81–1.05) | 0.999 |
   | **`spawn job`, three in a scope** | **1.017** | **1.010** | **1.000** (0.72–1.26) | **1.006** |
   | `pool.c`, the prototype | 0.989 | 0.995 | 0.753 (0.68–1.08) | 1.001 |
   | Rayon `scope` / `join` | 1.065 / 1.060 | 1.010 / 1.039 | 1.427 / 1.417 | 0.993 / 1.030 |
   | OpenMP `for` / `task` | — | — | 1.296 / 0.950 | 0.991 / 0.969 |
   | Go, a `WaitGroup` | — | — | 1.115 | 1.109 |

   - **`spawn job` costs what `parallel_for` does** for the same three parts, inside kama's own noise on both machines. Posting each child alone
     (R1's cost) shows nothing at three children.
   - **`parallel_for` did not move:** 0.9.1044's build of it (`kama-base`, `KAMA_BASE_JOBS`) is 0.908–1.052 against it on the M4 across every phase
     and width, where kama against itself is 0.955–1.024.
   - **Recursion** (fib(36) forked down to fib(10), from outside the pool): `spawn job` 0.68–0.72 of `parallel_for`'s two-chunk fork on the M4 and
     0.979 on Linux. The M4's rows are too noisy to read further: kama against itself spans 0.61–1.88 there. Rayon leads by about 1.2 times on
     Linux and 1.35 on the M4, which is KR-363's gap, unchanged. A tree of its own per posted child did not show as a cost here.
   - **Not explained, and owed a rerun:** on Linux at 100 µs the C prototype leads both kama forms alike (0.753, over a spread of 0.68–1.08), where
     the M4 shows none and step 2's gate had kama level with it at 4 chunks. One run in a VM; rerun on bare metal before a row is filed.
   - Go's and OpenMP's arms run on Linux only: Apple's clang has no OpenMP, and `bench/jobs/go` uses `syscall.Nanosleep`, which Darwin lacks.
4. **Decision 17's views, built `0.9.1061`–`0.9.1062`** (*Decision 17's views: as built*, below).
5. **Decision 8's `stack:`, built `0.9.1090`;** the record is SPEC *The stack*. As built:
   - **One trampoline in the runtime, none in the compiler.** `kama_pool.h`'s `kama_job_stack_run` has the pool's chunk signature, so the site
     hands `jobRun` or `jobPost` the trampoline and a `kama_job_stack` record on its frame (the task's own entry and context, the stated size,
     its kind) in place of the task's own pair. Every place the pool runs a task (a worker, the caller's own share, a split, a pool with no
     workers, a full deque) then runs it on that stack, and `jobs.kama` is unchanged. The stack is a fiber's (`kama_fiber_new`: page-rounded, a
     guard page, the per-thread idle list), switched to by `kama__fiber_switchFor`, not `kama_fiber_switch`: the park walks read the latter as
     the scheduler's switch, and this one lets no other fiber in (a worker has no scheduler, a caller running its own task hides its own), so
     with it a lasting access holding a `spawn job(stack: …)` was refused as reaching "`kama_job_stack_run` -> the scheduler's switch", where
     the brace is the park (`xfail/park_window_spawn_job_stack` holds the sentence).
   - **A finished task's stack keeps its touched pages,** waiting on its thread's idle list for the next task of its size, as each pool keeps
     its threads' own stacks. Handing them back measured on the M4, a 64 MiB stack, the median of many: kept, 39 ns a task untouched and
     119,520 ns with 8 MiB touched; `MADV_DONTNEED` 24,291 and 621,160 ns; `MADV_FREE` 24,573 and 853,260 ns.
   - **`parallel_for (…, stack:)` takes the pooled path,** and its thread-per-chunk lowering went, with `kama_isolate_join_chunks`; a
     `parallel_spawn` keeps its own. The chunk is the job root, as for every `parallel_for`.
   - **Where there is no switch** (wasm until KR-3 step 10, an arch `kama_fiber.h` has none for), a stated stack is a thread of that size
     that the task's caller starts (`kama_job_thread_start`, `kama_job_threads_run`) and joins where the pool would join it. Not inside the
     trampoline: on wasm a thread started from a pool worker is started by the page's main thread, which may be the one blocked at the
     barrier. Every walk reads the three as the hand-outs they stand for (`jobSeam`), so a nested one is no task wait. The fixtures run
     alike on both lowerings, so `check-fiber-target` pins which one each target gets.
   - **Overflow names the clause:** a `kama_fiber` and a thread each carry a `stackKind` (a fiber's or an isolate's, a job's, a chunk's, a
     pool thread's own). **A defect fixed alongside:** a pool thread was armed as an isolate's, so a job or a chunk that outgrew its 8 MiB
     said ``isolate stack overflow (8 MiB; `spawn(stack: …)` to raise it)``, a clause no job can take (`trap/pool_worker_stack_overflow`).
     The CET refusal names both forms, which inherit it (KR-238).
   - **Refused:** `stack: 0`, `@noheap` (a stated stack is mapped the first time a thread runs one; `spawn fiber` is refused for the same
     reason), and bare metal, which has neither a switch nor a second thread (KR-233).
   - **Fixtures:** `spawn_job_stack` (past a pool thread's 8 MiB, beside a job with none and one sized at run time, and a job that hands out
     again from its stated stack), `spawn_job_stack_fiber`, `spawn_job_stack_caller` (`setJobThreads(count: 1)`), `parfor_stack_pool` (64
     chunks, nested), `job_stack_cross_unit.d`, three traps, and xfails `spawn_job_stack_zero`, `noheap_{spawn_job,parallel_for}_stack`,
     `bare_metal_spawn_job_stack` and `park_window_spawn_job_stack`; `xfail/spawn_job_stack` went. The pool's 43 fixtures passed san, TSan
     and wasm (11 skipped there: fibers, raw sockets, a native stack trap). **Mutants**, each failing what it must: the switch bypassed (all
     five stack fixtures), a stack's kind and a pool thread's left unset (their traps), the thread lowering on a native target
     (`check-fiber-target`), the seam names dropped from `jobSeam` (wasm refuses both positives), `kama_fiber_switch` in the trampoline
     (the park xfail). One survived, a cut for the trampoline in the job walk, which finds nothing there to refuse; it went.
   - **The gate** (`docs/benchmarks/jobs-stack-{m4,linux}.tsv`; `bench/jobs`' `kama-thread` arm restated as `kama-stack`, with
     `kama-job-stack`, and `kama-base-stack`, `0.9.1089`'s build of the same loop, which started a thread per chunk). µs a hand-out, the
     median over rounds, and `stack:` against the same loop without it, paired by round, with kama's second run beside it as the noise floor.
     The M4, 7 rounds interleaved, 658 runs, no checksum disagreement:

     | | tight k=4 | tight k=16 | frame k=10 | frame k=16 | phase-100us k=16 | phase-1ms k=16 | tasks-100us | tasks-1ms |
     |---|---|---|---|---|---|---|---|---|
     | no `stack:` | 3.93 | 5.41 | 3.32 | 3.65 | 42.2 | 280.5 | 38.1 | 412.6 |
     | its second run | 0.990 | 1.004 | 1.118 | 0.882 | 0.978 | 1.001 | 1.077 | 1.025 |
     | **`stack:`** | **1.022** | **1.007** | **1.264** | **1.315** | **1.100** | **1.009** | **1.185** (job: 1.072) | **1.007** (job: 1.077) |
     | a thread a chunk, before | 10.3 | 20.9 | 42.3 | 65.3 | 4.74 | 1.27 | 3.00 | 1.23 |

     - **What `stack:` costs is tens to a few hundred ns a task, inside the noise** wherever the loop carries work. It shows only in the
       frame rows, whose caller spins 1.4 ms between hand-outs, so each starts cold: on the M4 about 1 µs a hand-out at k=10 and 16, 60–90
       ns a chunk, and on Linux 270 ns for one chunk at k=1 and 190 at k=10, against the C probe's 26–50 ns a switch on a warm stack.
     - **A thread a chunk cost 10 to 65 times the loop on the M4's short shapes, and 16 to 180 on Linux's;** a frame's p99 at k=16 fell
       from 2.8 ms to 10 µs on the M4.
     - **Not the change, and found by it:** at k=1 on the tight and frame shapes the loop *without* `stack:` measured 0.52 µs against the
       base's 0.28 in this run. The chunk's instructions are identical in both binaries, and only its address differs (64-byte aligned in
       the base, 8 bytes past in the new one); built with `-falign-functions=64` the new compiler's binary ran 0.28–0.29. It shows only where
       a chunk is a four-instruction loop with no work in it.
     - **Linux arm64** (the bench VM, 6 vCPUs, not nested), 5 rounds interleaved, 470 runs, no checksum disagreement:

       | | tight k=4 | tight k=16 | frame k=1 | frame k=10 | phase-100us k=16 | phase-1ms k=16 | tasks-100us | tasks-1ms |
       |---|---|---|---|---|---|---|---|---|
       | no `stack:` | 1.95 | 3.68 | 0.41 | 6.21 | 55.5 | 334.6 | 46.6 | 430.9 |
       | its second run | 0.978 | 1.154 | 0.944 | 1.102 | 0.904 | 0.997 | 1.072 | 0.964 |
       | **`stack:`** | **1.039** | **0.986** | **1.447** | **1.393** | **1.016** | **0.961** | **1.036** (job: 1.117) | **0.967** (job: 1.013) |
       | a thread a chunk, before | 46.8 | 130.1 | 181.5 | 51.3 | 9.78 | 2.61 | 3.85 | 1.36 |

       The plain loop is level with `0.9.1089`'s at every k here, k=1 included (0.37 against 0.39 µs), which is what says the M4's k=1 rows
       are that binary's layout.
   - **Owed:** Windows' cost a task, unmeasured: there `kama_fiber_free` deletes the fiber every time (`DeleteFiber`), with no idle list,
     so each stated task makes one (`CreateFiberEx`). The Windows box runs `kama-stack` and `kama-job-stack` there.

Precedent, named in the 2026-11-28 session and not re-read for this map: Rayon's `scope`, TBB's `task_group`, OpenMP's `task`, Cilk's
`cilk_spawn`, Go and Swift's `TaskGroup` start at the spawn; only the batch calls (Rayon's `join`, .NET's `Parallel.Invoke`) take every child at once.

#### Decision 17's split: which spelling, briefed 2026-12-02, ruled 2026-12-03

Decision 17 (ruled 2026-11-05) lets a view go to a scope child and gives a safe split that makes two. It left the split's spelling to this
brief. The program it is for, today refused at the `spawn job` line (`xfail/spawn_job_view`):

```kama fragment
fn void sortPar(View<int32> v) {
    if (v.length() < 4096) { sortUnstable(v: v); return; }
    isize m = partition(v: v);
    match (v.splitAt(index: m)) {                                // the ruled spelling, S1
        case Halves(before: l, after: r): {
            scope { spawn job sortPar(v: l); sortPar(v: r); }    // one half handed out, the other run here
        }
    };
}
```

**Two corrections to decision 17's text, from probing 0.9.1049.** `View.slice` is an `unsafe fn` in its body only; safe code calls it, and two
overlapping `slice`s of one view pass to one call today (`both(a: v.slice(…), b: v.slice(…))` builds and runs), which one thread may do. So what
is missing is not a safe way to make two views but a way for the compiler to know they are **disjoint** when they go to two threads. And
"`borrow v.before(at: m) as l, v.after(at: m) as r`" breaks two window rules, not one: a mint takes no arguments, and one storage takes one
name. It also writes `m` twice, so two different values of it would overlap.

| | what makes two parts | why the two cannot overlap |
|---|---|---|
| Rust | `split_at_mut(mid)`, a pair | an `unsafe` body behind a safe signature |
| C++ | `span.first(m)`, `span.subspan(m)` | nothing checks |
| C# | `Span.Slice` | nothing checks |
| Zig | `s[0..m]`, `s[m..]` | nothing checks |

(Recalled, not re-read for this brief. Rayon's `join` over `split_at_mut` is the shape this decision copies.)

**S1 (ruled): a method that answers both halves, taken apart by `match`.** `View<T>.splitAt(index:)` and `ConstView<T>.splitAt(index:)` answer
an enum of two views, `ViewHalves<T>` and `ConstViewHalves<T>`, each `Halves(before:, after:)`, as `TcpStream.split` answers `TcpHalves`'s
`Halves(reader:, writer:)`. It traps past the end, as `slice` does. (Briefed as `splitAt(at:)` answering `SplitView<T>`'s `At`; see the ruling.)
*Probed:* an enum whose payloads are two views, returned and matched, builds and recurses today, so it needs no grammar and no window rule.
What the compiler learns is that the payloads of **this** std type are disjoint, by the type's identity, as it knows `Atomic`.
**Sacrifice:** one `match` and one indent per split, and a trusted std type, where a program's own split of its own view cannot be told so.

**S2: `borrow v.splitAt(at: m) as l, r { … }`.** A window that mints two names from one host. **Sacrifice:** a grammar change (four artifacts and the
pins) for a form the `match` already spells, and a third kind of `borrow` host.

**S3: a view of two views with accessors** (`Halves<int32> h = v.splitAt(at: m); … h.before() … h.after()`). *Probed:* it runs today; a view's
fields are always private, so each half is a call. **Sacrifice:** the same trust in a std type, and a call's result is no place, so the
prefix rule has nothing to name; the compiler would have to know the two methods.

**S4: an attribute any enum of views may carry** (`@disjoint`), so a package's own split counts. It is S1 with the trust written down, and an
`unsafe` claim. **Verdict: scheduled after decision 17's views, and shipped `0.9.1100`** as a checked claim rather than an `unsafe`
one (SPEC *What a child may borrow*); `ViewHalves` carries it.

**The rules either way, each one a child's, not a new kind.**
1. A view argument of a scope child is allowed for every `spawn` form, its element `Sendable`; a held child takes none, as it takes no `ref`.
2. Two children's views are disjoint when their hosts are disjoint places, or when they are the two halves of one split. Two `ConstView`s share.
3. While a child holds a view, the scope's body may not use that view, the view it was split from, or their host, until the brace; the other
   half stays usable. This is `parallel_for`'s "reach it only through the element" (`emitParallelFor`), whose alias walk it reuses.
4. A view made by `slice` inside a window carries its window's host and nothing finer, so two slices of one view never go to two children.

**GOALS.** #1: the split is std code and the proof the compiler's, as the pool's is. #3: nothing shared is new. #4: one way to make two views, the
way std already takes one value apart. #5: the split is written at the place it happens, with its index.

**Ruled 2026-12-03, as recommended, with 17b's names corrected first.** The maintainer asked whether the recommendation was the production
answer and ruled it if so. Checked against std's own spellings, two names were not, and were corrected before the ruling:
- **17a: S1.** `match` is already the one way std takes a value apart into two owners (`TcpStream.split`), so the split adds no grammar and
  no window rule. The trust in a std type is Rust's `unsafe` body behind `split_at_mut`'s safe signature, stated as a type, and S4 (`@disjoint`,
  `0.9.1100`) writes it down for a package's own split, checked when a value is built.
- **17b: `splitAt(index:)` answering `ViewHalves<T>` / `ConstViewHalves<T>`, each `Halves(before:, after:)`.** std names a position in a
  collection `index:` (`DynamicArray.insertAt(index:, item:)`, `remove(index:)`), where `splitAt(at:)` said "at" twice. And `TcpStream.split`
  answers `TcpHalves::Halves`, so every split in std is taken apart by `case Halves(…)`. Two enums may share a variant name
  (`TcpHalves::Halves` and `TcpUnjoined::Halves`, both in `std::net`).
- **17c: yes,** `ConstView.splitAt` in the same commit: the read half of one method. Two `ConstView` halves share in any case (rule 2), so it is
  for symmetry and for a reader recursing over halves, never needed for the proof.

#### Decision 17's views: as built, `0.9.1061`–`0.9.1062`

The build map (prepared 2026-12-03 on `0.9.1049`) shipped in two commits, with SPEC *What a child may borrow* the record.
- **std, `0.9.1061`:** `View.splitAt(index:)` and `ConstView.splitAt(index:)`, `@trackCaller`, answering `ViewHalves<T>` /
  `ConstViewHalves<T>` (`view_split_at`, `trap/view_split_at_past_end`). Probe P1 held once `0.9.1060` let a generic
  caller recurse over the halves without a turbofish. The probe's registrations for a `SortedMap` program rose 470 → 555
  (`check-probe-volume`'s ceiling raised) with no measurable change in its time (245.5 → 244.2 ms).
- **compiler, `0.9.1062`:** `spawnArgs` passes a view for a bare child of every form (`childView`), a held child takes none,
  and a contract value stays refused (`xfail/spawn_contract_arg`). A view's place is its storage's (`childViewPlace`): a
  `borrow` alias's host, a view parameter's own name, or, recorded where `emitMatchSwitch` binds a half of std's
  `ViewHalves`/`ConstViewHalves`, the receiver's place plus a split step `%<line>#<id>/<half>`. `placesConflict` reads two
  different splits, or a split beside an element (`[]`), as overlapping, and two halves of one split as disjoint.
  `bundleBorrow`'s tail is `childHold`, shared by both kinds of child. The scope body's use walk, `frozenWriteConflict` and
  the loop rule canonicalize a used view name through the same map (`canonPlace`), and `forEachPlaceUse` leaves a view
  argument of a later `spawn` to the children's rule, as a `ref` one. An isolate's view meets the `Sendable` gate on its
  element. Probe P3 held, read from the code: `placePath` answers a payload binding's use by its own name.
- **Rule 4, as built: a view made by `slice` or any other call is refused as a child's argument.** The map gave it its
  roots' place and nothing finer. A view local may be stored into again, and a store is judged by depth only, so the
  storage it names would need tracking over every store in its function, a loop's later passes included. Refusing it
  costs nothing a program needs: any range of a view is two `splitAt`s away, and "one way to make two views" is the
  brief's own GOALS line.
- **Fixtures:** `spawn_job_split_sort` (a million `int32`s, parallel quicksort over `splitAt` halves, split again past the
  pivot, checked against `sortUnstable`), `spawn_view_children` (a job, a fiber and an isolate; two readers; three
  writers over a split split again); xfails `spawn_job_view_{body_use,half_twice,two_splits,writer_reader,slice}`,
  `spawn_view_held`, `spawn_view_not_sendable`, `spawn_fiber_view_loop`, and `spawn_fiber_view_bundle` now refused by
  the escape check. `spawn_view_arg` and `spawn_job_view` compile now, and went. **Mutants**, each failing its xfail:
  the different-splits rule, the use walk's canonicalization, the escape check.

<a id="s6-pool-size"></a>

### Sizing the job pool of a program that starts it before `main` (KR-356)

Filed 2026-11-09, when the job pool shipped (`0.9.889`, SPEC *Data parallelism*). The pool starts at the first `parallel_for`
that runs, or at `setJobThreads(count: n)`, which sizes it; a running pool is not resized. A program whose `@noheap` code reaches
a `parallel_for` cannot start the pool there, so `main` starts it first with `cpuCount()` threads (decision 4), and a
`setJobThreads` in `main` then answers `Err(Started)`: that program has no way to choose its pool's size.

| | sized by | when |
|---|---|---|
| Rayon | `RAYON_NUM_THREADS`, or `ThreadPoolBuilder::build_global` | before the first use; `build_global` after it is an error |
| OpenMP | `OMP_NUM_THREADS`, `omp_set_num_threads` | the variable at start, the call before the next region |
| Go | `GOMAXPROCS`, `runtime.GOMAXPROCS` | the variable at start, the call at any time |
| Java | `java.util.concurrent.ForkJoinPool.common.parallelism` | a system property, read at the common pool's first use |

**Verdict: scheduled.** Every peer lets a program size its pool before any of its code runs, and kama has no such way for the
one program that starts the pool before `main`. The spelling wants a ruling: the environment, as all four (`KAMA_JOB_THREADS`,
read by the pre-`main` start only, which keeps it out of every program that sizes its pool itself); a manifest key, fixed at
build time and greppable; or a pool that may be resized while it runs, as Go's is, which would also let `setJobThreads` answer
after the start.

<a id="s6-windows-io"></a>

### Step 8: fibers over Windows completion I/O (KR-3, with zero-copy `sendFile` on Windows)

**Status: brief written 2026-11-09 on `0.9.886`, measured on the Windows box (Windows 11 Home 26200, a client edition).
Ruled the same day: C1 to C10 as recommended. Built `0.9.900`–`0.9.903` (four runtime commits, *As built* below); the
hand-off fixture under load, `fiber_net_timeout_handoff`, added 2026-11-10 (*What this does not close*): no wake lost.** The maintainer's bar, stated with the ruling: correctness first, then the
best of the peers where it can be had, and on par with them otherwise. Against that bar C3 is the one decision that trails a
peer, and it trails Go only on a pipe operation that pends; sockets stay on AFD readiness (decision 6), so C3 never touches
them. Step 8 of [fibers.md](design/fibers.md)'s map, and the Windows box's (*Who*, above). It adds no surface:
every decision below is how calls std already has behave on Windows, and where they stop holding a core. Everything marked
*measured* comes from `bench/winio/` (`run.sh`; results in `docs/benchmarks/winio-windows.tsv`), everything else says
*predicted*.

**What a fiber gets on Windows today** (`today.kama`; µs, the median of three rounds' medians of 200, as every timing below
is unless it says otherwise):

| | 100 µs asked | 1 ms | 5 ms |
|---|---|---|---|
| a thread's `sleep`: a high-resolution waitable timer per call | 530 | 1,537 | 5,408 |
| a fiber's `sleep`: the timer heap, waited on the Poller's millisecond `GetQueuedCompletionStatusEx` | 15,507 | 15,546 | 15,518 |

And on a fiber these hold the whole core, so every other fiber on it stops until they return:
- a read or write of a `Command` pipe, since `kama_pipe` is the C library's anonymous `_pipe`, which has neither readiness nor
  overlapped I/O (`kama_os.h`, the fiber path is `!_WIN32`);
- `Process.wait()`, a `WaitForSingleObject(INFINITE)`, and `Command.run()`'s capture, a thread for stderr and then a join;
- `Poller.wait`, step 7's by its ruling (C8).

`sendFile` copies through 8 KiB (`sendFileCopy`), a row of its own until it shipped here (`0.9.903`). Nothing a program writes changes; what these lines do does:

```kama fragment
sleep(d: Duration.fromMillis(ms: 1));                          // on a fiber: 15.5 ms today, 1.5 ms after C2
Result<isize, IoError> r = p.stdout().read(into: buf.viewMut()); // on a fiber: holds the core today, parks after C5
Result<ExitStatus, IoError> w = p.wait();                      // holds the core today, parks after C7
Result<isize, IoError> n = conn.sendFile(file: f, offset: 0, count: size);  // copies today; TransmitFile on a server after C4
```

**The fact that shapes it.** A handle joins one completion port for life (Go 1.25's release notes), and kama runs a port per
isolate whose sockets and pipe ends move between isolates (decision 13). Go has one port per process, so it binds every handle to
it; kama cannot, or a handed-off socket would complete on the port of the isolate it left.

#### What others do

| | a timer on the port | where a completion lands | `sendFile` | a child's pipes | a pipeline's handed-on end | a child's exit |
|---|---|---|---|---|---|---|
| Go | a high-resolution timer and a wait packet per thread (cf52e70, Go 1.23) | one port per process, handles bound | overlapped `TransmitFile`, skipped on client editions since golang#73746 (2025) | `CreatePipe`, synchronous; a blocked read holds a thread and the scheduler moves on | — | `WaitForSingleObject`, blocking |
| Rust std | (`thread::sleep` high-resolution since 1.75) | — | none | the parent's end overlapped, the child's synchronous; unnamed via `NtCreateNamedPipeFile` since 1.89, `\\.\pipe\` named before | a relay thread, always (`spawn_pipe_relay`, rust#95759) | blocking |
| tokio / mio | the millisecond wait; tokio documents Windows' coarser timers | one port per runtime; mio's named pipe copies through its own buffers | none | `spawn_blocking` over synchronous pipes | — | `RegisterWaitForSingleObject` |
| libuv / Node | the millisecond wait | one port per loop, handles bound | a `_read`/`_write` loop | the parent's end overlapped, the child's synchronous by default | — | `RegisterWaitForSingleObject`, posted to the port |
| .NET | — | the thread pool's port | synchronous `TransmitFile`; the async form is `TransmitPackets` | .NET 11: the read end overlapped through a named pipe (whether it is in the release: unverified) | — | the thread pool's registered wait |
| Java | — | wepoll (AFD) on a poller thread | `TransmitFile` only behind `jdk.nio.enableFastFileTransfer`, off by default | `CreatePipe`, blocking | — | — |
| Zig 0.15, Python's asyncio | — | — / the proactor's port | — | the parent's end overlapped (Zig: stdout and stderr; asyncio: all three) | — | — |
| Boost.Asio | a plain waitable timer on a thread that posts to the port | one port per `io_context` | — | — | — | — |

Sources: [cf52e70](https://github.com/golang/go/commit/cf52e709977d331a70df9463cf9e307024b6779f),
[Go's sendfile](https://github.com/golang/go/blob/master/src/internal/poll/sendfile_windows.go),
[golang#73746](https://github.com/golang/go/issues/73746), [Go 1.25 notes](https://go.dev/doc/go1.25),
[Rust's child pipes](https://github.com/rust-lang/rust/blob/main/library/std/src/sys/process/windows/child_pipe.rs),
[rust#95759](https://github.com/rust-lang/rust/issues/95759), [rust#116461](https://github.com/rust-lang/rust/pull/116461),
[mio's named pipe](https://github.com/tokio-rs/mio/blob/master/src/sys/windows/named_pipe.rs),
[tokio's process](https://github.com/tokio-rs/tokio/blob/master/tokio/src/process/windows.rs),
[libuv's pipe.c](https://github.com/libuv/libuv/blob/v1.x/src/win/pipe.c), [libuv's fs.c](https://github.com/libuv/libuv/blob/v1.x/src/win/fs.c),
[.NET's SocketPal](https://github.com/dotnet/runtime/blob/main/src/libraries/System.Net.Sockets/src/System/Net/Sockets/SocketPal.Windows.cs),
[OpenJDK's FileDispatcherImpl.c](https://github.com/openjdk/jdk/blob/master/src/java.base/windows/native/libnio/ch/FileDispatcherImpl.c),
[Zig's Child.zig](https://github.com/ziglang/zig/blob/0.15.2/lib/std/process/Child.zig),
[asyncio's windows_utils](https://github.com/python/cpython/blob/main/Lib/asyncio/windows_utils.py),
[Asio's win_iocp_io_context](https://github.com/boostorg/asio/blob/develop/include/boost/asio/detail/impl/win_iocp_io_context.ipp),
[TransmitFile](https://learn.microsoft.com/en-us/windows/win32/api/mswsock/nf-mswsock-transmitfile),
[NtAssociateWaitCompletionPacket](https://learn.microsoft.com/en-us/windows/win32/devnotes/ntassociatewaitcompletionpacket),
[ReadFile](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-readfile).

#### The decisions

**C1: one way for the OS to wake a scheduler, a wait completion packet into its own port.** `NtCreateWaitCompletionPacket` and
`NtAssociateWaitCompletionPacket` queue a packet on a port when a waitable object is signaled. Microsoft Learn documents them and
says to reach them through `GetProcAddress`. It names no minimum version; Go relies on them on every Windows 10, and kama's floor
is Windows 10 1803. Measured (`facts.c`):
- an event set on another thread delivers as fast as a post straight to the port: 1.2 to 3.0 µs, the median of 2,000, over
  three runs;
- a child's process handle delivers when the child exits, and when it already had (the association reports `AlreadySignaled`
  and the packet still comes);
- associating and cancelling costs 0.52 µs;
- **a port is refused as a target** (`STATUS_INVALID_PARAMETER_3`), so a `Poller` cannot be nested this way (C8).

It serves C2's timer, C3's operations and C7's exit, so a scheduler's loop stays one `GetQueuedCompletionStatusEx`. The packets it
reads become four kinds: an AFD poll, a waker, the timer and a wait record. Today every packet with an OVERLAPPED is taken for an
AFD poll (`kama_poller_wait`).

**Option: the thread pool's registered waits** (`RegisterWaitForSingleObject`), which libuv, tokio and .NET use for a child's exit.
**Sacrifice:** a waiting thread in every process, and a hop through it on every wake: a thread relaying into a port measured 4.0 to
9.4 µs over the same runs.

**C2: a high-resolution timer per scheduler**, Go's (cf52e70), as decision 11 ruled. Each scheduler makes one
`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` timer and one wait packet when it starts. When the earliest deadline changes it sets the
timer and associates the packet, and the port's wait itself has no timeout. Measured (`timer.c`, µs):

| asked | today's fiber: the tick | the timer's packet | a thread's `sleep` today |
|---|---|---|---|
| 100 µs | 15,538 | 528 | 532 |
| 1 ms | 15,517 | 1,535 | 1,530 |
| 5 ms | 15,523 | 5,393 | 5,440 |

- A fiber's sleep becomes a thread's, and none of the timer's 1,800 ended early.
- Moving the deadline costs 0.96 µs (cancel the packet and the timer, set, associate), paid only when the earliest deadline moves.
- The floor of about 0.5 ms is the high-resolution timer's own here, and a thread's sleep has it too.
- The three fixtures that say "~16 ms until KR-3 step 8" tighten (`fiber_channel_timeout`, `fiber_channel_remote`,
  `fiber_isolate_join`).

**Option: `timeBeginPeriod(1)`**, Go's fallback where the high-resolution timer is missing. **Sacrifice:** the whole process's tick,
which `kama_time.h` already refuses for a thread's sleep; kama's floor has the timer, so there is no fallback to write.

**C3: an overlapped operation completes through its event, as a wait packet into the port of whoever waits; no handle is bound to
a port.** Measured (`complete.c`: two threads with a port each play ping-pong over an overlapped named pipe, one byte each way;
ns a round trip of 50,000):

| bound to its owner's port (Go, libuv) | bound, no packet on success | its event, as a wait packet | one process port and a router thread | blocking anonymous pipes (a thread today) | its event, waited on by a thread, no port |
|---|---|---|---|---|---|
| 13,769 | 14,123 | 14,134 | 30,710 | 12,028 | 10,702 |

- **What it costs.** At most about 0.6 µs per operation that pends, the price of the association: 3% on this round trip, which is
  two pends of one byte, and between 1% and 10% in three earlier runs. This box's noise between runs is as large.
- **What it buys.** Nothing is bound, so a socket or pipe end handed to another isolate completes on the port of whoever waits on
  it, and a program can still bind a handle it adopts.
- **A thread loses nothing.** Off a fiber the same overlapped operation waits on its own event with no port, which measured within
  this box's noise of a blocking anonymous pipe (the last two columns), so making a `Command` pipe named and overlapped (C5) costs
  a thread that reads it nothing measurable.
- **Where it lives.** The OVERLAPPED, the buffer and the event live on the parked fiber's stack, as a socket's wait record does
  (decision 15), so a wait allocates nothing. The event is the fiber's, made at its first wait (0.49 µs) and kept.
- **Cancelling.** A deadline cancels with `CancelIoEx`, and the fiber still waits for the completion before it resumes, since the
  kernel owns the OVERLAPPED and the buffer until it arrives.

**Option: bind at first use, and use the event only once a handle has moved** (an event with its low bit set keeps the bound port's
packet away). **Sacrifice:** two paths to test, for 0.6 µs a pend, and a bound handle that a program adopts into its own port
cannot complete there (Go 1.25 makes such a handle synchronous). **Option: the router. Sacrifice:** twice the round trip and more (2.2 times here).
**Option: completion routines** (`ReadFileEx`), which the kernel runs as an APC on the thread that issued the operation, so
they too follow the isolate and need no event. Weighed after the brief was first written, not measured. **Sacrifice:**
`TransmitFile` takes no completion routine, so `sendFile` would need a second mechanism. And an APC runs inside any alertable
wait on the thread, a foreign library's `SleepEx` included, so kama's completion code would run in the middle of C code that
never expected it.

**C4: `sendFile` is `TransmitFile` on a server edition, and keeps the copy on a client edition** (its own row until it shipped). Measured (`transmit.c`,
loopback, MB/s, medians of 3):

| senders | 64 KiB: copy / `TransmitFile` | 1 MiB | 64 MiB |
|---|---|---|---|
| 1 | 639 / 1,579 | 758 / 2,270 | 650 / 1,829 |
| 2 | 1,079 / 3,149 | 1,288 / 2,828 | 1,223 / 2,564 |
| 4 | 1,679 / 2,587 | 1,931 / 3,966 | 1,776 / 3,144 |
| 16 | 3,115 / 3,058 | 3,215 / 4,167 | 2,261 / 2,398 |

- **Why not on a client edition.** A client edition runs two `TransmitFile`s at a time, system-wide: "the third request will wait
  until one of the previous requests is completed" (its documentation). Measured: 300 ms after four began, two readers held bytes and
  two had none, and two of eight.
  - Loopback hides the cost, since two senders saturate it.
  - A peer that stops reading holds a slot, so two of them stall every `sendFile` on the machine, other programs' included.
  - Go stopped using it on client editions in 2025 for exactly that (golang#73746: a file server stuck at two transfers).
  - A server edition has no such limit, and CI's Windows runner is one, so the zero-copy path is tested there and the copy here.
- **The file's position.** `TransmitFile` moves it: 0 before and 557,056 after sending 512 KiB from 512 KiB (measured). A second call
  from an offset the position has passed fails with `WSAEINVAL` (measured). SPEC says `sendFile` never moves the cursor, so it sets
  the position to the offset before each call and puts it back after, as Go seeks.
- **A deadline resets the connection.** A `TransmitFile` cancelled by `CancelIoEx` ends with `ERROR_OPERATION_ABORTED`, and a later
  `send` fails with `WSAECONNABORTED` (measured). A `sendFile` whose write deadline passes leaves a socket fit only to close, which
  is what a server does after `TimedOut` anyway. SPEC says so.
- **The rest.** A socket the program made non-blocking keeps the copy, which keeps `WouldBlock`. A call moves at most 2,147,483,646
  bytes. On a thread it waits on the event, as a fiber parks on it.

**Option: `TransmitFile` on every edition** (.NET's synchronous `SendFile`). **Sacrifice:** on a desktop, two slow peers stall all
the others. **Option: the copy everywhere** (libuv; Java by default). **Sacrifice:** 2.5–3.0 times one sender's throughput on a
server.

**C5: a child's pipes are a named pipe pair, the parent's end overlapped and the child's synchronous** (ruled 2026-10-30), **made
through the documented calls.**
- **How.** `CreateNamedPipeW` makes `\\.\pipe\kama-<pid>-<n>-<random>` with `FILE_FLAG_FIRST_PIPE_INSTANCE`,
  `PIPE_REJECT_REMOTE_CLIENTS` and one instance, then `CreateFileW` opens the child's end. If another client connected first,
  that second call fails and the pair is made again. libuv, Python, Zig, .NET and Rust before 1.89 make it this way; Rust 1.89
  makes an unnamed pipe through `NtCreateNamedPipeFile`, which Microsoft does not document.
- **What it costs.** Nothing measurable. 256 MiB in 64 KiB blocks (`pipes.c`) reads at 7.8–10.9 GB/s overlapped, against 7.5–11.2 for
  `_pipe` read blocking.
- **How a call runs.** On a fiber a read or write is C3's operation. On a thread it is the same call waiting on its event, with a
  blocking read's meaning.
- **What stays as it is.** An inherited standard stream or a console still holds its core on a fiber: an anonymous pipe and a
  console have neither readiness nor overlapped I/O, so it waits for step 7's pool. SPEC says so beside the POSIX rule.

**Option: Rust's unnamed pipe. Sacrifice:** an undocumented call, against nothing a name costs here.

**C6: a pipe end handed out goes through a relay thread, as Rust's does.** SPEC says `intoDescriptor()` and
`duplicateDescriptor()` hand a pipe end kama made back blocking. On Windows the overlapped mode belongs to the handle's file object,
and nothing makes a synchronous one: `ReOpenFile` refuses both ends (error 5 on the server end, 231 on the client), and setting
`FileModeInformation` to synchronous is refused (`STATUS_INVALID_PARAMETER`), all measured. So a pipeline either hands the
overlapped end on, or relays.
- **Handed on, it worked in every run.** A C-library reader, a C-library writer and `findstr` each passed 10 of 10, because
  `ReadFile` with no OVERLAPPED waits on the handle when the call pends.
- **It is still documented as broken.** `ReadFile`'s documentation says the OVERLAPPED "must not be NULL" on such a handle and that
  the read "can incorrectly report that the read operation is complete". That happens once two operations share the file object: a
  child reading from two threads, or a parent still reading its duplicate.
- **Rust hands on nothing since rust#95759.** `Stdio::from(ChildStdout)` always goes through `spawn_pipe_relay`.
- **So on Windows** `intoDescriptor()` makes an anonymous pipe and a thread that copies into it until either side ends, and answers
  the pipe's synchronous end. Measured: 3.5–5.3 GB/s through the relay, half a direct pipe and still far past what a child
  consumes. It is the same reason `Stdio` refuses a socket on Windows.

**Option: hand the overlapped end on. Sacrifice:** a contract the OS documents as broken, to save half of a ceiling no pipeline
reaches.

**C7: a child's exit is a wait packet on its process handle, and `Command.run()` captures with no thread.**
- `Process.wait()` parks on a fiber (C1, measured); off a fiber it waits as it does today.
- `run()`'s capture on a fiber reads both pipes as C3's operations and takes the exit as a packet.
- On a thread it issues both reads and waits on their two events with `WaitForMultipleObjects`, as Rust's `read_output` does,
  instead of today's thread for stderr.
- libuv, tokio and .NET wait through the thread pool (C1's option); Go blocks a thread.

**C8: `Poller.wait` on a fiber stays with step 7, as ruled.** Measured: a port cannot be a wait packet's target (C1).
`WaitForSingleObject` on a port does return once a packet is queued, and leaves it there, so a pool thread could wait while the
fiber drains the port itself (4–8 µs a wake, measured). But `WaitForSingleObject`'s documentation lists no completion port among
the objects it waits on. Recommended: step 7's pool thread calls `kama_poller_wait` itself, as ruled, using documented calls only.

**C9: an AFD park stays as it is.** fibers.md's step 2 said step 8 "may pool" the poll state. Measured: what a park could save is
72 ns, a `malloc` and `free` (21) and the base-handle `WSAIoctl` (51; with no layered provider it answers the socket itself). A
fiber's TCP round trip, which is two parks, takes about 18 µs (`today.kama`), so the saving is under 0.5%, not worth the code.

**C10: `WSA_FLAG_OVERLAPPED` on the two sockets that lack it** (decision 13): a duplicate (`kama_desc_dup`) and a socket received
from another process (`kama_recv_fds`). An accepted socket takes its listener's, which kama made. A socket the program adopts is as
its maker made it; `socket()` sets the flag by default. `sendFile` on an adopted socket without it is probed in the build
(*predicted*: `TransmitFile` completes synchronously and holds the core for the count, so such a socket takes the copy).

#### What this does not close, and what it touches

- **A socket handed between isolates can briefly hold two AFD polls:** the old isolate's cancel in flight, and the new one's arm.
  OpenJDK keeps one poll per socket for that reason ([wepoll#35](https://github.com/piscisaureus/wepoll/issues/35)), and
  [JDK-8334574](https://bugs.openjdk.org/browse/JDK-8334574) is open. kama lets each isolate hold its own poll on the socket, and
  `fiber_net_timeout_handoff` (2026-11-10) shows no wake is lost when the two overlap. Four isolates pass 32 socket pairs round a ring, 40 hops
  each. On every hop a read times out, which cancels that isolate's poll, and the pair goes straight to the next
  isolate, which reads it again. A scratch probe of the AFD arm counted the next isolate arming its own poll inside the
  old one's cancel window in 162 to 569 of each run's 1,280 hops, and every read still got its wake: 400 runs here (200
  of them two at a time) passed, at a median of 160 ms. The fixture can fail: with one read completion in 50 dropped,
  every run answered "lost wake" (exit 2) in 5.2 s, flagging as many pairs as completions were dropped.
- **KR-202, DNS.** `GetAddrInfoExW` takes an OVERLAPPED with an event on Windows 8 and later, so a lookup with a deadline is
  C3's operation on Windows, with no pool of kama's; `ws2_32` runs each pending lookup on a thread of its own pool
  (measured 2026-12-13, [KR-202](#s1-async-dns)).
- **A file watcher** (`std::fs::Watcher`, built `0.9.955`). `ReadDirectoryChangesExW` is C3's operation.
- **KR-296, cancellation.** A cancelled fiber parked on an operation cancels it and still waits for its completion.
- **KR-265, a virtual clock.** It replaces C2's timer, not the packets.
- **KR-245, `@noheap` per isolate.** The timer and its packet are made with the scheduler, and a wait allocates nothing.

#### Build order, once ruled

Each commit bumps VERSION, with fixtures on this box and CI's Windows leg; POSIX and wasm are untouched.
1. **The packet and the timer (C1, C2).** `kama_sched.h`'s Windows arm and `kama_poller_wait`'s packet kinds. The three fixtures'
   notes go and their bounds tighten, and a `fiber_sched` check waits under a millisecond on Windows.
2. **A wait record and a child's exit (C3's record, C7's exit).** `kama_proc_wait_parked` on Windows, and `schedtest.c`'s check 38
   runs there.
3. **The pipes (C5, C6, C7's capture).** `kama_pipe` for `Command`, `kama_file_read` and `write` on a fiber, and the relay at
   `intoDescriptor` and `duplicateDescriptor`. `proc_fiber_pipe` parks on Windows, and `schedtest.c`'s checks 34–37 get their Windows
   arms.
4. **`sendFile` (C4, C10).** `kama_send_file` on Windows, the edition check (`IsWindowsServer()`), the position kept and the deadline's
   reset; `net_send_file` checks the cursor and the bytes; the two `WSA_FLAG_OVERLAPPED` paths. The zero-copy `sendFile` row closes.
5. **The docs.** SPEC's *Pipes and children on a fiber*, *Sending a file* and the sleep resolution; `docs/platforms/windows.md` (the
   two-at-a-time limit, the position rule); fibers.md's step 8 row.

**Size L**: four runtime commits where the map said M, with no compiler change and no surface.

#### As built (`0.9.900`–`0.9.903`, 2026-11-09/10)

What the build measured that the brief did not know, and the two places it refined a decision's wording:
- **C3's event is the END's, and the packet the FIBER's.** The event lives in the `File` (made at its first operation),
  so a thread's pipe read makes nothing per call either; the packet is made at a fiber's first handle park and kept,
  since C3's 0.6 µs a pend was measured with a kept packet. Measured through a child (`procutil cat`, one byte there and
  back): a thread unchanged, a fiber +1.7 µs a pend over holding the core, what C3's event arm costs against a thread.
- **C7's capture shares ONE manual-reset event between both reads**, reset before both are looked at, so a thread and a
  fiber run one loop; two events and `WaitForMultipleObjects` were the brief's wording.
- **C10 needed no change:** a duplicate keeps its original's mode, overlapped, with the flag or without it (measured).
  A socket another program made without the flag holds the thread in `TransmitFile` for the whole count even with an
  OVERLAPPED (measured, as predicted), so `sendFile` reads its `FileModeInformation` and copies for it.
- **`TransmitFile` refuses a count running past the end of the file** (WSAEINVAL, as it refuses an offset past it), so
  the count is cut at the end; 0 means "to the end".
- **The write deadline is a timed wait record**, cancelled when the deadline comes first: `NtCancelWaitCompletionPacket`
  with `RemoveSignaledPacket` answers STATUS_SUCCESS both for a packet still waiting and for one already queued, which it
  removes (measured), so no report can follow the frame.

<a id="s6-pool-handout"></a>

### A hand-out behind its C prototype where nothing else costs anything (KR-362)

Filed 2026-11-09 by step 2's gate (`s6-pools`, build map item 5). Back-to-back hand-outs with no work leave the job pool behind
`bench/jobs/pool.c`, the C it was written from, by more than the gate's own noise (kama against itself paired, 0.94 to 1.08):
- **The M4:** 0.3 to 0.7 µs a hand-out, 2.6 µs against 2.3 at 2 chunks and 8.5 against 7.8 at 40.
- **Linux arm64, 6 vCPUs:** 0.2 to 0.4 µs, 1.3 against 1.1 at 2 chunks and 3.3 against 2.9 at 16.
- **wasm under node,** both with 8 Workers ready and pools of one size: 4.4 and 5.2 µs against 2.1 and 2.7 at 2 and 4 chunks,
  from a tail (p99 22 to 23 µs against 9 to 12), where the medians are 1.5 to 2 µs apart.

Every phase with work is level on both machines, and so are two callers sharing the pool: the first run of the gate had them 6
to 18% behind on Linux, and the fair rerun −4 to +6%, so that shape varies more between runs than within one.

**What was measured and ruled out,** each interleaved against the arm it questions:
1. **The machine code.** Every atomic folds to one instruction (`swpa`, `stlr`, `ldadd`); no memory order is left for run time.
2. **A `notifyOne` at every count's end,** a fence and a look at the wait table, where `pool.c` wakes only on a `WAITER` bit. Put
   into `pool.c` it cost 1% of the nested shape and nothing elsewhere; the bit put into kama measured inside code-layout noise
   (±3% between two builds of the same program), so it was not kept.
3. **The pool's epoch on `Atomic.wait`'s table** against a direct futex, on Linux: no difference.
4. **The two callers' arrays on `main`'s frame,** one cache line written by both: moved onto each caller's isolate, no difference.
5. **Passing over a full group to the next,** where `pool.c` looks at the head only: put into `pool.c`, a little at 4 and 16
   chunks, nothing at 2.
6. **The callers' spin between phases with no pause instruction,** where `pool.c` pauses: taking `pool.c`'s out changed nothing.
7. **Profiles** (`sample` on the M4, `perf` in the VM): no hot spot of kama's own; the time spreads over the steps `pool.c` takes.

On Windows (the gate's rerun, 2026-11-16) it does not show: kama is level with `pool.c` or ahead, `pool.c` taking 0.96 to 1.40
of kama's time, where kama against itself spreads 0.95 to 1.24.

**Verdict: scheduled, size unknown until a cause is.** The next probe is instructions and cache misses per hand-out from hardware
counters, which the VM cannot give (it has no PMU): Linux x86-64 on the Windows box, or Instruments' counters on the M4. On wasm,
whose tail looks like sleeps, the first probe is experiment 3 there: the epoch and the barrier on `emscripten_futex_wait` directly.

<a id="s6-pool-recursion"></a>

### A recursion started outside the job pool trails Rayon's (KR-363)

Filed 2026-11-09 by step 2's gate, with two causes: the pool counts its caller among its `cpuCount()` threads (decision 4),
and a thread outside the pool takes only its own chunks (decision 6). fib(36) forking down to fib(10), started from `main`,
against each arm's own fib(36) with no fork (`nested` and `nested-serial` in `bench/jobs`):

| | M4, 10 threads | Linux arm64, 6 vCPUs | Windows, 20 threads (2026-11-16) |
|---|---|---|---|
| `pool.c` as kama runs it (`pool-caller`) | 5.36 times | 4.16 times | 6.50 times |
| Rayon, `install` from outside | 5.81 | 4.57 | 7.52 |

Once `main` has run its own chunk of a fork it waits for a worker's half, so the recursion runs on N − 1 threads; Rayon's
`install` moves it onto N workers while the caller sleeps.

**Prototyped 2026-11-10 in `pool.c`**, every option a switch on one binary (`POOL_HELP`, `POOL_STEP`, `POOL_EXEMPT`,
`BENCH_ROOT=caller`), measured interleaved against `pool-caller`, the rule as kama runs it. New shapes: `nested-two`, two
isolates each running fib(34) at once, and `nested-blocked`, fib(34) beside an isolate whose two chunks at a time sleep
2 ms in the OS. TSVs: `docs/benchmarks/jobs-callers-{m4,linux}.tsv` (A, A′, C as filed), `jobs-callers-c-{m4,linux}.tsv`
(C rebuilt, a pool one smaller, Go), `jobs-isolation-{m4,linux}.tsv` (the fix in `pool.c`) and
`jobs-isolation-ab-{m4,linux}.tsv` (in kama, `kama-base` the compiler before it). `pool.c` keeps every switch but two first
builds: C's, whose worker spun before it slept (`jobs-callers-linux.tsv`), and `pool-IsoParks`'s in `jobs-callers-c-m4.tsv`,
whose caller also took another tree's compute.

**It found a defect first, fixed `0.9.904`.** A worker waiting inside a chunk took any work, so a chunk of another
isolate's tree could run under it, and if that chunk waited in the OS on the isolate whose chunk the worker held, both hung:
isolate S runs a chunk that hands out again and writes to C's sockets once its loop returns, C's chunks each read one.
kama hung on that program 5 runs of 5 on `0.9.899`; without the nested hand-out, 0 of 5 (`tests/parfor_wait_own_tree`,
`bench/jobs/probes/wait_own_tree.c` for `pool.c`). SPEC promised that a wait on the OS holds one thread until it returns.
**The fix: a worker waiting inside a chunk takes only work of its own tree**, the hand-outs one isolate or one fiber made
and the chunks those make in turn; an idle worker takes any. Decision 6's worker row is amended; the caller's is not. In
`pool.c`, against the rule as kama ran it (mean a run, median of 7 interleaved rounds, paired):

| | M4 | Linux arm64 |
|---|---|---|
| the hang probe | never hangs, against 5 runs of 5 | not run |
| two recursions at once | 0.941 | 0.998 |
| a recursion beside sleeping chunks | 0.757, p99 1.80 ms against 6.03 | 0.771, p99 2.85 ms against 6.49 |
| one recursion, speedup | 5.26 times against 5.36 | 4.13 against 4.16 |
| a 100 µs phase, 4 to 16 chunks | within 1% | within 1% |

The tail beside sleeping chunks was the long stranger decision 6 kept from the caller, reaching it through the workers.
Letting a waiting worker also take another tree's work that never waits in the OS, which the compiler's walk could mark,
measured no better (`pool-IsoWP`), so the fix needs no compiler change.
**In kama** (the fix against `0.9.899`, 9 interleaved rounds): every phase with work within 1% on both machines, and
fib(36) slower by 2.8% on the M4 and 3.2% on Linux arm64 (3.74 times against 3.88): about 514,000 forks, each paying a tag
stored with its task and read by a thief that waits. A tag beside its cell rather than in an array of its own measured the
same, and a worker's tree written on every task rather than when it changes 1% slower.

**The options as filed, measured:**
- **A, a caller waiting inside its own chunk takes any work: rejected.** The hang it was thought to add was already there
  through the workers, and A adds the caller to it. With two recursions at once it is 41% slower on the M4 and 18% on Linux:
  each caller runs the other's recursion while its own waits.
- **A′, the same but only its own tree's work: not taken.** Beside the fix, one recursion gains 2–4% (5.47 times on the M4
  and 4.25 on Linux, against 5.26 and 4.13), and two at once lose 17% on Linux, most likely because a caller forks through
  the locked list where a worker forks on its deque; a caller that also helps at its top-level wait lost 28% on the M4. A
  caller would also have to know whether it waits inside its own chunk, a write to a `static` per chunk, and on macOS each
  thread's `_Thread_local`s are a small malloc 16 bytes from the next thread's: two such writes a chunk took `pool.c`'s
  recursion from 1.7 ms to 3.4 until padded.
- **B, a worker per CPU plus the caller: not built.** Its cost on every flat hand-out stands as filed.
- **C, a worker steps aside for a caller outside the pool: rejected.** Built as filed (while two callers are in a hand-out)
  and with every caller counted until it leaves, a worker that could not take a core first spun its 50 µs, and two callers
  moved at most 5% either way. Rebuilt so that it sleeps at once, two callers gained 2–5%, Go still 9–14% ahead, and a
  worker asleep at a nested barrier held its core: two recursions ran 34 times slower on the M4, one beside sleeping chunks
  20 times.
- **Two callers behind Go is mostly the VM's.** A pool one smaller beats Go on Linux arm64 by 23% at 6 chunks (43.6 µs
  against 56.5), but it also beats the full pool with ONE caller there, by 10% at 6 chunks and 12% at 16; natively on the
  M4 it is level with one caller (1.00–1.02) and mixed with two (0.95–1.10). Six threads on six virtual CPUs pay the host's
  jitter. Owed: Linux on bare metal, with Go.

**What is left:** the recursion. In `pool.c` it trails Rayon by 7–10% on both machines; kama, after the fix, runs it 5.2–5.3
times on the M4 against Rayon's 5.8, and 3.74 times on Linux arm64 against 4.57, where kama also trails `pool.c`'s same rule
(3.88 against 4.16 before the fix; level on the M4). Windows widens both gaps (2026-11-16, `jobs-nested-windows.tsv`): kama
5.86 times against Rayon's 7.52 and `pool.c`'s same rule's 6.41 (`pool-IsoW`), so 9% behind its prototype and the prototype
15% behind Rayon. Next probes: a caller's hand-outs inside its own chunk on a deque of its
own, as a worker's are, which is what most likely made A′ cost more than it gained, then A′ again; and where kama's
recursion spends the 7% `pool.c` does not on Linux.

**Verdict: A, B and C rejected on the numbers; the defect fixed; the row narrows to the recursion.**

<a id="s6-pool-wake"></a>

### On a hybrid CPU a hand-out of two to four chunks waits on a slow core (KR-396)

Filed 2026-11-16 by the gate's rerun on Windows (`s6-pools`, *Windows, the gate rerun*, item 3). At 2 and 4 chunks the pool trails
Rayon, OpenMP and Go on both phases, and a 73 µs phase in two chunks takes 113 µs, longer than its serial run. In `pool.c` on the 1
ms phase, waking every sleeper takes 0.73 and 0.67 of kama's time at 2 and 4 chunks, and a worker that spins 2 ms 0.74 and 0.59;
the wake kama has had since `0.9.898`, the workers the group can use and no more, is level with kama. On the M4 and Linux arm64 that
wake gained 13 to 23% at 2 and 4 chunks.

**The cause, measured** the same day after a reboot, with `pool.c`'s `BENCH_WHERE=1`, three interleaved runs a case
(`docs/benchmarks/jobs-where-windows-{balanced,highperf}.txt`). The Ryzen AI 9 465 is hybrid: Windows reports cores 0 to 3
(logical processors 0 to 7) at efficiency class 1 and cores 4 to 9 at class 0, and at 4 chunks of the 1 ms phase a chunk runs about
230 µs on the first and 345 to 410 on the second. A static split waits for its slowest chunk, and kama's wake rouses exactly the
workers a group can use, which Windows runs mostly on class 0:

| the 1 ms phase at 4 chunks | kama's wake | every sleeper | the tree |
|---|---|---|---|
| a barrier, Balanced plan | 473 to 482 µs | 308 to 309 | 305 to 309 |
| worker chunks on class 0, of about 2,160 | 1,374 to 1,531 | 269 to 312 | 223 to 236 |
| barriers a class 0 chunk held, of 720 | 694 to 720 | 199 to 227 | 185 to 198 |
| a barrier, High performance plan | 445 to 454 µs | 294 to 297 | 297 to 301 |

When many workers wake, those on the fast cores start sooner (6 to 10 µs into the barrier, against 15 to 31 on the slow ones) and
claim the chunks first. At 2 chunks it is a coin: the worker's chunk ran on class 0 in 58 to 689 of 720 barriers across three runs
under Balanced (480 to 930 µs a barrier), and in 63 to 227 under High performance (483 to 560), which is why that plan steadied 2
chunks and not 4 (`jobs-wake-windows-{fresh,highperf}.tsv`). Neither the plan nor SMT is the cause: a handful of chunks in each
run ran on the caller's own core.

**Next probes:** (1) a worker's scheduling class. Windows places a hybrid CPU's threads by their QoS, so opt the pool's workers
out of power throttling (`SetThreadInformation`, `ThreadPowerThrottling`) or raise their priority, and read where they land. That
is KR-325's thread control, which names this risk for the M4's P and E cores. (2) A wake that prefers the workers whose ideal
processor is a fast core (`SetThreadIdealProcessorEx`, `GetLogicalProcessorInformationEx`'s `EfficiencyClass`). From 10 chunks
kama leads every arm here, where its wake fans out as the tree does.

**To rerun** (msys2 UCRT64, the box quiet): the wake sweep is `SLOTS="kama kama#2 pool-50us pool-tree pool-all pool-one
pool-chain pool-2ms" SHAPES="phase-100us phase-1ms" WORKERS="2 4" python3 bench/jobs/run.py <out>.tsv 7`, then
`summarize.py`. The placement is `clang -O3 -DNDEBUG bench/jobs/pool.c -o pool -lpthread -lsynchronization` run as
`BENCH_WHERE=1 BENCH_SHAPE=frame BENCH_WORKERS=4 BENCH_POOL=20 BENCH_CALLS=720 BENCH_ELEMS=1024 BENCH_ROUNDS=750
POOL_SPIN_NS=50000 POOL_WAKE=room ./pool` (and `all`, `tree`; `BENCH_WORKERS=2`), three passes interleaved; it prints to stderr.

**Verdict: scheduled, design first, beside KR-325.**

<a id="s6-thread-control"></a>

### Thread control and the remaining primitives (KR-325)

Nothing in `lib/` or `include/` names a thread, pins one or sets its priority or QoS class: no `pthread_setname_np`, no affinity call, no
`pthread_set_qos_class_self_np`. Rust names threads through `Builder::name`, Go has `LockOSThread`, C# has `Thread.Name` and `Priority`, and a
debugger, a profiler and `top` all read a name. It matters more with a pool: on P and E cores a chunk on a slower core holds the barrier
(`s6-pools`), and on Apple silicon QoS is what picks the core. **Verdict: scheduled, design first,** after the pool, so the pool's own threads
are named and classed by it.

There is also no `Condvar`, `Semaphore`, `Barrier` or `Once` in std, and no written verdict. SPEC's *Channels* says a channel is the seam, in a
sentence older than `Locked`. A bounded channel is a semaphore, and `scope` is a barrier for its own children. `Once` has no answer short of an
`Atomic` by hand, and `Atomic.wait` (decision 14) makes each of them writable in kama. **Verdict owed, per primitive.**

**The engine that asked (2026-11-05)** needs names for its profiles of frame time per phase, and priority and core class, since a chunk on a slower core holds the
barrier on Quest, phones and Apple silicon. Not looked at: how a native audio backend's real-time thread calls into kama.

<a id="s6-arena-task"></a>

### A store drawn from an `Arena` cannot be handed to a task (KR-326)

Measured `0.9.850` (`bench/jobs/probes/arena_to_spawn.kama.refused`, `arena_parfor.kama`). Two `FixedArray<int32, BumpAllocator>` from one `Arena`, each borrowed by
its own `spawn`, are refused at the bundle gate: `BumpAllocator` is not `Sendable`. The refusal is sound, since a `BumpAllocator` is a value holding a raw pointer to its
arena's offset and bumps it unsynchronized, and a child holding the store could grow it. A `parallel_for` over the same store checks, because a body reaches elements and not
the allocator. So work split over an arena's store is fine, and work handed the store as a whole is not. Budgeting memory per region, sized when the region loads and released
in O(1), is the case that wants it.

| | an arena several tasks may use |
|---|---|
| Rust | `bumpalo::Bump` is `Send` and not `Sync`; `bumpalo-herd` gives each thread a member |
| C++ | `monotonic_buffer_resource` is unsynchronized; `synchronized_pool_resource` is another type |
| Zig | `ThreadSafeAllocator` wraps any allocator |

**Two shapes, by whether a task allocates while it runs.** An atomic bump lets tasks allocate, and an uncontended bump pays an atomic add, so it wants its own type rather than a
slower `BumpAllocator`. A frozen handle, made once a region's stores are sized, may only free (a no-op), which makes it `Sendable` and costs nothing, and a task can never
allocate through it. **Verdict: scheduled, design first,** with the question to the engine that reported it: which shape does its work need? **Ruled
2026-11-28: after `spawn job`'s scope form and before the held `Job<R>`.** Its `ref` parameters meet the same gate, and refuse such a store until then.

**The engine's answer (2026-11-05): both, each for a case it has decided.** A frozen handle for tables sized when a region loads and never grown, each run as its own task;
an atomic bump for per-entity data and lists that spill past their capacity, in chunks that grow inside a worker, and later cells generated off the simulation. The second
is refused under `parallel_for` as well (measured `0.9.852`): a `type resource ItemChunk { DynamicArray<int32, BumpAllocator> overflow; … }`, eight drawn from one `Arena`
and grown by `parallel_for (ref ItemChunk c in chunks, workers: 8) { c.step(); }`, is refused at the element, "`ItemChunk` does not declare `implements Sendable`", and
declaring it is refused at the field. Sound, since eight workers would bump one offset. So data that grows inside a worker splits across workers only on the global heap,
outside the region's budget. Both shapes are allocator types the containers already take (`DynamicArray<T, A>`, `FixedArray<T, A>`); nothing in the pool changes.

**What the arena's checks (`0.9.1107`) mean for the two shapes.** An `Arena` keeps its offset, its count of live blocks and its generation in a record the runtime never
frees (`include/kama_arena.h`), and a handle carries the generation, checked at every allocator call (SPEC *Allocators*). `BumpAllocator` counts with plain adds, which is
one more reason it stays non-`Sendable`. The two shapes count atomically in the same record. A task's allocation adds to the count first and compares the generation
second; the arena's drop moves the generation on first and reads the count second; so one of the two always sees the other. That order is this design's to prove, under
TSan, as `tests/arena_records_threads.kama` proves the record list's lock.

<a id="s6-wasm-serial"></a>

### A wasm program holding a thread form has no single-threaded build (KR-327)

Measured `0.9.850` (`bench/jobs/probes/wasm_form.kama`, `wasm_noform.kama`, `--target wasm --release`): one `parallel_for` makes the build threaded, the JS naming
`SharedArrayBuffer` and `PThread` at 21,544 bytes, against neither at 8,893. The driver reads `spawnsThreads()` for it: a threaded runtime is a hosting model, chosen by what the
program holds. A browser gives `SharedArrayBuffer` only to a cross-origin isolated page, so that page must send COOP and COEP, which not every host can, and `main` moves to a
worker. A library using `parallel_for` inside therefore decides its host's headers, and a program that wants threads only by a switch must gate its forms out at build time.

Rayon's global pool falls back to the current thread where threads are not supported, so the same source runs on wasm without atomics. **On a pool the answer is close to free:** a
setting under which there are no worker threads, `parallel_for` and `spawn job` run on the caller in order, as `setJobThreads(count: 1)` already does at run time, and no threaded
runtime is linked. `spawn` and `parallel_spawn` mean a thread, so they stay refused there. **Ruling owed, with KR-3's step 10:** whether this is a per-build setting and how it is spelled. *Predicted*
to need no change to a form's lowering beyond the pool's own arm.

**The engine that asked (2026-11-05): a per-build setting.** Its web build is single-threaded by default and takes threads from a build-time switch a game turns on by
measurement, from one source. Set by the program being built, never by a dependency, which is the rule `no-heap` and `webgpu` follow: a library using `parallel_for` inside
must not decide its host's headers.

**A library's second build (2026-11-13, measured on `0.9.943` with emsdk 7.0.0, reproduced on `0.9.944`).** An audio engine on the web plays through an
AudioWorklet, by one of two routes.
- **On an isolated page:** one build whose memory is shared.
- **On any other page:** the program's build, plus a second build of the same program for the worklet (`ENVIRONMENT=worklet`, `SINGLE_FILE`,
  `MODULARIZE`, `EXPORT_ES6`, its own entry points).

The program had to write all of it:
- three `select.TARGET`s, one with eight emscripten settings, including an `EXPORTED_FUNCTIONS` list of mangled names;
- a `main` per target, each gated by its own target names;
- the worklet's `expose fn`s;
- four `kama build` runs, each with its `-o`.

`kama run` serves one artifact, and a `SINGLE_FILE` build is served unisolated. Two things stop the library from carrying this for its consumer:
- one `kama build` makes one artifact;
- no derived flag says "this build's memory is shared" (this row's question), so a library can gate neither its `emSettings` (which take no gate) nor its kama code on it.
  Its C can since `0.9.942`, through `__EMSCRIPTEN_WASM_WORKERS__`.

A third, that a library's own flag was not its consumer's, went in `0.9.953`: a dependency's declared flag joins the build's one universe, so
the library's `AUDIO_WORKLET_INSTANCE` is set by the program's `--define`.

**Two needs added to this row:**
- a derived flag for shared memory, as `HOSTED` and `SIMD128` are derived, which this row's per-build setting decides anyway;
- a companion artifact a library declares for its consumer's program (its own settings and entry points), built by the same `kama build` and served beside it by `kama run`.

Every program that plays sound on a page that cannot be isolated would otherwise copy this scaffolding, with its mangled names right by hand.

<a id="s6-parfor-index"></a>

### `parallel_for` over two stores, or with an index (KR-322)

Filed 2026-11-04, from a game engine on kama and seen again writing the pools' brief. `parallel_for` binds an element and never
its index, so a system that reads one store and writes another in step (`pos[i] += vel[i] * dt`) needs both in one element, or a
chunk type holding both columns, which is what the reporter does. C#'s `Parallel.For` and OpenMP hand the body an index; Rayon has
`zip` and `enumerate`. An index alone does not fit kama: `vel[i]` beside a `ref` to `pos[i]` would need the same proof as KR-315.
Two operands split alike (`parallel_for (ref Pos p, const ref Vel v in pos, vel, chunks: n)`) carry the proof with them, and
differing lengths would have to trap. **Verdict: scheduled, design first,** after the pool, since it changes that form's lowering.
Since `0.9.891` a `parallel_for` binds a chunk (decision 16), and two operands extend that binding as naturally as the element's:
`parallel_for (View<Pos> p, ConstView<Vel> v in pos, vel, chunks: n)`, each chunk of one beside the same range of the other.

The engine that reported it no longer needs it for its own tables (2026-11-05), since it now keeps each table's columns in one chunk. The verdict stands on its
own: a data-parallel loop over two arrays in step is common, and C# and OpenMP give it an index.

<a id="s6-job-priorities"></a>

### Job priorities (KR-320)

Filed 2026-11-04, writing the pools' brief, which leaves them out on purpose. A held `Job<R>` that runs for milliseconds occupies
a worker a frame's barrier may be waiting for, and one queue cannot say that the barrier matters more. TBB has `task_arena`
priorities and Unity keeps long work off its job threads by convention. **Verdict: scheduled, design first,** once a pool exists
to measure: how often it happens, and whether a second set of threads for long work answers it more simply than priorities do.

**The engine that asked (2026-11-05): its long jobs arrive with the held `Job<R>`, so design this in KR-3's step 4, not after a later measurement.** Streaming a region,
generating cells and building a navmesh run off the simulation for several frames while every frame's barriers wait for workers, and for a procedural world that is
its first day. It needs a barrier never to wait behind such a job; a second set of threads for long work would answer it.

<a id="s6-fiber-cet"></a>

### Fibers under CET shadow stacks (KR-238)

**Found building KR-3 step 1 (`0.9.737`).** fibers.md decision 2 gave the x86-64 switch a `__CET__` arm "so a hardened
distro's default `-fcf-protection` still links". It links, and that is not enough. `-fcf-protection=full` marks the
object shadow-stack compatible, and a process whose every object is marked may run with shadow stacks once the kernel
(Linux 6.6+) and glibc enable them. The hardware then checks every `ret` against a second stack the switch never
touches. The first `ret` into a new fiber's boot stub would fault. Since `0.9.737` the switch reads the shadow-stack
pointer with `rdsspq`, which is a no-op leaving zero where shadow stacks are off, and refuses with a message where
they are on.

**What supporting them takes.** Boost.Context's x86-64 CET arm is the reference:
- each fiber gets a shadow stack of its own, from the `map_shadow_stack` system call, with a restore token at its top;
- the switch does `saveprevssp` / `rstorssp` beside the `rsp` swap;
- a fiber's shadow stack is unmapped with its stack.

It is unprobed here: this box is arm64 and its container is too, so the work wants an x86-64 Linux host with a
CET-capable CPU and a kernel and glibc that enable it. Size M?. BTI and PAC on arm64 need nothing (fibers.md
decision 2).

<a id="s6-noheap-per-isolate"></a>

### `@noheap` reach per isolate (KR-245)

**Found 2026-10-26, planning KR-3 step 5.** The `@noheap` walk reads one call graph for the whole program. On an
isolate that runs fibers, a socket's first wait registers it with the scheduler, which allocates the record; on an
isolate that runs none, the same call does not. The graph cannot tell the two apart, so in a program that runs fibers
anywhere, `@noheap` code that does socket I/O or calls `sleep` is refused on every isolate, and since step 6
(`0.9.751`) so is a channel wait or a join, which reach the scheduler's timer heap and its loop. A program runs fibers
when its code holds a `spawn fiber`; a program that imports `std::concurrent` only for a channel is not refused. The
park rule already
walks per isolate (its roots are the entries whose reach includes a fiber spawn, `checkParkWindows`), so the shape
exists.

**Accepted as built 2026-10-26** (fibers.md decision 15): the refusal is conservative, never unsound, and moving the
`@noheap` boundary out of the I/O call answers it. The precise answer — judging an allocation by the isolates that
reach it, as the park rule does — is this row, beside KR-79's generalization of the same engine.

<a id="s6-virtual-clock"></a>

### A virtual clock for the fiber scheduler (KR-265)

Filed 2026-10-30. The scheduler's timers, `sleep`, timed receives and socket deadlines all read `kama_now_mono_ns()`
directly (`kama_sched.h` ~369, ~879, ~909, ~1030; `kama_os.h` ~4335), so a test of a timeout waits in real time.
Go's `testing/synctest` runs a bubble whose clock jumps to the next timer once every goroutine in it is durably blocked;
tokio's `time::pause()` freezes the clock, which `advance` moves and the runtime moves itself when idle. **Design
first:** a scope with its own clock that jumps when every fiber in it is parked on something the scope owns (a channel,
a timer, an in-memory stream, never a real socket), and how `monotonicNow()` reads it inside.

**What it inherits.** A `MemoryStreamPair` parks and takes deadlines since `0.9.844`, so a timeout over one is already a real
wait on the scheduler's clock. Go's `testing/synctest` (1.25) uses `net.Pipe` as its fake connection, since a goroutine blocked
on a real socket never counts as idle; its page does not say whether a pipe's deadlines follow the fake clock, so read
`net/pipe.go` and try it before leaning on Go here.

**What a wait costs, measured 2026-11-04 by `bench/pipe/`** (`0.9.844`; nanoseconds, the minimum over 9 interleaved rounds, an
M4 Mac and a Linux VM on it, kama on fibers, tokio 1.54 on one thread, Go 1.27 at `GOMAXPROCS=1`). `tokio` has the I/O driver
that `#[tokio::main]` and `#[tokio::test]` turn on, every side a spawned task, and "no driver" is the runtime built with neither
sockets nor timers:

| | kama | tokio | tokio, no driver | Go | | kama | tokio | tokio, no driver |
|---|---|---|---|---|---|---|---|---|
| | **Linux** | | | | | **macOS** | | |
| ping-pong round trip, 64 B | **63** | 92 | 70 | 759 | | **69** | 462 | 76 |
| ping-pong round trip, 4 KiB | **200** | 243 | 195 | 833 | | **226** | 610 | 223 |
| 8 KiB chunk through an 8 KiB ring | **212** | 270 | 214 | 586 | | **216** | 622 | 214 |
| 64 KiB chunk through an 8 KiB ring | **1,836** | 2,444 | 1,690 | 1,986 | | **1,766** | 4,843 | 1,725 |
| write and read each way, nothing parks | **18** | 48 | 34 | no buffer | | **22** | 394 | 39 |

kama leads every row against Go and against tokio with its driver. Against a runtime that cannot do I/O it is even, except on
Linux 3% behind at a 4 KiB ping-pong and 8% at 64 KiB chunks. One side in `block_on`, the body of a `#[tokio::test]`, costs tokio
318 ns a round trip on Linux and 11.7 µs on macOS, about what a `kevent` call costs there (read from the size, tokio not profiled).

The first measurement read the other way: 507 ns a round trip against tokio's 456 on macOS, 60% of it one `kevent` call every 61
runs (about 10 µs each, from that share of the profile). Two scheduler changes in `0.9.843` closed it, fibers.md decision 12 *As built*. The ring's own cost is
what the feature adds where no scheduler runs: 19.9 ns a pass against 16.8 before it, the deadline and waiter tests.

<a id="s6-boot-deadline"></a>

### A deadline that fires across a suspend (KR-391)

Filed 2026-11-14, out of KR-373's decision 7. `BootInstant` counts a suspend and nothing waits on it: every wait kama has
counts awake time (futex and `WaitOnAddress`, the channel's condvar, the epoll, kqueue and IOCP timeouts), so a program
sleeps on the awake clock and checks `bootNow()` when it wakes. A lease that must be renewed the moment it lapses, even
when the lapse fell inside a night asleep, wants a wait that fires on the boot clock as soon as the machine is up.

| | a wait on the clock that counts a suspend |
|---|---|
| Swift 5.7 (SE-0329) | `Task.sleep(until:clock:)` on `ContinuousClock`, the default |
| Zig master (`std.Io.Clock`) | a deadline on `.boot` |
| Go | `ExternalSleep` and `ExternalNewTimer` (#36141, accepted 2021-06-02, unbuilt) |
| Android | `AlarmManager`'s `ELAPSED_REALTIME` |
| Rust | none: futex and pthread condvars wait only on the realtime and monotonic clocks, which closed #87907 and #88714 |

**What it needs:** a timer source per OS in each isolate's `Poller`. Linux has timerfd on `CLOCK_BOOTTIME` (since 3.15),
Apple a continuous-time dispatch timer, and Windows an answer not yet measured: Microsoft asked Go to stop its timers
advancing in a sleep (golang#35482), since Windows 8 stopped advancing relative timeouts on wake. A `sleep(until:)` and a
`recvTimeout` on a `BootInstant` would then arm that source rather than the awake one. **The verdict: scheduled, design
first,** once `BootInstant` has shipped and been read across a real suspend on each host.

<a id="s6-deadlock-report"></a>

### Every fiber parked for good hangs in silence (KR-312)

Filed 2026-11-04, measured on `0.9.842`: `main` joining a fiber that receives on a channel nobody sends to prints nothing
and never returns. Go's runtime ends such a program with "all goroutines are asleep - deadlock!", and tokio hangs as kama does
(both from their documentation, not run here). An in-memory pipe makes the case common: `MemoryStreamPair` exists for hermetic tests, and
a protocol test with a bug would then hang its suite rather than fail it.

**The verdict: scheduled, design first.** A scheduler knows its own fibers, so the question is what else could end a wait: a
sender on another isolate, a socket, a timer, a child process. A report is true only when none of those exists on any isolate,
which is a whole-program question on a runtime that is per-isolate by design. KR-265's "every fiber is parked on something the
scope owns" asks nearly the same thing of one scope, so the two want designing together.

<a id="s6-disjoint-parts"></a>

### Parallel tasks over parts chosen at run time (KR-315)

Reported 2026-11-04 by a game engine on kama; reproduced on `0.9.844`. With `DynamicArray<DynamicArray<Pos>> cols`, `scope { spawn
step(col: ref cols[0]); spawn step(col: ref cols[1]); }` is refused at both spawns: an element "names no place a static disjointness
rule can pin", by design (SPEC). `parallel_for` covers an even split of one buffer, not a chosen part per task, which is what a scheduler
wants when load or region picks the columns, zones or chunks. Rust's `slice::get_disjoint_mut` proves the indices distinct when it runs
(from its documentation, not run here).

**The verdict: scheduled, design first, in KR-3's pool brief.** Safe, with the check at run time: the shape of the split, what a `spawn`
may borrow from it, and whether its parts can be places the prefix rule already understands.

<a id="s7"></a>

<a id="s6-fiber-cancel"></a>

### Cancelling a fiber (KR-296)

Filed 2026-11-02. KR-3's decision 11 ([docs/design/fibers.md](design/fibers.md)) says cancelling a scope marks its fibers, and
each one's current and every later park returns `Err(IoError{Cancelled})` until it ends. It is unbuilt: `Cancelled` appears
nowhere in `lib/std`, `include` or `src` on `0.9.811`, and the design's implementation map gives it no step.

A server with a fiber per connection has to end parks it did not write: evicting a connection at the cap, graceful shutdown,
a request the application never answers, a client gone while its request is held. Reported workarounds, not re-run here:
`shutdown` on a duplicate descriptor wakes a parked read, which costs a descriptor per connection and withholds the FIN
until the duplicate closes; a connect to its own port wakes a parked `accept`; slicing deadlines costs a wake per slice per
connection. Nothing wakes a fiber parked on a `sleep` or a channel with no timeout, so a handler that never answers holds its
fiber and its scope's closing brace.

Go closes a `net.Conn` from any goroutine (`net.ErrClosed`) and cancels a request's `context.Context`; tokio cancels at the
next `.await` when a future is dropped; .NET passes a `CancellationToken` to every wait. Wanted, as designed, in two forms:
one fiber, by a `cancel()` on a handle, which a bare spawn does not give back today; and a whole scope. Which handle a bare
spawn gives back wants a ruling first.

Not every park answers a `Result`. `recv` answers `Optional<T>`, `sleep` returns nothing, and `Atomic.wait` returns the
value it saw (KR-3 step 2, W1), so none of them has an `Err` to carry `Cancelled`. They want one ruling together. The
timed `Atomic.waitUntil` answers `Result<T, WaitError>`, and `WaitError` is `@nonExhaustive`, so `Cancelled` is additive
there.

<a id="s6-fiber-yield"></a>

### `std::concurrent::yield()` (KR-297)

Filed 2026-11-02. KR-3's decision 12 says "`std::concurrent::yield()` for a long loop". It is unbuilt on `0.9.811`: nothing in
`lib/std/concurrent` declares it, and `sleep` of a zero span returns without parking, as its comment says. A fiber gives way
only at a park, and a socket call parks only when it would otherwise block, so a client with pipelined requests already
buffered, or a large body to a fast client, runs while every other fiber of its isolate waits. The workaround is a budget and
a one-nanosecond `sleep`, a trip through the timer heap where a `yield` would be one run-queue push. Off a fiber it should be
a no-op. Go preempts; tokio budgets 128 operations per task inside its resources, so no loop has to think about it, and that
is the larger question to rule: a `yield` alone, or a budget in std's socket calls as well.

## 7. 2.0 — dual-mode: compiled + scripting/REPL (flagship)

**Sequenced AFTER the LSP** (§1 post-1.0 order; user, 2026-07-26). **Strictly additive — it never touches the
native/release C tier, which stays at C parity.** Direct-WASM is "another hot-reload/scripting option" (near-native,
toolchain-free) — *not* as fast as native kama today, so the C→emcc release path stays the max-perf web route.

**One language, two modes** — the *same static kama* (identical syntax, semantics, ownership rules; dynamic only
in *execution*, never in typing) usable both compiled and as a scripting language with a full REPL. The target is
a REPL that **replaces the Python/Ruby/Lua REPL** for fast iteration and compile-→-run-on-demand, at or near
native speed. Guiding constraint: **the `kama` binary is the only tool you need** — external C toolchains stay
*optional* (the portable-C release path), never required to write, run, or iterate.

**Two tiers, chosen by what dominates:**

| Tier | Path | Optimized for |
|---|---|---|
| **Release / AOT** | `kama → C → clang`/`emcc` | maximum runtime speed, the portability moat |
| **Iteration / scripting / REPL** | direct-wasm (+ `wasm-opt`), then a bytecode VM | compile speed, zero external toolchain, interactivity |

The release tier ships today and is untouched; the new work is the *iteration* tier, and it is **additive** —
never a replacement for C.

```
   Frontend  (parser → type checker → ownership/move analysis)   ── safety proven ONCE
                          │
                   semantic lowering   (monomorphize, insert drops,
                          │             desugar vtables / match / operators)
          ┌───────────────┼────────────────────┐
          ▼               ▼                      ▼
    C (clang/emcc)   direct WASM            Bytecode VM
    RELEASE — max    + wasm-opt             REPL, self-contained
    speed, moat      ITERATION / web        (IR extracted here, if ever)
```

Every backend shares the same front end, so the safety analysis is proven **once**, before lowering.

**Toolchain packaging rides along.** The version store is already modality-aware (`versions/<kind>-<v>/`,
`kind=compiler`), so once a scripting runtime exists it becomes the second `kind` — `kama toolchain` gains
runtime versions alongside compiler versions, resolved by the same project pin. Nothing to build until the
runtime does; it is only listed here so the store's spare axis isn't forgotten.

**Sequencing — polymorphic emitter first, a shared IR only when the VM forces it.** The emitter
(`kama.cemit.*`) *bakes in* the semantic lowering (monomorphization, RAII drop insertion, vtable layout,
match/operator desugaring). A "shared IR" is just that lowering **factored out** into a data structure the
backends consume — so *polymorphic emitter* and *shared IR* are the same idea at two points on a spectrum. The
pragmatic path:

1. **Refactor the emitter to an abstract interface**, C as the first implementation, the shared lowering in the
   base. Low risk.
2. **Add a direct-wasm backend** as a sibling — same lowering, different rendering. Drops the `emcc` dependency
   for self-contained web/scripting builds and proves the seam. (C→emcc still produces the maximal-compatibility
   release wasm.)
3. **Extract an explicit IR only when the VM needs it** — a bytecode VM is a genuinely different execution model,
   so re-deriving the lowering a *third* time is where a shared lowered form actually pays off. The VM becomes a
   low-drift renderer of the *same* lowered form the C backend uses.

**Design constraints (hold across the whole spectrum):**
- **Keep the lowered form high-level and structured** (retain `if`/`while`/`for` and named locals), *not*
  SSA/basic-blocks — so the C backend still emits the readable, `#line`-mapped C that is a headline feature.
- **Move the runtime into kama.** Collections/smart-pointers/`string` live as hand-tuned C in `kama_runtime.h`;
  a wasm or VM backend can't `#include` it. Finishing the port makes multi-backend and the
  kama-stdlib/self-hosting goal the **same** project — do it once, all backends inherit it.

**Direct-wasm optimization — lean on Binaryen, don't write an optimizer.** A naive direct `kama → wasm` backend
emits ~`-O0`/`-O1`-quality code. The fix is **`wasm-opt`** (Binaryen), a standalone optimizer that runs on *any*
wasm regardless of producer (the AssemblyScript model). `kama → wasm → wasm-opt -O3` recovers most of the gap. It
is **not** equal to `C→emcc -O3` (LLVM's mid-level IR optimizer + SIMD autovectorization stay ahead — heavy
numeric loops still favor the release tier), but buys **compile speed + zero dependency + a REPL** at
near-native runtime.

**Speed ladder** (fastest last): tree-walk < bytecode VM < direct-wasm/`wasm-opt` < AOT C→clang.

- **Licensing.** **Binaryen (`wasm-opt`) is Apache-2.0** — clean against the MIT goal (GOALS #8). A bundled
  **TinyCC**-JIT (near-instant native `kama run`) is a possible *optional* alternative but is **LGPL** — confirm
  linking terms before shipping it; the VM / direct-wasm paths sidestep it entirely.

<a id="s8"></a>

## 8. Engine track (product north star)

A portable lightweight **WebGPU** game engine — a product built *on* kama, **not** part of the language. Tiers:
**math types** (shipped) → buffers/bindings → first triangle (shipped, browser + native, `examples/webgpu`) →
scene/material. Depends on the 1.x systems (file I/O for assets, serialization for scenes). The scene, its meshes,
materials, lights and cameras are `@kama/graphics`, a first-party package since 2026-11-04 (below), and the engine
product is what is left above it: frame pacing, its systems and the XR swapchain. See
[ENGINE_READINESS.md](ENGINE_READINESS.md).

**GPU and window are first-party PACKAGES, not std — decided 2026-10-16.** The maintainer's condition: "if it is in
std it must be general purpose and exhaustive". No systems language ships either in its standard library (Rust has
the wgpu and winit crates; Odin keeps them in `vendor:`, outside `core:`; Zig, Go, C, C++ and Swift have none; Java's
AWT and Python's tkinter are the exceptions). Both stand on third-party SDKs (wgpu-native, GLFW), and webgpu.h still
breaks between releases, so std's 1.0 promise would follow someone else's release cycle. This is the HTTP precedent
(§1, 2026-10-14): std carries the platform's transports and building blocks, and a first-party package carries the
library on top. So `@kama/gpu` (KR-25) and `@kama/window` (KR-26) are packages, built in their own repositories; the
decisions below were ruled while they were std rows and travel with them. **No consumer uses the std seam today:** the
downstream engines bind `<webgpu/webgpu.h>` and their own GLFW platform layer, because the seam's window is a file
static that input cannot be attached to — so nothing waits on the packages, and those layers are their reference
consumers when they are built.

**A downstream engine builds both — 2026-11-02** (KR-25 and KR-26 are its claim). Its sessions build each in its own
repository, to the designs below and from the platform layers it replaces, and it is their first consumer. The
packages stay first-party and these designs stay kama's: a change the build needs comes back as an amendment of its
section here, and a compiler or std gap the build meets is filed as a row. What stays in the engine is what the
designs already leave out of them: frame pacing and the XR swapchain (the renderer went to `@kama/graphics`, below).
Its amendments to both are in flight: they are written into `s8-gpu-wrapper` and `s8-input` once they settle and are
ruled, and kama's red-flag read of them went to the engine 2026-11-08.

**A graphics library is a first-party package too: `@kama/graphics` — ruled 2026-11-04** (KR-309). Scenes, meshes,
materials, lights, cameras and loaders, on `@kama/gpu`, naming no engine concept. It stands alone by the rule below:
a model viewer, an editor and a non-game product each use one, and none needs a frame loop, a simulation or real time,
as a tool needs GPU and window as much as a game does. Unlike KR-25 and KR-26, **its design lives in its own
repository** (`cosmic-canopy/kama-graphics`, seeded 2026-11-03), not here, and the downstream engine that seeded it
builds it and is its first consumer. A compiler or std gap the build meets is still filed here as a row.

**XR is the engine's: neither std nor a first-party package — ruled 2026-11-02** (filed the day before as `@kama/xr`). The
maintainer's rule: a capability is the language's or std's if it belongs there, a first-party package if it stands
alone, and otherwise the engine's. GPU and window stand alone: the downstream games each wrote their own WebGPU binding
and GLFW layer, and a tool or an editor needs both as much as a game does. XR does not, yet. Its one consumer is an
engine, and its hard half is engine design: the swapchain handed to the renderer (Vulkan or GLES on Quest; whether
wgpu-native exposes either is unprobed) and, on the web, the frame loop `XRSession.requestAnimationFrame` owns. One
interface over OpenXR and WebXR is an engine abstraction (Godot's `XRServer`). A bare OpenXR binding can stand alone, as
Rust's `openxr` crate does, so the engine may publish one later. What kama owes XR is Quest's Android route: the
target shipped in `0.9.830`, and the app in `0.9.886` (docs/targets.md, *Android apps*); a gap the engine meets past
that is filed here as a row. The
2026-11-01 survey, for that engine: Quest's loader is Khronos's `openxr_loader_for_android` AAR (Meta supports
1.0.34 and later), initialized with the activity's `JavaVM`
and `jobject`; on Windows it is `openxr_loader.dll` with Quest Link as the runtime, so a desktop build is tested in the
headset before the Android app exists; WebXR is reached through `jsLibraries` with an `expose fn` as the per-frame
callback, only on the page thread (a threaded wasm build's `main` runs on a worker), and renders through WebGL2, since
WebGPU in WebXR is behind a flag in the Quest browser.

**What stays in the toolchain: `--webgpu` / `"webgpu": true`** (docs/targets.md). It is the platform half — it finds
the wgpu-native SDK (`tools/fetch-webgpu.sh` or `$KAMA_WGPU_DIR`, with an actionable error when it is missing), adds
its include, library and rpath, and on wasm passes emscripten's own `--use-port=emdawnwebgpu`. Without it every
project would hardcode SDK paths and emcc switches. A dependency cannot turn it on for its consumer, by design, so
`@kama/gpu` should refuse to build — naming the key — when the consumer has not set it, rather than fail on
"webgpu.h not found". The seam itself left std in `0.9.652`: it is `examples/webgpu`'s own platform layer now
(`csrc/gpu.*`, its `csources`, gated by fact), and the driver knows nothing about it.

- **The safe GPU binding (`@kama/gpu`, KR-25) — no longer "optional polish".** It was filed as `std::gpu`, over a
  C seam with *no kama at all*. The wrapper is the missing kama file, shaped like `std::net`'s `type resource TcpStream
  { isize fd; }`: `Device`, `Surface`, `Buffer`, `Texture`, `TextureView`, `RenderPipeline`, `BindGroup`,
  `CommandEncoder`, each an `UnsafePtr` handle whose destructor calls the matching `wgpu*Release`. Plus a
  `Result<SurfaceTexture, SurfaceError>` acquire whose error enum **names `Occluded`**, and the two seam
  holes below (drawable size; the discarded event queue).
  - **Why it was promoted.** A WebGPU frame loop with unbounded allocation — one that
    reached 15.6 GB and took a machine down twice. ⚠️ **Be precise about which half would have caught it:**
    RAII would *not* have. That allocation is inside wgpu-native, triggered by ignoring an untyped status
    int; what prevents it is the **typed acquire result**. RAII prevents the *other* leak in the same file
    — `examples/webgpu/triangle.kama` hand-writes **five** `wgpu*Release` calls per frame, all on the happy
    path, so any early `return` added later leaks them. Two different bugs, two different halves.
  - **Scope.** It starts at exactly the handles the triangle touches; as a package it grows toward the whole of
    webgpu.h. Buffers/bindings/pipelines *as a renderer* stay out, since that is `@kama/graphics` on top of it; the
    same things *as released handles* are in.

- **Dev-loop hot-reload — a *library* on two small compiler primitives that already ship.**
  - **Compiler primitives (ship — see SPEC *Exposing to a host*):** `kama build --shared` (`.so`/`.dylib`/`.dll`)
    and the `expose` keyword's C-ABI linkage are the *same* kama→host boundary the wasm exports and the scripting
    host (§7) use — so hot-reload needs **no new language surface**. One boundary, three consumers.
  - **Library:** the `dlopen`/`dlsym`/`dlclose` + file-watch + function-pointer rebind loop — pure FFI over
    `unsafe`/`UnsafePtr`, zero compiler changes. This is the bulk of the feature. (A Windows copy-before-load, so the
    on-disk `.dll` can be rebuilt while loaded, is a library concern.)
  - **Engine:** the *data-in-host, code-in-module* architecture (world state lives in the platform-layer arena,
    passed *into* the reloaded module) so a reload doesn't wipe the world. Prior art: Handmade Hero, Our
    Machinery, Unreal Live++, Godot GDExtension, Bevy `hot_lib_reloader`.
  - **Scope — desktop dev only.** dlopen is absent/forbidden on ship targets (no wasm dlopen; banned on iOS;
    Android/Quest only via a pushed `.so`). Cross-platform *shipping* scripting is the §7 VM, not this. This buys
    fast native iteration on Linux/Mac/Windows — enough to justify the two tiny primitives.

<a id="s8-gpu-wrapper"></a>

### `@kama/gpu` — the safe WebGPU binding, a first-party package (KR-25) — surveyed on `0.9.630`

A PACKAGE since 2026-10-16 (§8's opening). The survey below was written for a std module; its design and decisions
carry over unchanged, and its "manifest entry" / `check-gpu.sh` steps become the package's own manifest and CI.

The current state:

- The seam is `examples/webgpu/csrc/gpu.h` (the web half, static inline) and `gpu.c` (native, GLFW; macOS compiles
  it as Objective-C through `gpu_macos.m`) — the example's own `csources` since `0.9.652`, with no kama code.
- It is four functions: `gpu_surface` (it creates the window and the surface together; the native window is a file
  static `g_window` that is never destroyed), `gpu_present`, `gpu_pump` and `gpu_sleep_ms`.
- A native `kama build examples/webgpu/kama.json` (wgpu-native v29.0.1.1, GLFW 3.4) succeeds, printing the two
  documented fnptr warnings. The smoke binary prints "WGPUInstance created". `tools/check-webgpu.sh` checks both for
  native and wasm on every run without the SDK, and builds them where it is installed.
- The triangle leaks more than its five per-frame releases cover: the shader module, the `GetBindGroupLayout` ref, the
  adapter, the instance and the calloc'd `App`. It also hardcodes 512×512 BGRA8.
- webgpu.h is not one header: the web's (emdawnwebgpu) and wgpu-native's differ in what each declares. A project that
  generates its bindings from both found 199 functions shared, none declared differently, and gates what only one has
  (reported 2026-10-30); the binding generates from both and gates the same way.
- webgpu.h ref-counts all 23 handle types (`Release`/`AddRef`). Releasing the last Device ref destroys it, so its
  children turn INVALID (validation errors) rather than dangling.
- The web leg is unprobed: there is no emcc on the host.

Sites:

- The package's own `csrc/` takes over `examples/webgpu/csrc/gpu.*` (surface, pump, the web bodies), and its own
  `kama.json` the gated GLFW/framework links the example's carries.
- Its kama module, `gpu.kama`.

The design:

- **One `type resource` per handle:** Instance, Adapter, Device, Queue, Surface, ShaderModule, RenderPipeline,
  BindGroupLayout, BindGroup, Buffer, Texture, TextureView, CommandEncoder, RenderPass, CommandBuffer and
  SurfaceTexture.
  - Each holds a private `UnsafePtr` whose `~T` calls `wgpu*Release` (the `Poller` shape).
  - Each has `public unsafe ctor adopt(UnsafePtr raw)` and `unsafe fn raw()`, so an engine can bind more of the API
    with its own externs.
- **The once-in-order steps are moves:** `encoder.finish()` consumes the encoder, `queue.submit(give cmd)` the command
  buffer, `pass.end()` the pass, and `frame.present()` the frame. Release always follows present, and a frame dropped
  without presenting is skipped.
- **A typed acquire:** `surface.acquire() -> Result<SurfaceTexture, SurfaceError>`, with `SurfaceError { Occluded,
  Outdated, Lost, Timeout, OutOfMemory, Error }`. Suboptimal is a success flag on the frame. The seam maps wgpu.h's
  `0x00030001` to `Occluded`; the web never produces it, so the triangle's `@compileFor` goes away.
- **The async device, without closures or ASYNCIFY:**
  - The C seam chains the adapter and device callbacks into a heap slot, published with a release-store (a callback
    may fire on a wgpu thread).
  - kama polls: `instance.requestDevice(surface:) -> DeviceRequest`, and `poll() -> DeviceStatus { Pending,
    Ready(Device device, Queue queue), Failed(GpuError error) }`.
  - The user-side fnptr warnings go away.

The commits:

1. Seam rework; `gpu.kama` with Instance, Adapter, Device, Queue, Surface, DeviceRequest and the typed acquire; the
   package manifest.
2. The remaining handles, with safe creation for exactly what the triangle uses.
3. The triangle on `@kama/gpu` with zero `wgpu*Release` calls; its README and ENGINE_READINESS.
4. The package's CI: `kama check` its tests, native and wasm, always (no SDK needed); build, link and run them where
   the SDK (or emcc) exists. Plus an xfail for a frame used after `present()`.

Traps:

- On the web `run` never returns, so main's resources are never dropped. That is required, not a leak.
- emdawnwebgpu aborts on an explicit present, so `present()` stays a seam call.
- Take enum numbers from the header; never write them by hand.
- `--webgpu` stays an explicit flag.
- `Surface.configure` needs the framebuffer size, which KR-26 supplies.

Size **L** (4 commits).

**Decided 2026-10-16** (the maintainer took all four):

1. A handle's copy: **`Copyable(bare: give)` with copy = `AddRef`.** It is webgpu.h's own model, and it
   avoids a double count through `Shared<Buffer>`. The alternative is move-only.
2. Parent lifetime: **independent handles.** Dropping the Device destroys it, which is WebGPU's semantics
   and stays memory-safe. The alternatives: every child AddRefs its device, or `Shared<Device>`.
3. Descriptor breadth: **safe creation for the triangle's set first, plus `adopt`/`raw`.** As a package it grows
   toward the whole of webgpu.h release by release, without std's stability promise.
4. `Occluded`: **`acquire` sleeps 32 ms natively before returning `Err(Occluded)`,** the way a browser
   throttles a hidden page. There is one correct response, and that failure once took a machine down. The alternative
   is to leave it to the caller.

<a id="s8-input"></a>

### `@kama/window` — a window and its events, a first-party package (KR-26) — surveyed on `0.9.630`

A PACKAGE since 2026-10-16 (§8's opening); the survey was written for a std module, and its design carries over.
Its commit 0, a compiler defect (a bound plain enum refused as a `match` subject), shipped in this repo as `0.9.634`.

The current state:

- The example's native `gpu_pump` calls `glfwPollEvents` with no callbacks registered, so only the close flag survives.
- The web pump is `return 1`, with no html5 listeners.
- No key, mouse, size or focus information exists anywhere.
- A pull-API prototype worked: a C ring queue, `type enum InputEvent`, `pollEvent() -> Optional<…>`, and
  `try cast<Key>(n)` falling back to `Unknown`. It needed a bound key to be matchable, which `0.9.634` made true.
- A downstream engine writes its own GLFW/html5 platform layer today, because the seam's window is unreachable and its
  events are discarded. This module must make that layer unnecessary: several windows, size and scale, and a native
  handle.

Sites:

- The example's `csrc/gpu.c`: `gpu_pump` and `g_window`; `csrc/gpu.h`: the web pump.
- The package's own `window.h`/`.c` in `csources`, and its manifest's gated GLFW links (the flag gates of `0.9.651`
  are what let a package say macOS's frameworks without the compiler's help).

The design:

- **A `Window` resource.**
  - Native: a GLFW window with its own ring queue, reached through the window user pointer, so several windows work.
  - Web: it binds `#canvas` and registers html5.h callbacks, so no JS library is needed.
  - NOT `Sendable`, which enforces GLFW's main-thread rule for free.
  - Methods: `open(title:, width:, height:) -> Result<Window, WindowError>`, `pump()`, `pollEvent() ->
    Optional<Event>`, `size()` (logical), `framebufferSize()` (pixels), `scale()`, `setCursor(mode:)`, and
    `unsafe nativeHandle()`.
- **`Event`:** `KeyDown(key, mods, repeat)`, `KeyUp`, `Text(char c)`, `MouseMove(x, y, dx, dy)`, `MouseButton(button,
  down, mods)`, `Scroll(dx, dy)`, `Resize(w, h)`, `ScaleChanged`, `Focus(bool)`, `PointerLock(bool)` and
  `CloseRequested`. One queue keeps a resize and a click in order.
- **`Key`:** one physical-key enum, with USB HID usage ids as the discriminants. That is what DOM `KeyboardEvent.code`
  names, and what GLFW's US-named, layout-independent tokens mean. Two C tables translate into it; anything unmapped
  becomes `Unknown`.
- **Coordinates** are logical, and `scale()` converts them.
- **The queue** is a fixed ring (no heap) that coalesces moves, scrolls and resizes.
- **Gamepad** comes later. GLFW's gamepad API and `getGamepads()` both expose the W3C standard layout.
- **With KR-25:** one `Window`. `Surface.create(instance:, window: const ref Window)`, with the seam keeping a C ref on
  the window.

The commits:

0. (Shipped `0.9.634`: a bound plain enum is a `match` subject.)
1. The native seam: Window, Event, Key, headless, `needsWindow`, and the manifest entry.
2. The web html5 glue, resize/DPR, and pointer lock.
3. Gamepad.
4. The triangle quits on Escape and reconfigures on resize; docs.

CI with no display:

- `Window.headless(width:, height:)` plus `Window.post(event:)` (after SDL_PushEvent), so fixtures can test the queue,
  ordering and coalescing on the native, san and wasm-under-node legs.
- The key tables are tested by externing the C translators directly, as `tests/support/procutil.kama` does with
  kama_os.h.
- A build-and-link-only guard for the GLFW glue. CI installs no GLFW today, and GLFW 3.4's null platform is likely
  missing from Ubuntu 24.04's apt GLFW (3.3) — unverified.

Traps:

- On macOS GLFW must run on the main thread.
- `glfwTerminate` destroys every window, so init and terminate are ref-counted.
- On the web, pointer lock is granted only inside a user gesture, so it arrives later as a `PointerLock` event.
- `CloseRequested` never arrives on the web.
- Under node the headless window must register no html5 callbacks.
- Writing the translators: `match` on an integer is refused (use if-chains or `try cast`), `out` is a keyword, a
  statement `match` needs its `;`, and `case None: { break; }` needs its braces.

Size **L** (commit 0 is S, then 4).

**Decided 2026-10-16** (the maintainer took all five; the module became a package afterwards):

1. The name is **`window`** (`@kama/window`), holding `Window`, `Event` and `Key`: the window is where events come
   from and what a surface targets, and a program without WebGPU still gets input.
2. **A public `Window.headless` plus `post`,** which also serves replay and dedicated servers (SDL's public
   `SDL_PushEvent`).
3. **The physical key (USB HID ids), plus a separate `Text` event** — the DOM's `code` versus its `input` event.
4. **An explicit `pump()`.** An implicit pump inside `pollEvent` can livelock under a high-rate mouse.
5. **The coalescing ring plus `Event::Dropped(n)`,** never a silent drop.

<a id="s9"></a>

## 9. Performance

- **Float formatting is exact but not fast** (KR-23). Since `0.9.517` a float renders as its shortest round-trip
  decimal (SPEC *Formatting*), found by a search over the digit count with libc's `snprintf`/`sscanf` — checked
  against Python's `repr` (float64) and an exact rational reference (float32). It costs ~1.2 µs for a value that
  needs all 17 digits against ~0.33 µs for the old `%.17g`, and ~0.29 µs against ~0.19 µs for a short decimal
  (measured on the M-series dev box, 400k values each). A Ryu-class algorithm is faster than either and stays
  exact; it is the answer if a serialization benchmark (the KR-23 track) shows float output mattering.

Where kama currently stands is measured in [benchmarks/RESULTS.md](benchmarks/RESULTS.md) — read it there
rather than here, so there is one number to keep current. Forward work:

- **One `import` taxes every TU — SHIPPED `0.9.408`, and its win is UNCONFIRMED.** Split out of KR-68 on 2026-09-18, because that row was two
  problems wearing one sentence and only the expensive one had a plan. `emitIncludes`
  (`src/kama.cemit.cpp:34658`) walks every unit and UNIONS their `extern "<h>"` lines into a single
  `<name>.gen.h` that every generated `.c` includes. So the cost is not "the OS seam is heavy" but "one file's
  import is charged to every TU in the program".
  **Measured 2026-09-18, macOS** — a 7-file program with exactly ONE file calling `std::fs::exists` produces
  **17 TUs** (the stdlib contributes 11), and **all 17 include the seam**, `mm__m1.c` (`return x * 1`)
  included. Preprocessing that trivial TU: **22.51 ms with `kama_os.h` in the generated header, 18.30 ms
  without — 4.21 ms of pure waste, x16 innocent TUs = 67 ms per build**, on the platform where the seam is
  CHEAPEST (4,269 macros; Windows sees 21,748). It scales with module count, which is the direction real
  programs grow.
  **Why it was the better half to do first.** It touches no header, so it costs no inlining (the performance
  invariant is untouched), needs no change to the `--no-heap` header scan, and cannot fail open. It is pure
  emitter work against information the emitter already has per unit. And it may retire the depth half below: once the
  innocent TUs stop including the seam, the remaining depth win applies to the one TU that genuinely uses it,
  which may not clear the bar of trading away syscall-wrapper inlining. GOALS #2 (a TU that preprocesses less
  parallelizes better) and #4 / ponytail (a header carrying what a TU NEEDS is simpler than one carrying
  everything the program needs, and far less code than restructuring twelve headers).
  ⚠️ **The union is not arbitrary, and this is the row's real work.** A shared header guarantees every TU can
  see every extern TYPE, so a naive per-unit split breaks a `type extern value` whose layout crosses units.
  The set has to be DERIVED from the C each unit actually emits — the same "derive, don't declare" move the
  no-heap verdict made at `0.9.401` — rather than read off the `extern "<h>"` lines written in that file.
  ✅ **As built (`0.9.408`), and what it actually bought.** The union is gone: a header reaches the shared
  `<name>.gen.h` only when an extern TYPE, an extern ENUM or an `extern const` can put it in a shared
  declaration; everything else is derived per TU from the text that TU emits, against the extern names kama
  declares PLUS every `kama_`/`KAMA_` name the shipped headers define (the emitter writes references of its
  own — a `spawn` trampoline names `kama_isolate_t`, which no kama declaration mentions).
  ⚠️ **MEASURED, AND THE PREMISE DID NOT HOLD ON macOS: 0.32 ms per innocent TU** (interleaved A/B, min of
  40) — about 5 ms on a 350 ms build. The preprocessed output shrinks by only 164 lines, because
  `kama_runtime.h`, which every TU needs anyway, already pulls most of what `kama_os.h` needs here; the seam
  adds 3,157 macros and recording macros is nearly free. **The earlier 4.21 ms estimate this row was filed on
  was drift**, measured one arm after the other on a box whose run-to-run spread is ±13%. Interleave the arms.
  ✅ **AND ON WINDOWS IT DOES HOLD — measured 2026-09-20, so the change STAYS.** Same program, same method
  (interleaved A/B, min of 40), on the Windows VM: an innocent TU preprocesses in **132 ms with the fix and
  237 ms without — 104.5 ms saved per TU, 1.79x**, on a 17-TU program where 16 TUs are innocent. Beside the
  timing, the deterministic half, which no VM noise can touch: **7,029 preprocessed lines / 855 macros with,
  65,652 / 21,749 without.** macOS differed by 164 lines; Windows differs by 58,623. So the union really was
  charging every TU the whole of `<windows.h>`, and macOS's 0.32 ms was the platform where the seam is
  already-included rather than a verdict on the change. ⚠️ **The absolute times are QEMU-inflated** (that box
  emulates x64, and 132 ms to preprocess a trivial TU is not a Windows fact) — the RATIO and the line counts
  are the finding, which is also why the deterministic pair is recorded beside the clock.
  ⚠️ **The ordering contract it introduces, every line of it measured rather than reasoned about.** Each
  module TU must emit, in this order: the feature macros (`KAMA_ONPANIC`, `KAMA_GLOBAL_ALLOCATOR`), then
  `kama_runtime.h`, then its own FFI headers, then the shared header. Getting it wrong is not a compile
  error in two of the three cases — a runtime header pulled in ahead of the feature macros made
  `global_allocator_isolates` HANG, because the TU built the default malloc funnel for a program that had
  declared a pool. `kama_log.h` is not self-contained (it uses `size_t`), which is why `kama_runtime.h`
  precedes the FFI headers; and the FFI headers precede the shared header because they pull system headers
  whose functions the shared header's emitted bodies hand-declare ("cannot apply asm label to function after
  its first use").
- **Bench methodology (don't re-chase).** Measure wasm at the optimizing tier (`node --no-liftoff`). Short
  workloads skew under parallel load — run with nothing else competing. Keep all LLVM-AOT languages at the same
  `-O` level (`-O3`), or the optimization level dominates a tiny kernel.
- **Bench cohort — add Zig.** kama's closest *language* rival (no-GC, AOT, and, as `zig cc`, already kama's
  bundled backend). Port the workloads to `.zig`, add the toolchain. Expect it to cluster with C/Rust on raw
  compute — the signal is the *compile-time / binary-size / RSS* columns and cohort completeness, not the perf
  ranking.
- **Serialization benchmark track.** A headline feature — add a round-trip workload, scoped honestly (it measures
  *library maturity + reflection-vs-compile-time strategy*, a different axis than the compute kernels). Only 6 of
  11 bench languages have stdlib JSON. **v1:** a by-value tree round-trip across the stdlib-JSON six —
  *intrinsic (kama)* vs *runtime-reflection (Go/C#)* vs *interpreted (Python/JS)*. **Document, don't race, the
  object graph** (kama's shared/`Weak`/`Owned` graph serde has no equivalent — a capability note, not a number).
- **Compile-time / suite-time.** Measured 2026-08-09/10 on a 10-core M-series host. The whole record is
  below; there is no separate design doc any more.

  **Shipped, in order of when the evidence justified it:**

  | | change | measured |
  |---|---|---|
  | 1 | `./dev matrix` stopped running the guard block twice (`KAMA_SKIP_CHECKS`) | −61 s from `matrix` |
  | 2 | one parallel guard runner, `tools/run-checks.sh`, glob-enrolled | guards 61 s → 38 s |
  | 2½ | `make -j` | cold compiler build 8 s → 3 s |
  | 3.1 | `kama query` takes an ordered question list — one analysis, N answers | `check-query` 20.9 s → 6.0 s |
  | 3.2 | `kama check --each` — N programs in one process, sharing prelude + import closure | agreement 22 s → 10 s |
  | **5** | **`kama build -j` — the C compiles run concurrently** | **user builds ~2× (below)** |
  | 6 | the harness itself: fifo-semaphore gate, per-run seam sweeps, multi-file leg fanned out | −30 core-s, −9 s wall |
  | **7** | **`-O2` on the compiler itself — it had never been optimized** | **front end 8.2× (below)** |

  `./dev test` **184 s → 122 s → 104.6 s**; guard block **61 s → 14 s**.

  ### Lever 7 — the compiler was built at `-O0`, and had been forever

  **The single largest lever in this section, found last, by taking a measurement the closure-pruning
  brief demanded before any code was written.** `Makefile`'s `CXXFLAGS` carried **no `-O` flag at all** —
  not in the Makefile, not in `tools/`, not in `dev`, not in either CI workflow. Every kama binary ever
  built ran unoptimized, **including the ones `release.yml` shipped**.

  It hid because the `-O` flags anyone looks at are the ones `kama build --release` hands the C compiler
  for the *user's* program (`-O3` native / `-Oz` wasm, `kama.driver.cpp`). That is a different codebase one
  level down, and "we do optimized builds" was true the whole time — about the other one.

  Measured (`OPT ?= -O2`, `examples/httpd`, same host). **Taken when httpd was 32 units; closure pruning
  has since made it 10, so these absolute numbers no longer reproduce** — the ratios are the claim:

  | | `-O0` | `-O2` |
  |---|---|---|
  | `kama check` front end | 338 ms | **41 ms** (8.2×) |
  | ├ closure-parse (32 units) | 174 ms | 13.7 ms (12.7×) |
  | ├ prelude-parse | 28 ms | 2.2 ms |
  | └ analyze | 135 ms | 25.1 ms (5.4×) |
  | `kama build -j 10` | 0.67 s | **0.37 s** (1.8×) |
  | `kama check --each tests/*.kama` (597 files) | 25.3 s | **4.65 s** (5.4×) |
  | `./dev test` wall | 122.0 s | **104.6 s** (1.17×) |
  | `./dev test` **CPU** | 391 s | **197 s** (**1.99×**) |

  **The suite halves in CPU but drops only 17 % in wall clock**, because it is already parallel and its
  remainder is external `clang`, running the fixture binaries, and bash — exactly what lever 6's
  decomposition predicted. CI, on 2-4-core runners, is CPU-bound and should see much more of the 2×.

  Correctness, in the order the evidence was taken — **the optimized compiler emits byte-identical C**:
  every `.c` and the `.gen.h` for `examples/httpd` compare equal, and `kama check --each` over all 597
  fixtures produces byte-identical diagnostics. `-Werror` is clean at `-O2`. A one-off **ASan+UBSan build
  of the compiler itself at `-O2`** ran the whole suite green (974 passed, 26 checks, zero sanitizer
  reports) — worth knowing because `./dev test san` sanitizes the *emitted programs*, never the compiler,
  so nothing else in the gate covers UB in the compiler's own C++.

  `-O1`/`-O2`/`-O3` landed within noise of each other (41.4 / 41.1 / 42.2 ms) and `-O3` built *and* ran
  slower, so there is nothing above `-O2` to chase. Kept overridable (`make OPT=-O0`) for compiler
  debugging and held by [`tools/check-opt.sh`](../tools/check-opt.sh). The from-scratch compiler build
  costs more now (8 s → 23.5 s serial, 3 s → 12.7 s at `-j10`), which is why both CI workflows build with
  `-j4`.

  ⚠️ **Everything measured before 2026-08-10 was measured against an unoptimized compiler.** The rows above
  are re-baselined; anything quoted elsewhere from that period is not. **`benchmarks/RESULTS.md`'s runtime
  columns were unaffected** — the bench builds `--release`, so the *emitted* code was always `-O3`; only its
  compile-time column measured the compiler. Re-run in full 2026-08-10: **kama 1227 ms → 908 ms** for the
  9 bench binaries, i.e. **3.38× C per binary → 2.33×**, while every other language in the cohort drifted
  5-19 % *slower* in the same run. The runtime rows moved 3-5 % together, which is that run's ambient
  noise, not a change — kama stays at C parity on compute. Since kama's figure is transpile-to-C **plus**
  clang, it can never beat C; 2.33× means the front end now costs about a third again what clang costs on
  the same code.

  ⚠️ **The LSP per-keystroke floor below (~85 ms, 86 % `analyze`) is a pre-`-O2` number and has NOT been
  re-measured.** `analyze` alone got 5.4× faster, so the floor certainly moved; the split is not published
  here again until someone takes the measurement rather than deriving it.

  **Lever 6 is where the suite's remaining time actually was, and it is not the compiler.** Decomposing
  the 82 s fixture phase: building all 597 standalone is 33.8 s, running the built binaries is 24.6 s, and
  ~22 s is bash. Cutting at that got −30 **core**-seconds but only −9 s of wall, because the old polling
  gate's latency overlapped with the other nine workers — a prediction of ~12 s that was simply wrong.
  What remains of the 22 s is spread across one `mkdir` and one warning-`grep` per fixture, the subshell
  each job needs, and the result writes. Nothing left there is worth a commit.

  **Lever 5 — `-j`, and it is the only one users feel.** A C compiler handed N sources in ONE invocation
  compiles them **serially**, and a program importing anything from `std` was 16-32 TUs at the time (a
  directory-module import then pulled in every file in the directory — closure pruning has since cut that,
  see below), so `kama build` used one core for ~70 % of its wall time.
  Now each TU is its own `-c` job and the objects are linked. Measured on `examples/httpd`, **then 32 TUs
  and now 10, so these absolute numbers no longer reproduce** — the ratio is what the lever claims:
  C phase 0.93 s → 0.27 s + 0.02 s link (**3.2×**), whole build **1.27 s → 0.67 s (1.9×)**. Degrades
  gracefully — ~1.3× on a 2-core machine — and gains exactly nothing for an import-free program (1 TU).
  Guarded by [`tools/check-build-jobs.sh`](../tools/check-build-jobs.sh); the harness pins
  `KAMA_BUILD_JOBS=1` because its own pool is already core-wide, which also keeps the suite covering the
  single-invocation path. `-j 1` is that path byte for byte.

  ⚠️ **`-j` does NOT move the bench's compile-time column, and should not be expected to.** That column
  builds `--release`, which folds the whole program into one unity TU — there is nothing to split.
  Measured over the 9 bench workloads: `--release` is **1.71 s at both `-j 1` and `-j 10`**, while the
  same nine in **debug** go **2.88 s → 2.04 s (1.41×)**. The win is a dev-loop win, and the bench measures
  release artifacts. If a number for the edit-compile loop is ever wanted, it needs its own debug row —
  don't "fix" the release one.

  **What is left is a product feature, not a suite lever — and two premises died proving it.**

  - **`zig cc` already does incremental rebuilds, so lever 4 (kama's own object cache) is mostly moot for
    bundled installs.** Measured, 32 TUs: one invocation is 4.13 s cold, **0.07 s warm, 0.11 s after
    editing one file** — it has a content-addressed per-TU object cache and re-compiles only what changed.
    That is strictly better than the cache §4 of the old brief designed (no cold-CI penalty, no `gen.h`
    invalidation problem). Per-TU `zig cc` cannot use it (bounded by zig's ~0.18 s process startup: 0.59 s
    cold *and* warm), which is why `-j` clamps to 1 for zig — parallelizing there would be 7× better cold
    and **5× worse in the edit-rebuild loop**. A slim install (the installer's choice whenever a system C
    compiler exists) uses clang, which has no cache, and gets the full `-j` win.
  - **An on-disk front-end cache does NOT fix the LSP's per-keystroke floor**, which is what the old brief
    claimed was its main justification. The LSP already caches parses in-process
    (`kama.driver.cpp` `g_parseCacheMap`); its steady state was **~85 ms/keystroke, 86 % of it
    `CEmitter::analyze`** over the whole closure plus prelude — ⚠️ **a pre-lever-7 number, now stale and
    not re-measured.** Serializing the AST and re-running collect leaves that untouched either way, which
    is the point that still stands. Whether the floor needs *incremental or cached analysis* is now an
    open question rather than a settled one — see §10.
  - **Modular / opt-in stdlib — ANSWERED 2026-09-16 at `0.9.359`: per-module opt-in is a NON-GOAL** (maintainer
    ruling on the measurement below; the row is deleted from ROADMAP.md, and the stdlib is cleared to grow).
    The question was whether emit-on-instantiation + `--gc-sections` suffices, or explicit per-module opt-in is
    warranted before the stdlib grows. The answer splits in two, and only one half was ever a packaging question.

    A ladder of release builds, native. To rebuild it: five programs from an empty `main` up to one
    importing fourteen `std::` modules, each built `--release --keep-c` **into its own directory** (a shared
    one makes every rung count its predecessors' C as its own — that mistake produced a plausible wrong
    answer first), counting C function definitions in the kept `.c` and taking `analyze` as the median of
    five `KAMA_TIMING=1 kama check` runs:

    | program | imports | closure units | analyze | fns emitted | binary |
    |---|---|---|---|---|---|
    | `fn int32 main() { return 0; }` | 0 | 2 | 9.0 ms | 268 | 16,944 B |
    | + `println` (prelude, no import) | 0 | 2 | 8.5 ms | 268 | 33,520 B |
    | + `DynamicArray`, used | 1 | 18 | 17.1 ms | 388 | 33,512 B |
    | 14 stdlib imports, **one used** | 14 | 35 | **302 ms** | 855 | **33,512 B** |
    | the same 14, **all used** | 14 | 35 | 320 ms | 1,209 | 34,368 B |

    **SIZE: pruning holds completely, so opt-in packaging buys nothing.** Importing fourteen modules and using
    one produces a binary *byte-identical* to importing none (33,512 vs 33,520 — noise), because the emitter's
    855 functions are compiled and then dropped by `-dead_strip`/`--gc-sections`. Actually using all fourteen
    costs +856 B, which is the real work. No per-module opt-in switch could improve on "zero".

    **TIME: the cost is the IMPORT, not the use** — +294 ms for imports a program does not use, and only
    +18 ms (6 %) for using them all. Measured per import, each costs 10–79 ms on its own
    (`SortedSet` 79, `PriorityQueue` 33, `path::join` 11) and they are roughly ADDITIVE even though the unit
    sets overlap heavily (18 units each, 35 in union): the cost tracks declarations analyzed, not files opened.

    **Growth is safe, which is what the row actually asked.** A program that imports nothing analyzes 2 units
    in 8.5 ms no matter how large `lib/std` becomes — closure pruning (shipped, §9) means a new stdlib module
    costs every non-importer exactly nothing, and nothing new goes in the prelude. So the stdlib may grow.

    **What is left is not a packaging question** — it is the build-speed one this section owns, which is why
    the verdict was moved here when the row was deleted and §3 (*open design questions*) retired with it.
    `analyze` dominates, and the lever is to emit only what is REACHED; see the bullet below.
  - **The floor is ANALYSIS, and it is paid per IMPORT rather than per use — measured 2026-09-16 at
    `0.9.359`** (the ladder and the table are in the modular-stdlib verdict just above). A program importing
    fourteen stdlib modules and calling one function from one of them analyzes 35 closure units in **302 ms**
    against a 8.5 ms floor, emits 855 C functions for the one it calls, and links a binary byte-identical to
    importing nothing. Using all fourteen adds 18 ms. So the lever is **emit (and analyze) only what is
    REACHED**, not a smaller stdlib or a packaging switch — and the reach-based call graph shipped for
    `--no-heap` at `0.9.348` is the same analysis pointed at a different question. Unrowed deliberately: it is one lever
    on the build-speed question this section already owns, and it wants its own measurement of where the
    302 ms goes (collect vs emit) before anyone designs it.
  - **Declined: `kama build --each`** (batch the fixture builds in one process). Priced at ~9-10 s off a
    129 s suite for a 377-line refactor plus a harness restructure, and it gives users nothing. Not worth
    it; recorded so it is not re-derived.

  **Deliberately NOT taken: folding a build to a single TU.** The biggest raw number (24 TUs 0.52 s → 1 TU
  0.08 s, same binary) but it changes what kama *emits*, and multi-TU emission is load-bearing — the
  logging campaign fixed a whole multi-TU `static` hazard class (`adfffce`) that a single-TU suite would
  stop exercising. (`--release` native already folds to one unity TU, for cross-module inlining.)

- **Closure pruning — SHIPPED 2026-08-10.** A directory-module import used to compile the whole
  directory: `import { std::collections::DynamicArray };` pulled in all 14 files of `lib/std/collections`,
  because `resolveModuleFiles` falls back to a flat listing and the `{…}` names control *visibility*, not
  what gets compiled. `examples/httpd` named four imports and got 32 TUs, 20 of which contributed no live
  symbol. An import now resolves to the files defining the named symbols plus their transitive
  intra-directory closure. Resolution rule: [SPEC.md](SPEC.md#module-resolution). Guard:
  `tools/check-closure-pruning.sh`. Escape hatch: `KAMA_NO_PRUNE=1`, plus `KAMA_PRUNE_TRACE=1|2` for
  per-import decisions and the reference that pulled in each kept file.

  | examples/httpd | before (32 TU) | after (10 TU) | saving |
  |---|---|---|---|
  | `kama build -j 10` | 390 ms | **168 ms** | **57 %** |
  | `kama build -j 1` | 1011 ms | 355 ms | 65 % |
  | `kama check` front end | 43.9 ms | 29.2 ms | 33 % |
  | └ `analyze` | 26.5 ms | 14.2 ms | 46 % |
  | └ `closure-parse` | 14.9 ms | 12.8 ms | 14 % |

  Well past the ≥ 25 % rule fixed before the measurement, and past the 40.5 % the design brief predicted
  from a 32 → 17 hand-prune. The derived closure reaches **10**, and even the parse got cheaper: a module
  no kept file imports is never indexed at all. That also repaid the 1.1 ms the identifier set cost to
  collect, so the front end is now below its pre-campaign baseline on every phase.

  **It changes module semantics**, which is why it landed pre-1.0: a compile error in an unused sibling
  file no longer fails the build, and neither does a conformance that was arriving only because the whole
  directory loaded.

  **Five claims did not survive being run.** Three were caught by the Step-1 measurement and two by the
  implementation; each is recorded because each was asserted rather than measured.

  1. ~~"resolution-level pruning reaches most of the 20 dead units"~~ — the brief settled on 17 units
     remaining, reasoning that a named-but-dead generic TU can never be dropped. True, but it under-counted
     what the closure drops elsewhere: the answer is **10**.
  2. ~~"the intra-directory import graph is sparse, so `import` edges suffice"~~ — the *import* graph is
     sparse but it is not the closure. `priority_queue.kama` has **no `import` at all** and declares
     `DynamicArray<T, A> data;`: an unqualified name resolves against the file's own module scope
     program-wide, so the files of one module reference each other implicitly. The closure follows every
     identifier spelling instead, which is a superset of the references and cannot under-compute.
  3. ~~"parsing is the cheap part, so indexing the directory is free"~~ — at `-O0` parse was 54 % of the
     front end and the objection was real; lever 7 dissolved it. Indexing by **full parse** was the right
     call, and a lightweight declaration scanner would have been wrong for a second reason the brief did
     not have: `view.kama` declares `type view View<T>`, so the type-kind word is a bare identifier rather
     than a closed `value|resource|contract` set. A regex would have missed it.
  4. ~~"a nameless declaration is inert"~~ — two kinds are not, and both are invisible to any closure.
     `type adapter <int32> implements Parseable` registers a conformance for a *primitive* under no name.
     Worse, `spawn` and `parallel_for` require `extern "kama_isolate.h";` from
     `lib/std/concurrent/concurrent.kama` while naming nothing in it — and the demand is program-wide, so
     the `spawn` need not even be in the file that did the import. Both providers are marked unprunable.
  5. ~~"an `extern fn` is a declaration like any other"~~ — this one cost more than half the win.
     `extern fn` declares a C symbol, not a module definition, so several files legitimately repeat it:
     three of collections' fourteen each declare their own `extern fn memset`. A reference to `memset`
     from `fixed_array.kama` was dragging in `map.kama` and `bit_set.kama`, and `hasher.kama` behind
     `map`. A name a file declares *itself* is satisfied there and pulls in no sibling — which took httpd
     from 19 units to 10.

  **Residual, not scheduled.** Five dead-but-kept TUs need whole-program reachability rather than
  resolution-level pruning (`dynamic_array`, `fixed_array`, `view`, `ptr`, `stream` are near-empty because
  a generic materializes at its instantiation site, yet their symbols are genuinely imported). They are the
  cheapest population — one definition each — so the remaining prize is small. A bare `import a::b;` also
  loads the whole module by design: nothing pins a file, and seeding from the importing file's tokens would
  be unsound, since a type reached only through inference is never spelled.

### Toward the fastest server runtime (KR-254, KR-255)

**Where it stands (2026-11-10, with a read deadline, [benchmarks/servers.md](benchmarks/servers.md)'s headline).**
Every arm now also runs keeping an idle limit, as a production server does, re-armed before every read. With the server
saturated on 2 cores of the M4's Linux VM, kama is the fastest arm at 100 and 1,000 connections: 2.6–6.5% ahead of
tokio's thread-per-core runtime, 5.4–6.2% ahead of the C epoll loop at 100 and level with it at 1,000, 1.14–1.23 times
tokio's work-stealing runtime, 1.44–1.72 times Go and 1.6–3.7 times Node's `cluster`. At 10,000 connections its
default arm, io_uring, is behind: tokio-percore serves 8.8–10.9% more and work-stealing tokio 9.9–10.6% more (at
5.5 times kama's p99). kama's own epoll arm is level with tokio-percore or 2.3% ahead there. That gap is loopback's:
a server's cores also run its client's receive of every reply, which costs more under the ring, and with each receive
on its reader's own core, as a network delivers it, kama's ring leads tokio-percore by 10.3% at 10,000 and 20.2% at
1,000 (servers.md's *At 10,000 connections on loopback*; KR-375 measures it as a network would). A server whose clients
share its host at thousands of connections a core runs faster with `KAMA_IO_URING=0`. Keeping the limit costs kama
0.9–2.5% and tokio-percore 0.2–2.8%; it cost kama 4.8–8.4% before `0.9.916` let a park switch straight to the next
fiber while a timer is set.

**Before the deadline run (2026-10-28, kama 0.9.753).** With the server saturated on 3 cores, kama's fibers (an isolate per core, a fiber per connection) are level with tokio's thread-per-core
runtime on echo and like-for-like HTTP at 100 and 1,000 connections and 1.1–2.9% behind it at 10,000; ahead of a
hand-written C epoll loop at 100 and 1,000 connections (4.0% and 0.8%); 1.2–1.3 times Go and 1.4–1.5 times Node's
`cluster`; and ahead of tokio's work-stealing runtime except at 10,000 connections, where it serves 6.5–7.9% more by
leaving some connections waiting (three times kama's p99). Thread-per-core loses where a few connections carry CPU
bursts at low load (KR-255). Compute is at C's speed already ([benchmarks/RESULTS.md](benchmarks/RESULTS.md)).
On x86-64 (an i9-13900K, kama 0.9.755, servers.md's *x86-64* section), kama is level with tokio's thread-per-core arm
from 1,000 connections and with its work-stealing runtime at 10,000, and the C epoll loop leads both kama and
thread-per-core tokio by 6–11% from 1,000 connections.

The first run, on 2026-10-27, mostly measured a trap in the bench VM: podman ran it nested, so every kernel clock read
cost about 1 µs (servers.md says how to check). On the fixed VM, the 1.1% and 4.8% it showed against tokio's
thread-per-core arm were really 7.4% and 5.6%. kama 0.9.752 closed most of that by skipping the `recv` that can only
answer `EAGAIN` after a short read (tokio's rule; [design/fibers.md](design/fibers.md) decision 7), and 0.9.753 by
prefetching the next fiber's saved frame. Asked on 2026-10-27 "what can we do to become the most performant overall?",
the maintainer chose this order: measure what the benchmark leaves out and close the one measured gap first, then
cross-module inlining, then an io_uring design. Cross-module inlining was in place for native already (a `--release`
build folds the program into one translation unit, which beat ThinLTO 3.5 times on `math`); wasm gained the same fold
in `0.9.755`, where `math` ran 2.46 times faster for it ([SPEC.md](SPEC.md) *Building & debugging*). The io_uring
arm, the third, shipped in `0.9.756`–`0.9.765`: on x86-64 1.08–1.24 times epoll's requests at 0.81–0.92 of its CPU,
and on the M4 level up to 1,000 connections and 5–6% less CPU at 10,000 (servers.md's *io_uring* section).

**The field beyond the run.** The fastest servers today are io_uring thread-per-core runtimes (Seastar in C++,
glommio and monoio in Rust), which complete I/O with fewer system calls than the epoll kama and tokio both use, and
hand-tuned HTTP stacks (vectorized parsing, pipelining) such as Go's fasthttp, .NET's Kestrel and the C++ and Rust
servers at the top of TechEmpower's plaintext test. Java's virtual threads are kama's model on the JVM and were not
measured.

<a id="s9-ring-large-chunks"></a>

### The ring arm behind epoll at large chunks (KR-317)

Found 2026-11-04 by the measurement `split` shipped behind. Full-duplex TCP over loopback on one thread, a reader and a writer each side
(`bench/pipe/`, `split`; nanoseconds a chunk each way, the minimum over 7 interleaved rounds, a Linux VM on an M4, the ring allowed):

| | kama, io_uring | kama, epoll | tokio | Go |
|---|---|---|---|---|
| 1 KiB chunks | 1,128 | 1,123 | 1,161 | 2,822 |
| 64 KiB chunks | 13,107 | 12,361 | 12,403 | 15,061 |

Paired by round, epoll is 9% ahead of the ring at 64 KiB in all 7 rounds, and at 1 KiB they tie. kama on epoll ties tokio, so a program on
kama's default arm is what falls behind. It is not the split, which is one pointer load before a system call. Not yet known: where the
time goes (a `RECV` that returns short, more enters a chunk), and whether x86-64, where every write goes through the ring, shows the same.
The ring was chosen on server workloads, whose reads are small; KR-254's ruling on writes is a per-platform rule of this kind.
The cause found for the ring at 10,000 server connections, loopback charging a sender for its peer's receive, cannot be this one: `split`
runs both ends on one isolate, so every packet's work lands on the same core whichever arm runs it.

<a id="s9-bench-network"></a>

### The server benchmark measures what a network delivers (KR-375)

Found 2026-11-11, closing the old row on the ring arm at 5,000 connections a core ([benchmarks/servers.md](benchmarks/servers.md),
*At 10,000 connections on loopback*). On loopback the core that sends a packet also runs its receive, so every server in
`bench/server/` is also charged for its client's TCP receive of each reply. That share is not the server's on a network,
and at 10,000 connections it reorders the arms: kama's io_uring arm serves 0.890 of tokio-percore's requests on plain
loopback and 1.103 with receive flow steering (RFS), which sends each receive to its reader's core as a multi-queue NIC
does (5/5 rounds each). So the benchmark reports a cost no deployment pays, and the headline cannot say which arm a
network favours.

**What to build.**

1. **An RFS mode in `bench/server/`.** Each config runs every arm twice in the same rounds, plainly and as `<arm>+rfs`
   with `lo`'s `rps_cpus` set to every CPU and `rps_flow_cnt` to 32,768 (with `net.core.rps_sock_flow_entries` at
   32,768). The rootless container cannot set either: `net-sysfs` checks `CAP_NET_ADMIN` in the initial user namespace,
   even under `--privileged`. So the run moves into the VM's own network namespace as root: the image builds the
   binaries, and `podman machine ssh sudo` runs them, as the 2026-11-11 measurement did. Or the machine becomes rootful
   (`podman machine set --rootful`), which also lets the container read `/proc/interrupts`, empty in a rootless one.
   `run.sh`'s `busy` and per-request split should then count the client's cores too.
2. **Two machines.** RFS in this VM costs every arm 35–50% of its requests, because each hand-off between cores is an
   interprocessor interrupt the hypervisor traps, so it orders the arms without sizing the gap. A server on one Linux
   host and the client on another, over a real NIC, sizes it. The bench VM cannot be either end as it is: its network
   is podman's user-mode one (`gvproxy`), so a packet crosses a userspace process. The x86-64 section (an i9-13900K)
   has never been measured this way either.

**Already decided, so not part of this row.** The ring stays the default arm, and nothing chooses an arm by load: the
arm that wins on loopback at this density loses when a network carries the traffic, and telling the two apart would
mean one scheduler running both arms for a case `KAMA_IO_URING=0` already serves (servers.md says when to set it).
Polling every 8 runs above 2,500 sockets a scheduler gained 4.4% on loopback at 10,000 at no cost at 1,000. It is not
shipped: it falls short of parity and is unmeasured under RFS, and this mode is where it would be measured again.

<a id="s9-fiber-memory"></a>


#### Memory per idle fiber connection (KR-254)

An idle connection on the fiber arm holds 8.4 KiB (process baseline included) against Go's 8.2, Node's 8.5, tokio's 5.0
and the C loop's 4.2. Most of the difference is the fiber's touched stack, at least a page, which a stackless task
does not have; that floor is the price of fibers without colouring (fibers.md decision 1). Measure what each connection
touches — the stack, the fiber's control block, the socket's registration, the arm's 4 KiB buffer — and trim what is not
the floor: pooled stacks and buffers, a smaller first frame.

The same footprint is what is left between kama's fibers and tokio's thread-per-core arm at 10,000 echo connections.
Switching into a fiber loads its 160 bytes of saved registers from a stack that went cold while thousands of others
ran: about 3.5% of the server's samples at 1,000 connections, in `kama__fiber_swap` (perf files them under the symbol
before it, `frame_dummy`, since the asm label has no function type). `0.9.753` prefetches the next ready fiber's frame
while the current one runs: 1.7% less CPU per request at 10,000 connections (15/15 rounds), and no change at 1,000,
where the frames stay cached. After it, kama and tokio-percore spend the same CPU per request at 10,000 connections,
and tokio serves about 1% more requests a second; at 1,000 the two are within the noise floor. Frames and control
blocks laid out densely, so that a switch touches fewer lines and pages, are the lever left. On x86-64 the two are level
at 10,000 (servers.md's *x86-64* section). Hardware counters (cycles, cache and dTLB misses for the fiber arm against
tokio-percore, `perf stat` through the harness's `WRAP`) are still owed: neither VM exposes a `cpu` PMU, so they wait
for a machine that passes one through.

**The io_uring arm left a decision here (2026-10-29).** On io_uring, `kama_net_write`'s rule is gated by
architecture, as a measured delta:
- x86-64 hands every write to the kernel as a `SEND`;
- elsewhere a write makes its system call first, and is a `SEND` only when the socket is full.
Both rules on both machines are servers.md's *io_uring* table. Every write a `SEND` wins on x86-64: 1.22× and 1.08×
epoll's requests at 1,000 and 10,000 connections, against 1.09× and 1.00×. On the M4 neither wins everywhere. Every
write a `SEND` is level or better up to 1,000 connections and costs 8% more CPU at 10,000; the system call first is
the reverse, 1–2% more CPU per request than epoll up to 1,000 and 5–6% less at 10,000 (the closing check, `0.9.765`,
15 rounds, [benchmarks/ring-close-aarch64.tsv](benchmarks/ring-close-aarch64.tsv)). The M4 ships with that cost at low
density (ruled 2026-10-29), and this row owns it. What separates the rules is the second park a `SEND` costs per
request, a switch back into a fiber whose stack has gone cold, about 0.3 µs at 10,000 connections against a 0.25 µs
`send`. Once this row cuts that cost, measure both write rules on both machines. If every write a `SEND` wins on both,
delete the gate: one rule, x86-64's, and the M4's low-density cost goes with it. The x86-64 box runs its half.

**Measured again on the M4, 2026-10-29 (`0.9.763`, the io_uring arm's profile):** at 10,000 echo connections the
switch is 5.3% of the epoll arm's server CPU, about 0.18 µs each time a fiber is switched into, and the first lines its
code then touches on its cold stack cost about 0.1 µs more. That is more than the ~1% against tokio suggests, because
it is paid on every park, and it decided the io_uring write path: handing every write to io_uring meant a second switch per
request, which on the M4 cost more than the `send` system call it saved, so a write now makes its system call first
(`0.9.764`). A cheaper switch into a cold fiber would help every fiber program, and could let the ring take every
write again, which x86-64 preferred in the io_uring design's C harness ([benchmarks/uring-x86-64.tsv](benchmarks/uring-x86-64.tsv)). Both arms' flat profiles are in
[benchmarks/ring-profile-aarch64.txt](benchmarks/ring-profile-aarch64.txt).

**The cold switch: the plan (2026-10-29), which may let the write gate go.** What a switch into a fiber touches today
(`include/kama_fiber.h`):
- **Its saved registers, on its own stack:** 160 bytes on aarch64 (x19–x30 and d8–d15), three cache lines; on x86-64
  the callee-saved set is about one line. That difference may be part of why x86-64 tolerates a park that the M4 does
  not.
- **A stack per fiber, each its own 256 KiB `mmap` with a guard page below it.** So 10,000 fibers put their saved
  contexts on 10,000 different pages, which no TLB covers (and a guest's miss walks two levels of page tables), and
  every context sits at the same offset within its page, so they compete for the same few cache sets.
- **The control block, from `kama_alloc`**, which the scheduler has just touched to pop the fiber from its queue.

The candidates, each cheap to try once the first step exists:
1. **A cold-switch microbenchmark first** (`bench/fiber/`, beside `bench/poller/`): N fibers parked and woken round
   robin with no I/O, nanoseconds per switch-in at N = 100, 1,000, 10,000 and 100,000, on both machines. It isolates
   the cost the server benchmark buries, and judges every candidate below in seconds rather than a 40-minute run.
2. **Prefetch on wake:** when a completion or an event makes a fiber ready, prefetch its saved context then. It runs a
   whole ready queue later (up to 61 fibers), long enough to hide a miss and a page walk, where `0.9.753`'s prefetch of
   the next fiber only has one run's time.
3. **The saved context in the control block,** as Go keeps a goroutine's registers in its `g`: the switch loads from
   memory the scheduler touched a moment before, and no longer from the stack's page. It changes the switch on every
   architecture (aarch64, x86-64, Windows x64), so it is measured against 2 and 4 before it is chosen.
4. **Stack colouring:** start each fiber's stack at a different offset within its page, so the contexts stop sharing
   cache sets. It costs at most a page of a 256 KiB stack.
5. **Stacks from one arena,** guard pages kept, so neighbouring stacks share page-table pages and a walk is shorter.
   Huge pages are not an option while each stack has its own guard page.

**Measured 2026-10-29: candidate 1 built, 2 and 4 prototyped** (`bench/fiber/`, 10 interleaved rounds each; raw rows
[benchmarks/coldswitch-linux.tsv](benchmarks/coldswitch-linux.tsv) and
[coldswitch-macos.tsv](benchmarks/coldswitch-macos.tsv)). N fibers in a ring pass K tokens, so each hop is one park
and one switch into a fiber that last ran N hops ago; K = 64 keeps the ready queue as deep as the server's turn. A
`touch` arm makes the same channel calls from one fiber with no switch: 15–37 ns a hop at every N, so the growth below
is the switch, not the channels. Each prototype against the tree's own build, paired by round (`ring#2` sits within 1%,
3.5% at one config):

| Linux VM (the server's) | hop | colour | prefetch on wake | both |
|---|---|---|---|---|
| 100, K = 1 | 93 ns | 0.77 · 10/10 | 0.92 · 9/10 | 0.78 · 10/10 |
| 10,000, K = 1 | 227 ns | **0.57** · 10/10 | 0.90 · 9/10 | **0.55** · 10/10 |
| 10,000, K = 64 | 188 ns | **0.88** · 10/10 | 0.99 | 0.90 · 10/10 |
| 100,000, K = 1 | 388 ns | 1.05 · 1/10 | **0.93** · 9/10 | 0.99 |
| 100,000, K = 64 | 371 ns | 1.04 · 3/10 | 0.97 · 8/10 | 1.035 · 2/10 |

macOS (16 KiB pages) agrees: colour 0.69 at 10,000 with K = 1 (421 → 290 ns), 0.94 with K = 64, and 1.03 at 100,000.

What it says:
- **The cost is cache-set conflict, as the plan suspected.** Every stack's top is page-aligned and every fiber parks at
  the same depth, so every saved context sits at the same offset in its page, and the L1, indexed by those bits, holds
  only a few dozen of them however many fibers there are. Starting each stack's top one cache line further into its
  page than the last (the prototype: `colour++ % (page / 64)` lines, `kama_fiber_new`) takes 43% off a hop at 10,000
  fibers, and 23% even at 100, where 100 contexts already overflow three sets.
- **Prefetch on wake is small, and adds nothing once the contexts are coloured.** Alone it is 7–10% at 10,000 and
  100,000 with K = 1.
- **Colour costs 4–5% at 100,000 fibers.** The likely cause: a top shifted up to a page lets the frames under it cross
  into the page below, so a switch-in touches two pages where it touched one, and at 100,000 every page walk misses.
  A colour range that keeps the deepest park frame inside the top page would test it.

**The range, measured 2026-10-29** (Linux VM, 10 rounds, [benchmarks/coldswitch-range-linux.tsv](benchmarks/coldswitch-range-linux.tsv)),
each against the tree's own build: the whole page 0.774 at 100 fibers, 0.583 and 0.876 at 10,000 (K = 1, 64), 1.049
and 1.054 at 100,000; half a page 0.904, 0.586, 0.895, 1.029, 1.052; a quarter 0.987, 0.697, 0.884, 1.016, 1.033. **The
whole page**, then: a bound gives up gains and keeps the cost at 100,000, so the two-pages explanation is wrong. A
likelier one: uncoloured, 100,000 thrashing contexts stay in a few sets; coloured, they sweep the whole cache and evict
the scheduler's and the channels' lines too. The server at 10,000 connections on 3 cores runs about 3,300 fibers a
core, where colour wins; the 4–5% at 100,000 a core is recorded as measured. Prefetch on wake beside colour recovers
about 6% at 100,000 with K = 1 and nothing with K = 64, the server's depth, so it is not kept; `0.9.753`'s prefetch of
the next ready fiber stays.

**Built (`0.9.767`), and the server does not show it** (the M4, 15 rounds, both kama arms coloured,
[benchmarks/colour-rules-aarch64.tsv](benchmarks/colour-rules-aarch64.tsv)). CPU per request against the epoll arm,
the system call first / every write a `SEND`: echo 1.023 / 1.008 at 100, 1.011 / 0.987 at 1,000, 0.963 / 1.084 at
10,000; HTTP 1.018 / 1.005, 1.014 / 0.993, 0.943 / 1.066. The rules split as they did uncoloured, so the gate stays, and
against the C loop in the same rounds kama's CPU per request is where it was (0.93 of C's at echo 10,000, 0.92 before).
In the microbenchmark a fiber touches little but its stack, so set conflicts dominated; a server's fiber also touches
its socket, its buffers, its control block and the kernel's state for its connection, some 3,300 of each per core, and
those misses are capacity, which colour cannot move. **Ruled 2026-10-30, as recommended:** colouring stays, and the
write rule's split is a permanent measured delta (SPEC's *Sockets on a fiber*), re-measured only if the footprint work
below makes the second park cheap on the M4 (one 90-minute run: `kama-fibers-b` from a worktree whose gate reads
`#if 0`). What this row does next is what it began as: shrink what a connection touches (its control block, its
registration, its buffers), the capacity the server's misses are made of. The question as it was put: keep colouring (12–43% where a fiber's
working set is small, as in channel pipelines; 4–5% worse at 100,000 fibers a core; neutral in the server) or revert
it; and whether the M4's 10,000-connection park cost is worked further (candidate 3 moves the context load off the
stack page, but the fiber's frames are on that page, so the page walk would only move), or the write rule stays a
permanent measured delta and this part of the row closes.

**Ruled 2026-10-29: as recommended** — build stack colouring, the range chosen by measurement first; prefetch on wake only if it still pays at 100,000 beside it; 3 and 5 only if the server still shows the cost. The decisions as they were put: build stack colouring, and with what range (the whole page, or only what keeps a park's
frames in one page, measured against each other first); whether prefetch on wake is kept beside it (only if it still
pays at 100,000 on top of the chosen colour); and 3 and 5 are not built unless the server at 10,000 still shows the cost
after colouring.

**Done when:** the switch into a cold fiber is cut, the server's echo 10,000 shows it, and then **both write rules are
measured on both machines** (the quick run, then the closing check). If every write a `SEND` wins on both, the gate in
`kama_net_write` goes and x86-64's rule is the one rule; if the system call first wins on both, the gate goes the other
way; if they still split, the gate stays as a measured delta. Decisions owed before code: which candidates to build
after the microbenchmark ranks them, and, if 3 is chosen, the context's layout per architecture.

<a id="s9-skew"></a>

#### Thread-per-core under a few connections with CPU bursts (KR-255)

**Measured** (servers.md, *Skew at low load*; 15 rounds each). With 12 connections, 2 of them asking for a CPU burst
on every request, tokio's work-stealing runtime serves 1.29 times kama's requests with 100 µs bursts and 1.91 times with
1 ms bursts (15/15 each), at a light-connection p99 of 131 and 123 µs against kama's 221 and 1,245. Go serves 1.12 and
1.59 times. tokio's thread-per-core arm and the C loop fare as kama does. From 100 connections up, kama is ahead of the
work-stealing runtime (12% at 100 connections, 9% with 1 ms bursts at 1,000, at a third of its p99).

**Why.** `SO_REUSEPORT` hashes each connection to a core when it connects, and knows nothing about what it will cost.
A core holding a hot connection serves its others only between bursts, while another core sits partly idle (`busy`
80–88%). A work-stealing runtime moves the waiting tasks to the idle core. With 100 connections or more every core's
queue is full, so stealing has nothing to do and its unfairness costs it.

**Placement alone costs nothing; the burst is the case.** Plain echo with no bursts, at 12 and 24 connections (15
rounds, 2026-10-28; servers.md): kama is level with Go and 3.3% ahead of work-stealing tokio at 12 (15/15), and 1.26
times Go and 1.40 times tokio at 24 (15/15). The kernel's uneven spread varies kama's runs (465,000 to 601,000 requests
a second at 24 connections), but its slowest run there still beats tokio's fastest. Thread-per-core loses only when a
burst holds a core.

**What other runtimes do**, about a burst inside a request and about where a connection runs:

| runtime | a CPU burst in a request | where a connection runs |
|---|---|---|
| Go | preempted after 10 ms; other Ps steal the goroutines waiting behind it | any P, stolen |
| tokio (multi-thread) | `spawn_blocking` or rayon by convention; otherwise other workers steal the queued tasks | any worker, stolen |
| Java virtual threads | runs on its carrier; the ForkJoinPool steals the others | any carrier, stolen |
| Seastar | stays on its shard; a task quota makes long work yield, and heavy work is split or sent elsewhere explicitly | its shard for good (Scylla's drivers are shard-aware) |
| glommio, monoio | stays on its executor; glommio weighs executors by shares | its core for good |
| OCaml 5 Eio | `Executor_pool` | its domain |
| Envoy | stays on its worker | `SO_REUSEPORT`, or "exact balance": each new connection to the worker holding fewest |

**The production answer is decision 5's job pool (KR-3 step 9), already ruled on 2026-10-22.** Fibers never migrate:
they hold state that is not `Sendable`, so moving one between isolates would break kama's sharing rules. A fiber with a
burst submits it as a `Sendable` job and parks on its result. Its core serves its other connections meanwhile, and the
pool's workers steal among themselves, so the burst lands on whichever core is free. That is what Seastar, glommio and
tokio programs do (`spawn_blocking`, rayon), and the program names its burst where it occurs. In the shape decision 9
gives a fiber (step 9 rules the job pool's own spelling):

```kama fragment
// today: the burst runs on this fiber's core, and every other connection there waits for it
uint32 h = mix(b: buf, rounds: rounds);

// with step 9: the burst runs on the pool, this fiber parks, and its core keeps serving
Job<uint32> j = spawn job mixJob(work: give MixWork.of(bytes: buf.slice(from: 0, count: 64), rounds: rounds));
uint32 h = join(job: give j);
```

What it costs, per burst: the job's bundle copied to a pool thread (64 bytes and a count here), one submission, one
park and one completion, a few microseconds against a burst of 100 µs to 1 ms. A process can run up to twice as many
threads as cores, which is decision 5's stated cost.

**Checked against GOALS.md:** the pool is a `std::concurrent` library in kama (#1); a job's bundle is a visible,
`Sendable` allocation (#3); no state that is not `Sendable` crosses an isolate, because fibers stay put (#3a); it is the
one way to move task-parallel CPU work, beside `parallel_for` for data-parallel work (#4); and the burst is named at its
call (#5). It is consistent with practice: it is decision 5 as ruled, and decision 5 named this case as its accepted
cost ("uneven long-lived connections stay where they were accepted"). This row measures that cost and confirms the
remedy.

**Ruled 2026-10-28, as recommended:**
1. The job pool, as decision 5 rules. When step 9 lands, rerun `skew:12` with the burst offloaded, and close this row
   on that result.
2. Load-aware placement (an eBPF `SO_REUSEPORT` program, or Envoy's exact balance) is not scheduled: it is measured
   unnecessary above, and it could not have helped the burst case, since a connection's cost is unknown when it
   connects. It reopens only on a measurement where connections of even cost, unevenly placed, cost thread-per-core
   against stealing.

<a id="s9-tu-header-cost"></a>

### What a user TU parses (KR-68)

**What is open.** Every user TU includes the program's `gen.h`, which carries the prelude's `static inline` bodies and
every generic instance, and `kama_runtime.h`, much of which is macro-generated bodies a given TU never calls. In a
`std::fs` program `main.gen.h` is 9,431 lines against `kama_runtime.h`'s 1,291 expanded. Measured 2026-09-18 on
macOS: a TU with the OS seam removed still paid 18.30 ms of its 22.51 ms to `kama_runtime.h` — though about 13 ms of
any TU is clang starting up (2026-10-15). Nobody has measured what a TU actually USES of either, and that measurement
comes before any proposal. Size `?`.

**Settled, and why the row was re-pointed (decided 2026-10-16, shipped `0.9.647`).** The row began as "move the OS
seam's ~158 `static inline` bodies into one implementation TU, so `kama_os.h` stops pulling 25 system headers into
every TU". Two later facts retired it:

- `0.9.408` gives each TU only the headers its own text names, so on macOS only the stdlib TUs that call the
  seam include it (4 of 14 in a `std::fs` program, `main.c` not among them), and the per-unit cache skips them after
  the first build. The seam's depth is a clean-build cost only.
- Measured interleaved, min of 30, clang on macOS: preprocessing an empty file / `+ kama_runtime.h` / `+ kama_os.h`
  costs 12.9 / 17.4 / 22.6 ms, and parsing 13.3 / 23.3 / 33.1 ms. That is about 10 ms per seam TU, about 40 ms per clean
  build. **An implementation TU compiling all the bodies at -O2 costs 105.7 ms against 33.2**, so the split is a net
  loss.

What shipped instead are the Windows trims. `kama_os.h`, `kama_time.h` and `kama_random.h` already defined
`WIN32_LEAN_AND_MEAN`, which only stops `<windows.h>` pulling sub-headers a user can still include. They now also
define `NOGDI`, `NOUSER` and `NOMINMAX`, which remove declarations and macros for the rest of the TU — and
`<windows.h>` is include-guarded, so a user's own C header after them could never get `CreateWindowExW` or `min`
back. A native release build folds every module into one TU behind `gen.h`'s includes, so the trims are gated per
PROGRAM: the compiler writes `KAMA_OWN_HEADERS_ONLY` ahead of each TU's headers only when every header any unit names
is one kama ships or one of C's own (emitIncludes). Measured with zig's mingw-w64 headers (the toolchain's), a
`std::net` TU preprocesses to 77,037 lines against 81,765 and parses in 200.6 ms against 204.0 (min of 15,
interleaved): about 3 ms per seam TU. A program with any C header of its own keeps the full `<windows.h>`.
`tools/check-header-scan.sh` stays: the no-heap verdict reads these bodies where they are.

<a id="s9-analysis-loaded"></a>

### Analysis costs what an import loads, not what the program uses (KR-501)

Found 2026-12-10 building `std::math`'s `float64` and integer types, on `0.9.1112`. They are ten generated files, and
each vector type has a conversion ctor from every other element type at its size (`F64Vec3.fromI32Vec3(v:)`), so each
vector file imports the other five. A program that names `F32Vec3` therefore loads all six, and every member of every
one is analysed, though the program reaches one type. Measured on the Windows box with one compiler binary and three
std layouts, `kama check` and a debug `kama build` of `tests/math_vec.kama` (which uses `F32Vec2/3/4`), steady state of
four runs:

| `std::math` as loaded | `kama check` | `kama build` |
|---|---|---|
| the new types without the conversions (one vector file reached) | ~155 ms | ~295 ms |
| the conversions, without serde on the five other vector files | ~230 ms | ~385 ms |
| as shipped | ~260 ms | ~415 ms |

`0.9.1111`'s std (three files, `float32` only) measured within 20–35 ms of the first row. An import of `sqrt` alone,
which reaches only `scalar.kama`, costs the same as before. So the cost is analysis of code no program asked for: the
build's extra time matches the check's. It grows with std, and the language server pays it on every pass.

The question for the design pass is the general one: analyse only what a program reaches from its imports, or cache
the analysis of a module nothing in the program changes. The vectors' conversions are the first case that made it
visible, not its cause; `std::collections`' fourteen files are another.

<a id="s9-set-unit-slot"></a>

### A `Set` pays 4 bytes a slot for values that carry nothing (KR-503)

Found 2026-12-10 by the independent review of `Map`'s one-block table (`0.9.1114`). `Set<K>` wraps `Map<K, Unit>`, and the prelude's
`type enum Unit { Unit }` lowers to a C enum: `sizeof(Unit)` is 4 and `alignof(Unit)` 4 on arm64 (measured `0.9.1111`).
A `Set<uint8>`'s 8-slot table therefore asks for 48 bytes: 8 of keys, 32 of `Unit` values, 8 of tags. Only 16 of them
carry anything. set.kama called `Unit` "the zero-size payload". Rust's `HashSet<T>` is `HashMap<T, ()>`, and `()`
is zero-sized, so the values take no space.

C has no zero-size object, so the fix is one of these:
- the map stores no values when `V` carries none (a comptime branch on `V`);
- `Set` gets a table of its own;
- a one-case, payload-free enum lowers to something that `Map` can skip.

Not yet briefed. The first is the least code if `Map` can tell at compile time.

<a id="s9-packed-le-reads"></a>

### Safe code reads packed little-endian samples out of bytes at under half C's speed (KR-529)

**Found 2026-12-12** by an audio package holding its WAV reader in kama against dr_wav. A WAV's samples are bytes: int16
or 24-bit little-endian integers, to be turned into float32. Over typed views, a counted loop bounded by the views' own
lengths is at C's speed in safe kama, since clang hoists the checks. Over bytes it is not:

```kama
fn void s16(ConstView<uint8> b, View<float32> out) {
    isize n = b.length() / 2 < out.length() ? b.length() / 2 : out.length();
    for (isize i = 0; i < n; i = i + 1) {
        int32 v = cast<int32>(b[2 * i]) | (cast<int32>(b[2 * i + 1]) << 8);
        ...
```

Measured on `0.9.1150` (Apple M4, `--release`, fastest of 7, four rounds interleaved, 5,760,000 samples):

| the read | time |
|---|---|
| `ConstView<int16>` to float32, safe | 0.32–0.38 ms |
| the same, the range checked once over raw pointers | 0.34–0.38 ms |
| 16-bit from bytes, `b[2 * i]` and `b[2 * i + 1]` (or a byte counter) | 0.92 ms |
| 24-bit from bytes, `b[3 * i + k]` | 3.7 ms |

The package measured the same shape on `0.9.1113` (natively 0.95 and 3.9 ms; in node 2.2 to 2.4 and 4.9 ms against 1.19
and 2.1 with the range checked once). `std::num::loadU16(from:, at:, order:)` checks its range and loops over the width
at every call. The fast form today is `unsafe` alone: check the range once, then cast the bytes' pointer to
`UnsafeConstPtr<int16>` or read byte by byte through `UnsafeConstPtr<uint8>`, which is what the package ships.

**Asked:** either a safe view of a byte view's little-endian integers, its length checked once when it is made (the
package cites Rust's `chunks_exact` with `i16::from_le_bytes`, and bytemuck's `cast_slice` where alignment holds), or
the per-byte checks of a strided index (`3 * i + k` under `i < b.length() / 3`) hoisted as unit-stride checks already
are. A slow safe path is a feature, not a defect. **A brief is owed:** the two directions, the comparison read and
cited, 24-bit (which has no primitive) and the wasm numbers, measured on the brief's own day.

<a id="s10"></a>

## 10. Tooling / distribution (deferred)

<a id="s10-generate-step"></a>

### A manifest step that generates code before analysis (KR-338)

A game engine on kama generates part of each game's code from records, and decided not to commit the output. A game's
own sources import the generated module (`import { game::gen::World }`), so until something has written it every
front door fails. **Measured `0.9.860`:** a package listing `gen` under `modules`, with `src/gen` absent as git leaves it on a
fresh clone, fails `kama check kama.json` with "cannot resolve module 'game::gen'"; restored, it checks. (The note that
used to blame the manifest now names the missing folder, `0.9.864`.) None of the keys `docs/packages.md` lists runs a
step first.

**What others do.** Cargo runs a package's `build.rs` before compiling it, and the build script writes into `OUT_DIR`,
re-run when the files it declares with `rerun-if-changed` change. Zig's `build.zig` is a program that can add a
generate step whose output a module imports. Bazel and Buck have genrules with declared inputs and outputs. Go's `go
generate` runs only by hand, and its output is committed, which is the other answer: no step, and the repository holds
generated code.

**The shape the report asks for:** a manifest entry naming a step that kama runs before analysis, with its inputs and its
output module declared, so kama can skip it when nothing changed and `kama query` and the language server see what it
wrote. The step is a kama program (a workspace member under `tools/`, say), so it needs no shell and runs the same on
every host. Open for the design: whether the output lands in the source tree or under `out/`, how `kama lsp` runs a step
it must not run on every keystroke, what a step may read (only declared inputs, as Bazel enforces, or anything, as
`build.rs` may), and whether a dependency's step runs in its consumer's build. **Not a non-goal:** committing generated
output works today, but it leaves a generator's users to remember to run it and to review machine-written diffs, and a
build step is how the languages kama measures itself against answer it. Wanted by the owner as a general-purpose tool.

**Half of the mechanism exists since `0.9.1096`** (KR-463 decision D, ruled to be one mechanism with this): a target's
`packager` (its `step` until `0.9.1103`) names a kama project that kama builds for the host in a kama of its own
(`buildPackager`) and runs with a verb on argv and the build's context in one file (`runPackager`, E3). The generate
step would add a verb, its declared inputs and output module, and a trigger before analysis.

**The trust decision goes with this row (2026-12-09).** A step is the one place a dependency's code runs outside the
program, on the building machine and unsandboxed (docs/packages.md *A package's code at build time*). Today an adopted
platform step is bounded by its opt-in (the program adopts the target), by the lock's tree hash, and by kama naming it
the first time it builds into an output folder. A generate step runs before every build, analysis and the editor
included, so this row's design decides for both kinds whether a step must also be listed by its content hash in the
program's kama.json (npm 12's committed allowlist), and whether a step is sandboxed (SwiftPM's plugins). The maintainer
asked for that to be settled before a dependency's generate step can run in its consumer's build.

<a id="s10-trusted-input"></a>

### Trusted input for a program under `kama run` (KR-378)

**Built `0.9.967`** (Windows box, 2026-11-17), as ruled: a program under `kama run --target WASM` asks
`std::app::runner`'s `input(steps:)`, and the runner makes the steps over the DevTools protocol (a pipe, Chromium) or
WebDriver BiDi (Firefox), attached only to a program that can ask. The record is SPEC's *Application loop* (`std::app`)
and targets.md's *`kama run` in a browser*; `tools/check-wasm-run.sh` proves it on every browser a leg has, in a debug
and a release build. The brief's measurements and its 11 decisions are in commits `cf04df19` and `7e108d07`, and
`bench/webinput/` reruns them:
- `node bench/webinput/probe.mjs <browser> --headless --out=<f>.json`, then `node bench/webinput/summarize.mjs <f>.json`.
  Options: `--port` for the DevTools port, `--scale=1.5`, and `-- <args>` passed to Chromium.
- The visible runs, on Windows: `powershell -NoProfile -STA -ExecutionPolicy Bypass -File bench/webinput/visible.ps1
  -Node <node.exe> -OutDir <dir> <browser.exe>...`.

**What the build rests on, measured** (the rest is targets.md's):
- When the protocol answers, the page's listeners have run, except a wheel on Chromium under a passive listener, whose
  event lands within the next frame. So the glue reports `Done` one frame after the runner's answer.
- A request can arrive before the protocol is attached, since the page loads first; the runner holds it until then.
- Firefox counts a double click only within one `input.performActions` call, so the runner sends a whole request as
  one action chain there (each step a tick). Chromium's protocol keeps no input state, so the runner keeps it: each
  pointer's place, buttons and click count, the touches down, and the keys held.
- Chromium caps a key event's text at 3 UTF-16 units, so the runner types a longer character a code point at a time.

**Owed: the consumer's proof.** `@kama/window`'s 11 browser cases (a click on an unfocused canvas, real keys and Tab,
a key released elsewhere, a drag released outside, a touch drag, pointer lock taken, moved, given back and refused
again) pass under `kama run`, and its separate driver retires. That is done in its repository; the row closes on it.
Ported on 2026-12-11, the cases hit four defects on the Mac, fixed in `0.9.1122`–`0.9.1125` (Chromium's pointer lock,
Firefox's focus, the key codes, a fractional wheel), each now held by `tools/check-wasm-run.sh` on the Mac host.

<a id="s10-worklet-files"></a>

### A worklet build packs files it cannot fetch, and its release never starts (KR-528)

**Found 2026-12-13** by a package whose web audio plays through an AudioWorklet. A program adopts the package's
worklet target, a second build of the same program loaded into an `AudioWorkletGlobalScope`, which has no `fetch`:

```json
"AUDIO_WORKLET_INSTANCE": { "triple": "wasm32-emscripten-none",
  "emSettings": { "ENVIRONMENT": "worklet", "SINGLE_FILE": 1, "MODULARIZE": 1, "EXPORT_ES6": 1, "INVOKE_RUN": 0 } }
```

Measured on `0.9.1150` with emsdk 7.0.4, node standing in for the worklet (no `fetch`, no `XMLHttpRequest`):

| the program | debug | release |
|---|---|---|
| `assets`, or a dependency's `preloadFiles`, nothing read | starts, with none of the files | never starts: one run dependency, forever |
| `assets`, read with `std::asset::readText` | starts; the read answers `NotFound` | never starts |
| `embedFiles`, read with `std::fs::readText` | starts, reads it | starts, reads it |
| no files | starts | starts |

kama packs a web build's files with emscripten's file packager (`docs/targets.md`): `<name>.data`, and a loader whose fetch must
finish before the module may start. A 19-byte file took `engine.js` from 9,456 bytes to 27,858. In a worklet the fetch
fails. In release the loader's run dependency is never removed, so the factory's promise never settles, without a word.
In debug, emcc's assertions-only pre-js, which kama copies (`<name>.preload-pre.js`), empties `Module.preRun` under
`ENVIRONMENT_IS_AUDIO_WORKLET`, dropping the loader with it, so the module starts with no files. The program cannot keep
them out: an adopting entry refuses `assets` (they are the package's to say), and a dependency's `preloadFiles` join
every build.

**Ruled 2026-12-13 (the user): a worklet-only build packs none, and `std::asset` answers `Unsupported` there.**
Considered:
- **A, pack none** (ruled). The manifest already says where the build runs, and emscripten's own debug check already
  drops the loader there. The sacrifice, worklet code opening a program's file and finding none, is why point 2 exists.
- **B, embed them instead** (`--embed-file`). Every declared file copied into the worklet's JS (base64 under
  `SINGLE_FILE`) and its memory: a game's whole content in its audio thread, which reads none of it. Rejected.
- **C, a target key saying its builds ship no files.** It says again what `ENVIRONMENT` says, and only the target's
  package could set it. Rejected.
- **Refusing `std::asset` at the import**, as a bare-metal build refuses `Channel`. The worklet build compiles the whole
  program, `main` included, so this would refuse every program whose page code reads assets. Rejected.

**To build:**
1. A build whose `emSettings.ENVIRONMENT` lists `worklet` alone packs no file: no `<name>.data`, no loader, nothing set
   for preloading. Debug and release both start.
2. `std::asset` in that build answers `IoErrorKind::Unsupported` for every name, never `NotFound`: the build ships no
   assets, which is a different mistake from a misspelled name.
3. A worklet-only target's own entry naming `assets` or `preloadFiles` is refused by `kama check`, naming `embedFiles`
   (a file the worklet itself reads goes in the module). What joins every build, the root's `assets` and a dependency's
   `preloadFiles`, is simply not packed for it.
4. A guard that a worklet-only build starts in both modes and that an embedded file reads (node standing in, on the
   wasm leg); an xfail for point 3; the rule in `docs/targets.md` and SPEC.

**Owed before code:**
- An `ENVIRONMENT` listing `worklet` beside `web` or `worker` (one build used in a page and in a worklet) is not probed.
  The page's instance must still load; the worklet's should skip the loader in both modes, as emcc's debug check does.
- How other toolchains treat a program's files in a worklet, read and cited here. Only emscripten's own check, the one
  kama copies, has been read.

<a id="s10-webrun-visible-start"></a>

### In a visible Chrome window on macOS, the first input reaches nothing (KR-512)

**Found 2026-12-11**, checking `0.9.1122`'s fix for Chromium's pointer lock in a visible run, as its brief asked. The program is
`tools/check-wasm-run.sh`'s input program, run by `kama run … --target WASM` without `--headless`, on macOS 26.7.3 (arm64)
with Chrome for Testing 157.0.8103.50 as `$KAMA_BROWSER`.

| the page made | pause before the first click | the first four requests' events on the page |
|---|---|---|
| named on the command line (`0.9.1121`, with `0.9.1124`'s key codes patched in) | none | none, 2 of 2 |
| by `Target.createTarget` (`0.9.1122`, the same patch) | none | none, 2 of 2 |
| by `Target.createTarget` | 0.5 s | all, 2 of 2 |
| by `Target.createTarget` | 1 s | all, 2 of 2 |
| by `Target.createTarget` | 2 s | all, 1 of 1 |

Without the pause, each of the first four requests (a click, a key, Shift+A, `Text("é")`) answers `Done`, so the page drew
a frame after Chromium answered, and no listener saw any of their events; the fifth (a wheel) and everything after it
arrive, pointer lock included. Headless, nothing is lost. So the answer `Done` is wrong for a visible run's first
half-second: a test waiting on it reads an event that never came.

targets.md's *In a window* says a visible run takes requests as a headless one does. That was measured on Windows, where
nothing like this was seen.

**Next.** Find what the page or the protocol shows before input starts to land, for the runner to wait on before the
first step. Candidates are the window's activation, the page's `document.hasFocus()`, and its first `focus` event. Look at
each over the first second, with a click made every 100 ms. Then check whether Puppeteer or Playwright wait on anything
after `Target.createTarget` before they make input. Visible Firefox on the Mac has not been checked for the same loss.

<a id="s10-browser-unsignalled"></a>

### `kama run` cannot end a browser it may not signal (KR-539)

**Found 2026-12-14** on the Linux box (x86-64, Ubuntu, snap Firefox 160, revision 9181), while fixing the snap's profile
(`0.9.1168`) from a session VS Code started.

- **What happens.** The runner ends the browser with a signal (`kill()`, then SIGKILL after 5 s). The Firefox snap's
  AppArmor profile (`snap.firefox.firefox`) takes a signal only from an unconfined process, and on Ubuntu VS Code and
  everything it starts run under the `vscode` profile, which is in `unconfined` mode and restricts nothing else. The
  kernel logs `apparmor="DENIED" operation="signal" … profile="snap.firefox.firefox" … signal=term peer="vscode"`, and
  the `kill` answers EACCES (the shell's `kill` says "Permission denied").
- **What the runner does** (`0.9.1168`). It prints the program's output, says *"the browser (…, pid N) is still running:
  the system refused the signal that ends it (EACCES)"*, removes the run's directory and exits with the program's
  status. The browser stays: a headless one unseen, a visible one with its window open, its profile deleted under it.
  Before `0.9.1168` node's `'error'` for the refused signal was taken for a failed start, and the runner threw 5 s later
  (`browserProc.kill` on null), leaving its directory behind.
- **Who meets it.** Anyone running `kama run --target WASM` from VS Code's terminal on Ubuntu with a snap browser, and
  any harness under a profile the snap does not take signals from. A plain terminal is unconfined and is not affected,
  and neither is Ctrl-C, which the kernel sends.

#### Measured on `0.9.1175` (Linux box, Firefox 160 snap rev 9181, Chrome for Testing 156)

Each run was started from VS Code's terminal (label `vscode`), the condition that fails, with the profile under
`~/snap/firefox/common` as `kama run` keeps it since `0.9.1168`. The probe served a page that reported
`navigator.webdriver` over HTTP, then ended the browser one way and listed the processes still naming the profile.

- **Why the kernel refuses.** The snap's profile (`/var/lib/snapd/apparmor/profiles/snap.firefox.firefox`) takes a signal
  only from its own snap (`signal peer=snap.firefox.*`), from any snap (`signal (receive) peer=snap.*`), and from an
  unconfined process (`signal (receive) peer=unconfined`, "eg, systemd"). VS Code's processes read `vscode (unconfined)`:
  the profile is in unconfined *mode*, but its name is `vscode`, and that is the peer the rule compares.
- **A signal, as today:** EACCES, and Firefox still running 15 s later (the defect, reproduced).
- **The service manager delivers it** (`systemd-run --user --quiet --wait --collect kill -TERM <pid>` after the refusal):
  Firefox ended about 0.1 s later, headless 3 of 3 and visible 1 of 1, with no process left. The page read
  `navigator.webdriver` false.
- **Over the automation protocol.** Starting the browser with the agent on, and no session yet, already makes the page
  read `navigator.webdriver` **true**: Firefox with `--remote-debugging-port=0`, and Chromium with
  `--remote-debugging-pipe`. Both browsers read false without the flag. A BiDi session made at the end, then
  `browser.close`, ended Firefox in 0.5 s with status 0 and no process left. CDP's `Browser.close` did the same for
  Chromium in 0.3 s. Attaching only at the end therefore does not keep the page unautomated.
- **A transient unit** (`systemd-run --user --pipe --wait --unit=…`, then `systemctl --user stop`): Firefox ended at once,
  `webdriver` false, nothing left. SIGTERM to the `systemd-run` bridge ended the bridge alone, and the unit and the
  browser kept running.
- **The page closes itself** (`window.close()` with `dom.allow_scripts_to_close_windows`): an http page ended Firefox,
  visible and headless, about 1 s after the call, with status 0. The earlier negative was one probe of a `data:` page.
- **Prior art, read.** emrun ends its browser by signal too (`Popen.kill()`, then `os.kill(pid, 9)`, then `killall` by
  name), so it has the same defect in a confined terminal. Playwright is always attached and closes over the protocol,
  which suits a test tool, whose pages are automated anyway. Neither was run here.

#### The problem

The runner ends the browser by signal, and on Ubuntu a snap browser accepts a signal only from an unconfined peer or a
snap. Any runner whose own label is something else gets EACCES: VS Code's terminal, its tasks and its debugger, and any
harness started from them. The run then ends and leaves the browser running: a visible window stays open, a headless
browser runs unseen, and in both its profile is deleted underneath it.

#### The solution (recommended): the service manager delivers a refused signal

- **The mechanism.** The runner sends every signal through one function. When the kernel answers EACCES or EPERM on
  Linux, that function asks the user's service manager to deliver the same signal:
  `systemd-run --user --quiet --wait --collect kill -<SIG> <pids>`. The manager is unconfined, the sender the snap's
  rule names.
- **Where it applies.** The three places the runner signals today all go through that function: the end, the SIGKILL
  5 s later, and the stragglers' SIGKILL.
- **Where no manager answers** (a container, a session without one), the run says what it says today, adding that
  `systemd-run` could not deliver the signal.
- **Pros.**
  - A run that works today is unchanged: the same start, the same process group, Ctrl-C and `timeout` reach the
    browser as before.
  - The page is never automated.
  - Visible and headless runs both work (measured).
  - It costs one short-lived process, and only on a refusal.
- **Cons.**
  - Linux with a user service manager only. snapd requires systemd, so every system with a snap browser has one in a
    login session; a container without one keeps today's message.
  - It runs a system command. It is only ever `kill`, in the user's own manager, against the user's own processes.

#### The alternatives

- **Close over the automation protocol** (BiDi `browser.close`, CDP `Browser.close`).
  - Pros: no signal and no external command; it works on every OS; it ends a browser whose page hangs.
  - Cons: the agent has to be on from the start, and that alone makes every page read `navigator.webdriver` true. That
    overturns KR-378's rule that only a program that asks for input is attached, for every run on every OS, to fix a
    Linux-only refusal.
  - Cons: until the runner attaches at the end, the port is open with no session, so another local process could take
    the browser's one session. Firefox's agent also needs node 22.
- **Start every Linux browser as a transient unit**, and stop the unit to end it.
  - Pros: the stop always comes from the manager, so no refusal ever happens.
  - Cons: it changes how every Linux run starts. A visible browser needs the session's display environment passed on
    explicitly, since the manager's environment is not the shell's. The browser leaves the terminal's process group, so
    Ctrl-C and `timeout` no longer reach it.
  - Cons: a runner killed with SIGKILL leaves the unit running (the bridge's SIGTERM already does, measured). A container
    without a manager still needs today's path, so there would be two ways to start a browser.
- **The page closes itself** when the program ends.
  - Pros: measured to work in Firefox, visible and headless.
  - Cons: it cannot end a page that hangs, one that never loaded, or a run ended by Ctrl-C or a harness while the
    program is still running, so it needs another way anyway. It would be a second way to do what the signal does.
    Chromium's rule for a window that a script did not open is unmeasured.

#### Decisions to rule

1. **The shape:** the service manager delivers a refused signal, over the three alternatives.
2. **One function for every signal the runner sends** (the end, the escalation, the stragglers), so that no place can
   skip the fallback.
3. **Where no manager answers,** the run ends as it does today and says that it could not deliver the signal either way.
4. **The guard.** CI's runners are unconfined and cannot reproduce the refusal. `tools/check-wasm-run.sh`'s "nothing
   left" case already fails when it is run from a confined shell, which is why this box's sessions run browsers
   through `systemd-run`. That case holds the fix wherever the guard runs confined. Recommended: say so in the guard,
   and run the matrix from VS Code's terminal on this box once the fix lands.

<a id="s10-firefox-inflight-blur"></a>

### A Firefox request in flight at the macOS blur loses the focus (KR-513)

**Found 2026-12-11** while making `tools/check-wasm-run.sh` hold `0.9.1123`'s fix. That fix gives Firefox's page the focus
(`browsingContext.activate`) before each request, because headless Firefox on macOS takes the focus away once, unasked,
1.15–1.47 s after load. The guard's first request was then made `[Pause(2 s), click]`, so that the click would come after
the blur. Run on the Mac host with Firefox 160, the activate came at the request's start, the blur came during its pause,
and the click focused nothing. The canvas's `focus` event arrived with the next request's activate, one request late.
The guard now waits 2 s before its first request instead, which holds the fix as built.

A request is one `input.performActions` chain on Firefox, because Firefox counts a double click only within one call
(KR-378's measurement). So the runner cannot activate between a chain's steps without ending the chain. Only a request
that is running at the blur is affected, and only for its steps after the blur. Without a long `Pause`, a request takes
tens of milliseconds, so the risk is a request made in the first 1.5 s that pauses across that moment.

**Options** (not yet ruled):
- **End the chain at a long pause (recommended, provisional).** When a step is a `Pause` longer than any double-click
  interval, the runner makes the chain before it, sleeps the pause itself, activates, and makes the rest. BiDi keeps
  input state (keys held, buttons pressed) across `performActions` calls in a session. A double click cannot span such a
  pause, so no click count is lost. The cost is one activate (about 0.2 ms) per long pause. Still to settle: the interval
  (the Mac's default and Firefox's `ui.click_hold_context_menus` are unread), and whether a short pause can straddle the
  blur at all.
- **Activate again on the page's blur.** A listener the runner installs (`script.callFunction` with a channel) tells it
  when the window loses focus, and the runner activates. That covers a blur at any moment. It races a step already
  scheduled, though, and it gives the focus back to a visible run's page whenever the person switches away.
- **Find the blur's cause.** It happens with or without a BiDi session, `focusmanager.testmode` does not stop it, and
  Bugzilla refused an automated search. Firefox's macOS headless widget is the place to read. If it is a Firefox defect,
  report it upstream; either way, kama needs one of the above until a fixed Firefox is the floor.

<a id="s10-wgpu-fetch"></a>

### A released kama fetches the wgpu-native SDK a package names (KR-519)

**The need.** Natively, `"webgpu": true` links wgpu-native's prebuilt SDK. Only a kama checkout can fetch one
(`tools/fetch-webgpu.sh`, which takes the newest release unless `WGPU_NATIVE_VERSION` pins one), and a release ships
no way to. So a program on a WebGPU binding package, built with a released kama, gets the SDK by hand: wgpu-native's
release zip for each platform, then `$KAMA_WGPU_DIR`. A binding is generated from one wgpu-native release's headers,
so the version is the package's to name, not the newest. Asked: one command, as emcc fetches its WebGPU port on demand.

**What the design has to honour.**
- **Builds never fetch** (packages.md): the fetch belongs to `kama pkg install`, and a build reads what install left.
- **Integrity.** What is fetched is recorded by hash, as a `url` dependency's tarball is, so a second machine gets
  the same bytes or a refusal.
- **Per platform and ABI.** One SDK per host platform, and on Windows one per ABI (`-msvc` beside the GNU one,
  as targets.md's `webgpu` says). A cross build wants the target's SDK, not the host's.
- **The trust line.** Today a package ships source, never binaries: packages.md *A package's code at build time*.
  A prebuilt library fetched because a package names it is a new route, and the brief decides how it is bounded:
  a fixed vendor and URL kama knows, a hash in the lock, and the program's own opt-in (`webgpu` is already the
  program's to set, since a dependency cannot turn it on).
- **Two packages naming different versions** of one SDK in one program: refused, or one version for both.
- Whether this is wgpu-native's alone or the first case of "a package names a prebuilt native SDK". The latter
  touches KR-338's trust decision.

**Prior art to read before ruling** (from memory, not checked):
- emscripten's `--use-port` fetches a port into its cache on demand, at build time.
- Rust `-sys` crates download a prebuilt library in `build.rs` (`rusty_v8` by version, with an environment variable
  to use a local copy instead).
- Zig's `build.zig.zon` holds lazy dependencies by URL and content hash.
- Go's cgo uses the system's libraries and fetches none.

Not yet briefed.

<a id="s10-ci-3840"></a>

### CI's Windows test step dies with exit 3840 (KR-485)

**Filed 2026-12-08 from two CI logs** (the Windows box's `ci-watch` saves of jobs 146153624844 and 147143015664).

| run | leg | compiler | step started | died | last phase | `sleep 120`s alive after |
|---|---|---|---|---|---|---|
| #561 | windows-x64, `./run_tests.sh` | `0.9.1074` | 16:20:45 | 16:37:48 | single-file fixtures, 5 min after the guards | 63 |
| #571 | windows-msvc, `KAMA_MSVC=1 ./run_tests.sh` | `0.9.1091` | 02:02:26 | 02:25:50 | single-file fixtures (the guards are skipped there) | 53 |

**What the logs show.**
- The step ends with `Process completed with exit code 3840`, with no `FAIL` line and no summary before it.
  3840 is `0x0F00`, which is how an msys2 process started by a native parent reports a death by signal 15.
- The workflow's post-failure step lists the processes the job started that are still alive. In both runs the step's
  `bash ./run_tests.sh` (12-06: pid 1984, whose parent 2944 is gone; 12-08: pid 7344, parent 6884 gone) and its
  workers are still building fixtures. So the TERM reached the step's own shell, the one `msys2.CMD` started, and
  not the harness.
- 50–63 `sleep.exe 120` processes are alive, each started in the last 80–120 s before the death, each with a parent
  that no longer exists. They are `watchdog_run`'s naps, orphaned when the trap that should kill them did not.

**Not yet known.**
- **Who sends the TERM.** Nothing in the harness, the guards or the fixtures signals a parent, a process group or
  pid 0 (searched with `git grep`). Every shell `kill` names a pid taken from `$!`, and kama's own kill on Windows is
  `TerminateProcess` on a handle with exit code 1. The step's shell was alive from the step's start, so a Windows pid
  reused from a dead nap cannot be its pid. Whether msys2's pid table can still map a stale `$!` onto it is unmeasured.
- **Whether the orphaned naps are the cause or a symptom.** `watchdog_run`'s comment names the race that orphans one:
  a fast fixture's TERM lands between `sleep … &` and `nap=$!`. On a runner where a fork costs tens of
  milliseconds, most fixtures in a minute losing it is plausible. Nothing yet ties an orphan to the step's death.
- Neither death came from the runner. The log has no cancellation or time-limit line, and the job continued to its
  post-failure steps.

**What to find first.** The next death should name its sender:
1. Have the step's shell trap TERM and print msys2's process table, with msys2's pids beside the Windows ones.
2. Have `watchdog_run` log every pid it kills to a file the post-failure step prints.

Then decide between a fix in the watchdog (a nap that cannot outlive its subshell, as `timeout(1)` gives where the
host has it) and a fix in how the step starts the harness. The fix's proof is a week of pushes with no 3840 on the
Windows legs. A single green run proves nothing about a fault seen twice in three days.

**2026-12-08:** CI #572 (`8baec336`) and #573 (`30eaefdf`) both ran windows-msvc and windows-x64 to the end with no 3840.

**2026-12-10: measured before the instruments** (msys2 runtime 3.6.10 on the Windows box).
- **msys2 numbers processes from a counter of its own.** Successive `$!` were 1707, 1710, 1713, …, with Windows pids
  that bore no relation to them. A `kill` in bash names one of these numbers, never a Windows pid.
- **`ps -ef` prints no Windows pid on msys2** (`UID PID PPID TTY STIME COMMAND`). Plain `ps` and `ps -e` print
  `PID PPID PGID WINPID …`.
- **The TERM went to one pid, not to a process group.** The step's shell runs without job control, so `run_tests.sh` and
  every worker share its process group, and in #571 all of them outlived it. A signal to the group would have ended
  them too.
- **Bash runs a trap only after a foreground command ends.** A trap on the step's shell has to `wait` on a background
  suite, or it would run only when the suite was over.
- In a local run of 40 fixtures, every dog's TERM found its nap set (40 dog kills, 40 nap kills). On CI, an orphaned nap
  would show as a dog kill with no nap line from that dog.

**The instruments (2026-12-10).**
- *`tools/ci-term-trap.sh`*: both Windows legs' test steps source it, so it runs in the step's own shell. It prints that
  shell's msys2 pid and Windows pid, then runs the suite in the background under a TERM trap. On a TERM the trap prints a
  `::error::` line with the time, `ps -e`, and every logged kill aimed at the shell's pid. The suite then runs to its end,
  and the step fails all the same (the maintainer's ruling, 2026-12-10: the defect stays red).
- *`run_tests.sh`*: `watchdog_run`'s kills go through `watchdog_kill`. When `KAMA_KILL_LOG` is set (CI's Windows legs
  only), it appends `<time> sender <pid> <dog|nap|child>: kill <args>`, with the target pid last on each line.
- *The post-failure step* prints the log's last 200 lines.

A kill logged against the step shell's pid names the sender. If none is logged, the sender is outside the watchdog: a
fixture, a guard (they run before the suite on windows-x64 only), or msys2 itself. Since the step now survives the
signal, a recurrence reads as the trap's `::error::` line rather than as exit 3840, and the fix's proof is a week of
pushes with neither. The background start is itself a change (the suite's stdin becomes `/dev/null`), so a quiet week
before any fix lands would not count as one.

**2026-12-11: the first capture.** CI #587–#589 ran both Windows legs clean. CI #590 (`95e2da76`, the Mac's docs push
over `0.9.1121`) caught the TERM on windows-x64. The step shell (msys2 pid 1768, Windows pid 948) started at 17:12:43,
the guards passed (130 of 130, ending at 17:36:40), and at 17:43:10 the trap fired **twice in the same second**. The
suite then ran to its end, 3,754 passed and none failed, and the step failed on the trap's line as ruled. Job
150151410291; this box saved its log as `ci-watch-150151410291.log` in the user's temp folder.

What the capture settles:
- **Not the watchdog.** No logged kill names pid 1768. Every kill in the log names a dog or a nap, five-digit msys2
  pids from `$!`.
- **Not the process group.** Every process in `ps -e` has PGID 1768. `run_tests.sh` (1775) sets no TERM trap, and it
  finished the suite, so the TERM was aimed at pid 1768 itself, as #571's survivors already suggested.
- **Not a guard.** The guards had ended about six minutes before, and `ps -e` shows none of their processes.
- **Not the runner.** No cancellation and no time limit; the job ran on through its post steps.
- **Not another leg.** #590's TERM came 3 s after windows-msvc finished, but #571 died 17 s before wasm finished, and
  #561 died with no job ending near it. Each leg is its own VM in any case.

What was alive at that second: the step shell, `run_tests.sh`, its `cat`, and three `kama` compiles with their bash
parents. Also 56 orphaned naps (`sleep` with PPID 1), started over the two minutes before (17:41:15 to 17:43:10), as in #561 and #571.

**Leads, unmeasured.**
- **A number taken for the wrong pid.** On msys2 3.6 a process that is not msys2's shows up in `ps -W` under its
  Windows pid plus 0x400000 (measured on this box), so `kill 1768` always names msys2's 1768. 1768 is a multiple of
  4, a legal Windows pid. A sender holding a native process's Windows pid (kama's `Process.id()` on Windows) and handing
  it to msys2's `kill` would reach the step shell whenever the two numbers match. No such sender is found in the
  harness or the fixtures (searched 2026-12-11). Measured 2026-12-12, below: the
  msys2 process gets the TERM.
- **msys2 itself.** A stale pid, an exiting process's signal pipe, or the exit of an orphaned nap. Two TERMs in one
  second suggests one event that delivers twice, or two kills that resolve to the same process.

**The trap, widened 2026-12-11** (tools only, rides with the next push). It prints `ps -W`, which lists the native
fixture binaries running at that second as well, and the watchdog's last 30 kills at any target, not only those
aimed at the shell. The next capture therefore names what ran and what was killed at that second. The week of pushes
with none starts again from #590.

**2026-12-11, later: measured on the Windows box** (msys2 runtime 3.6.10). CI #591 (`1336c57b`) gave no verdict: the Mac's
pushes superseded it, and its windows-x64 leg was cancelled 75 min in.
- **A TERM sent to a child just forked can be lost.** `sleep 300 & kill $!`, 20 times: one child outlived its kill, which
  returned 0, and the parent's TERM trap never ran, so the signal reached neither. With 0.5 s between the fork and the
  kill, 0 of 10 survived.
- **Around a fast fixture, the watchdog orphans nearly every nap.** CI's tree was rebuilt here: a root shell sourcing
  `tools/ci-term-trap.sh`, a suite under it, and eight workers each running `watchdog_run` (copied from `run_tests.sh`)
  around `hostname.exe`. The kill log held 5,852 dog kills and 56 nap kills in 5,908 cycles, and 5,728 `sleep`s were
  left alive, every one an orphan. They took the box to 1.1 GB free of 12 GB before they were killed. The dog's TERM
  arrives while the dog is still forking its nap, and bash runs the trap at the next command boundary, between
  `sleep … &` and `nap=$!`. `nap` is still empty there, so the nap lives on. This is the race `watchdog_run`'s comment
  names, and with a fixture faster than a fork it happens on almost every cycle. CI's fixtures are slower, which is why
  it saw dozens of orphans, not thousands.
- **No TERM reached the root shell** in 8,308 cycles over two runs. So neither the orphans nor the lost kills, alone, are
  the sender. CI saw the TERM about once in 15,000 fixtures, which is more cycles than this ran, and CI's fixtures
  compile and run where these ran `hostname.exe`.

Whoever the sender is, a nap that can outlive its dog is a defect of its own, and the fix is in the watchdog. Either the
dog waits with no child at all (bash's `read -t` on a descriptor that never becomes ready), or the nap is taken down by
something other than a trap that can run before `nap=$!`.

**2026-12-12: the nap is gone** (`run_tests.sh` only). The dog now waits in a `read -t` that nothing answers, sets no
TERM trap, and so has nothing to take down when the harness ends it. What the `read` waits on follows the job
semaphore's split. Off Windows it is a fifo the dog opens read-write. Under msys2 it is the pipe of a `cat` coprocess
the dog starts: a fifo there can hang its last closer forever when a holder died without closing (the hang `spawn`'s
comment records), and a killed dog is such a holder. The `cat` needs no signal to end: its stdin closes with the dog.

The watchdog, lifted out of `run_tests.sh` before and after, around `hostname` from eight workers:

| | msys2 3.6.10, 400 cycles | Linux (WSL2, bash 5.3.9), 2,000 cycles |
|---|---|---|
| the old dog | 396 `sleep`s left alive | 83 left alive |
| the new dog | none, and no `cat` | none |

- **The race was not Windows'.** One fast fixture in 24 orphaned its nap on Linux too; a slower fork only made it
  nearly every one on msys2.
- **Same cost.** Both ran their cycles in the same wall time (5 s on msys2). The old dog forked a `sleep`; the new one
  forks a `cat` on msys2 and nothing off it.
- **The hang path holds.** A child that outlives a 3 s timeout is marked and killed by both, and the new dog's harness
  returns 3 s sooner: the old dog's trap could run only after its `sleep 3` ended.
- **Through the real harness on msys2:** a fixture that sleeps 60 s under `KAMA_FIXTURE_TIMEOUT=5` reads "HUNG — killed
  after 5s", 154 other fixtures pass, and no `sleep` or `cat` is left.
- **Through the real harness on Linux (WSL2):** the same fixture reads the same line, 160 others pass, and no `sleep`
  is left.
- **A dog that barks early would kill a healthy fixture,** so a `read` that returns before the timeout (a coprocess
  that did not start) sleeps the rest out.

Not measured here: bash 3.2, which macOS runs. It parses the file (`coproc cat` is a simple command to it, as in
`spawn`'s setup) and takes the fifo arm; CI's macOS leg and the Mac are its proof.

**2026-12-12: the pid collision, measured** (msys2 runtime 3.6.10). The lead above holds as a mechanism and still has
no sender.
- **msys2's `kill` reads a number as an msys2 pid and nothing else.** Given the Windows pid of a native process that no
  msys2 process shares, it answers "No such process" and the native process lives on.
- **When an msys2 process has that number, it gets the TERM.** A private copy of the runtime has its own pid counter,
  which starts in the hundreds, as on a fresh CI machine. There the counter was walked up to the Windows pid of a
  running native `ping`, 8212, and a shell was started on it: msys2 pid 8212, its own Windows pid 32320. `kill 8212`
  from another msys2 process ran that shell's TERM trap, and the `ping` was untouched.
- **The counter does not wrap at 65,536.** One walk took it past 134,000, and `ps -W` lists native processes from
  0x400000 up, which is likely its ceiling. If so, a CI run never hands the step shell's number to a second msys2
  process, and a stale msys2 pid cannot be the sender.

So the sender, if this is the route, holds a native process's Windows pid and gives it to msys2's `kill`: bash's
builtin, or `kill.exe` found on `PATH` by a native program. None is found: the one shell `kill` in the fixtures
(`tests/proc_group.kama`) is compiled off Windows, and the harness kills only its own `$!`.

**What this does not settle.** The sender of the TERM is still unknown, and no measurement ties it to an orphan. With
the naps gone, the next capture's `ps -W` shows the step shell, the harness and the fixtures alone. The week of pushes
with no trap line starts again from the push that carries this.

**The week so far (checked 2026-12-13, in each Windows job's annotations, which carry the trap's `::error::` line even
on a green job):** no trap line on CI #596 (`593999e2`, pushed 2026-12-12 18:09Z) through #604 (`34d79d2a`), that is 7
runs to their end and #600 and #601 cancelled by the next push. The week ends 2026-12-19: quiet to then is the proof
this section asks for, and a capture before then names, in its `ps -W` and its kills, what ran at that second.
Checked again 2026-12-14: no trap line on #605 through #613 (`ab82a732`), #606 cancelled by the next push.

<a id="s10-device-input"></a>

### Trusted input on an Android device run (KR-397)

**Status: built `0.9.984` on the Windows box, 2026-11-18. Owed before the row closes: the run on the Quest (decision
6), with the fixture as it stands (`KAMA_ANDROID=1 ./dev fixture app_runner_device` with the headset attached).** The
surface's record is SPEC *`std::app::runner`* and targets.md *`kama
run` on a device*, and the build's reasoning is its commit; what stays here is the brief that ruled it and what the
build measured beyond it. Filed 2026-11-17 by [KR-378](#s10-trusted-input)'s decision 7, when a program on a device
could only hear `Err(NoRunner)`. iOS is a non-goal: input is made only by XCUITest, from a process of its own.

**Briefed 2026-11-18 on the Windows box (the emulator `kama34`, API 34, x86_64); ruled the same day, all six
decisions as recommended (below), and claimed by that box.**

*What others do.* Every Android UI-test tool makes input from something the system trusts, never from the app:
- *Espresso and UiAutomator* run as an instrumentation in the app's process and inject through `UiAutomation`, which
  holds `INJECT_EVENTS`. The test is Java in the APK, so they need no channel to the host.
- *Appium's UiAutomator2 driver and Maestro* install such an instrumentation as a server APK of their own and drive it
  from the host over `adb forward`.
- *Chrome's DevTools on Android* listen on an abstract UNIX socket (`localabstract:chrome_devtools_remote`), which a
  host reaches with `adb forward`, and an app needs no permission to listen there.
- *Flutter's `integration_test` and Unity's test framework* synthesize events inside the framework. The OS never sees
  them, which is what KR-378 refused for the web (`isTrusted`).
- *`adb shell input`* is InputManager's own injection, made as the shell user, which holds `INJECT_EVENTS`.

*Measured on `kama34`:*

| | |
|---|---|
| what `input` makes | `tap`, `swipe`, `draganddrop`, `keyevent` (`--longpress`, `--doubletap`), `keycombination`, `text`, and `motionevent DOWN/MOVE/UP/CANCEL` for a pointer held across steps; touchscreen, `mouse` and `stylus` sources accepted |
| what it does not | no `scroll` on API 34 (`Unknown command`), so no wheel; one pointer, so no second touch; `text` throws on a non-ASCII character (`é`: a NullPointerException in `InputShellCommand.sendText`); a key goes down and up in one `keyevent`, so a key held across other steps exists only as a chord (`keycombination`) |
| a step's cost | inside one `adb shell`: `cmd input tap` 15 ms, the `input` script over it 27 ms, a `motionevent` DOWN and UP 28 ms, a `keyevent` 14 ms. From the host, a new `adb shell` each time: 177–393 ms, the session's setup. So the runner keeps one shell open |
| a channel back | `adb reverse tcp:N tcp:N` let a process on the device reach a listener on the host, which had the request 3.4 ms after the connection opened. An app needs the INTERNET permission for it |

*Mapping KR-378's steps* (SPEC, `std::app::runner`) onto `cmd input`:
- `Press`, `Move` and `Release` of `Touch(id: 0)` become `motionevent DOWN/MOVE/UP`. Any other id is
  `Refused("one touch at a time on Android")`.
- `Mouse` and `Pen` become the `mouse` and `stylus` sources, with the primary button only. Any other button is refused.
- A `KeyDown` and its own `KeyUp` with no step between become one `keyevent`, with keys mapped from
  `KeyboardEvent.code` to `KEYCODE_*`. Keys held over each other's down and up become a `keycombination`. A key held
  across any other step is refused.
- `Text` of ASCII becomes `input text` (a space as `%s`). Anything else is refused.
- `Wheel` is refused on API 34; whether a newer `input` scrolls is unprobed.
- `Pause` is the runner's sleep.
- A step's place: `kama run` on the web takes CSS pixels in the viewport, and Android injects in screen pixels. So the
  request carries the window's origin on the screen, which only the app knows, or it is asked of `dumpsys window`.
- `Done`: whether `cmd input` returns once the app has handled the event (inject mode wait-for-finish) or only once it
  was queued is unprobed. If queued, `Done` waits a frame after, as the web's does.

**Options.**
- **(A) REC. The runner makes the steps with `cmd input` through one `adb shell` it keeps open.** It reaches every
  device kama runs on and installs nothing, at about 15 ms a step. The refusals above are said by name.
- **(B) An instrumentation APK of kama's own** (Appium's route): `UiAutomation` makes any `MotionEvent` (several
  pointers, every button, scroll axes) and any text in milliseconds. But it is a second APK in Java, built and signed
  per run (d8 and the JDK are in the SDK kama already finds), and a test harness kama would maintain. Later, only if (A)'s
  refusals are what programs meet.
- **(C) Input made inside the app**: the OS never sees it, which KR-378 refused. A non-goal.

**The channel from the program to the runner.**
- **(i) REC, owed a probe from an app's process.** The glue, under `kama run`, listens on an abstract UNIX socket named
  for the run, and the runner connects to it with `adb forward tcp:N localabstract:<name>`. This is Chrome DevTools'
  route: no permission, and nothing in the APK differs between `kama run` and `kama build`.
- **(ii)** `adb reverse` to the runner's port. Measured to work, but the app needs INTERNET, which a debug build could
  not add without differing from what `kama build` makes.
- **(iii)** A request as a logcat line, answered by a sentinel event: no answer for a refusal, so rejected.

**Decisions, ruled 2026-11-18 as recommended** (the maintainer: the recommendation is the best):
1. (A) as the input (rec.), (B) later only on evidence, (C) a non-goal.
2. Channel (i) (rec.), with its probe first; (ii) if an app cannot listen on an abstract socket.
3. The refusals by name, as the web's are: a second touch, a button other than the primary, a key held across steps,
   non-ASCII text, a wheel. Each would be lifted by (B).
4. The window's origin: carried with the request (rec.), since the app knows it at no cost.
5. `Done` after `cmd input` returns, plus a frame if the inject mode only queues (to probe).
6. Proof: the browser fixtures' Android twins as APKs on `kama34`, and a run on the Quest when the user plugs it in.

**What the build measured** (2026-11-18, `kama34`, API 34, x86_64; the probes' apps were scratch projects, the proof is
`tests/app_runner_device.d`):
- **Channel (i) holds** (decision 2): an app with no permission at all listened on `@<name>` and the host reached it
  through `adb forward tcp:0 localabstract:<name>`, a line and its answer in 5–64 ms. Until the app listens, adb accepts
  the host's connection and closes it with nothing read, so the driver connects again every 100 ms until the glue says
  `kama-runner 1`. The device's shell user cannot reach the socket instead (`nc -U @name` reads the name as a path), so
  the host is where the runner lives.
- **`cmd input` waits for the app** (decision 5), except for a chord. Against a handler that holds each event 300 ms, a
  tap returned after 616–624 ms, a `motionevent` 316 ms, a `keyevent` 622 ms and `text A` 1,237 ms (its four events), so
  `Done` follows the last command with no frame. `keycombination` returned in 19 ms: it injects asynchronously. A
  `keyevent KEYCODE_UNKNOWN` behind it returned only after 1,820 ms, the chord's four events and its own two, so a chord
  is followed by that sentinel, and the glue swallows it (keycode 0 from device -1) before the program's handler.
- **The window's origin** (decision 4): NativeActivity's window is `[0,0][320,640]`, the whole display (fill × fill,
  `LAYOUT_IN_SCREEN`), and a tap made at 100,100 reads 100,100 in the app. The origin still travels with each request,
  read from the decor view's `getLocationOnScreen`, for a window in split screen or freeform.
- **A window that has never drawn takes no touch.** Its input frame is `[0,0][0,0]`, so InputDispatcher drops each touch
  ("Not sending touch gesture to … ActivityRecordInputSink … NO_INPUT_CHANNEL") while `cmd input` returns success in
  15 ms; a key still reaches the focused window. The fixture fills its window first.
- **The opening animation moves the first request.** The fixture's first click, made just after the app's first frame,
  read 100,97–98 in 3 runs of 3, and 100,100 in 3 of 3 with the device's three animation scales at 0. Every later step
  was exact. Recorded in targets.md with Android's own advice (turn animations off on a test device); kama changes no
  device setting. **Ruled 2026-11-18: documented, with no opt-in in `kama run`** (the maintainer took the
  recommendation). Gradle's `testOptions.animationsDisabled` turns them off for a run and Appium's
  `disableWindowAnimation` can, both opt-in; kama does not, since a setting changed for a run outlives a run that is
  killed, and the person's device keeps it. A test of exact positions turns them off on its device once, as Espresso
  says.
- **Also seen:** a mouse or pen press reports `buttonState` 0 and no `ACTION_BUTTON_PRESS`; a touch's moves are resampled
  (a move made at 120 read 122). Both are in targets.md. An app on `Pace::EveryRefresh` that never presents ticks with no
  pacing at all, as SPEC says (a probe's 3,600-tick deadline ran out in under 8 s).

<a id="s10-workspace-target"></a>

### A workspace build of a target only some members declare (KR-456)

**Filed 2026-12-02 on `0.9.1044`.** `kama build kama_workspace.json --target MACOS_X86` hands the target to every
member, and the first member without a `MACOS_X86` arm stops the run with *unknown target*. A target is matched by
name and members are separate projects, so this is coherent, not a defect. But a second arch of a built-in is the
ordinary case for a Mac app (its Intel slice), and today a build script names the members that have the arm instead
of building the workspace. Each member also restates the arm's triple and toolchain.

What a brief has to settle:
- *A built-in that takes an arch* (`MACOS` built for `x86_64` with no arm declared), as Cargo takes `--target` for
  every member and Xcode builds both arches of one scheme.
- *Or a target the workspace declares once*, which every member inherits unless it overrides it.
- *What a member without the target does:* skip with a line saying so, or refuse.

The *unknown target* message listed every built-in a manifest adjusted a second time (`…|WINDOWS|HOST|LINUX|…`). That
was fixed in `0.9.1045` and is held by `tools/check-compilefor.sh`.

<a id="s10-ios-device-input"></a>

### Trusted input on an iOS run (KR-445)

**Filed 2026-11-24, when KR-281 built `kama run` on iOS.** A program under `kama run` asks `std::app::runner` for
input in a browser (KR-378) and on an Android device (KR-397). An iOS app hears `NoRunner` today, on the simulator and on
a device, since nothing in the run makes its input. `tests/app_runner_device.d` takes that path on the iOS leg (42).

**Why it is not a day's work.** Android lends a run its own injection, `cmd input`. On iOS:
- `simctl` makes no touch or key. Its `io` verb records the screen, and its `ui` verb sets appearance.
- The public route is XCTest's: a UI test bundle, run beside the app by `xcodebuild test`, synthesizes events through
  `XCUICoordinate` and `XCUIElement`. Appium's XCUITest driver (WebDriverAgent, a server built as such a bundle) and
  Maestro go this way.
- Meta's idb goes through the simulator's private frameworks, which kama does not ship against.

**What a brief decides.** Whether the run builds and installs a test runner of kama's own beside the app (WebDriverAgent's
shape), and how the app reaches it (a socket, as on Android). Which of the runner's steps XCTest can make: a touch at a
point, typed text and hardware keys (`XCUIDevice` has a few), and no mouse or pen on an iPhone. Whether the device's run
gets the same, since XCTest runs on a device signed for development. Probes first: a runner bundle generated as kama
generates the app's project (decision 8), its cost per run, and whether events reach a `CAMetalLayer` view as a
person's do. Unscoped until then.

<a id="s10-release-signing"></a>

### Signed releases (KR-135)

`release.yml` signs nothing on any platform. **Scheduled** for when releases go to people outside this repo.

**Windows — measured 2026-10-04 on a Windows 11 Home box.** Smart App Control left evaluation mode on its own
(`HKLM\SYSTEM\CurrentControlSet\Control\CI\Policy`: `VerifiedAndReputablePolicyState` 1, `SAC_PreviousState` 2)
and from then on refused to start msys2's `clang++.exe`, a source-built `kama.exe`, and every executable a kama
build produced: *An Application Control policy has blocked this file*, event 3077 in
`Microsoft-Windows-CodeIntegrity/Operational`. Two consequences, and the second is the one that bounds this row:

- A signed release `kama.exe` is what lets a SAC machine start kama at all. Microsoft describes SAC as allowing
  an app with a valid signature from a trusted CA when its cloud service has no verdict. **Unprobed here**: the
  first signed build is the probe.
- Signing kama does nothing for what kama BUILDS. Each output is a new unsigned executable, and SAC blocks it as
  it blocks the output of every compiler. Signing users' programs is not kama's job, so a development machine
  runs with SAC off. That is a `docs/platforms/windows.md` line, not part of this row.

Two ways to sign: Azure Trusted Signing (a Microsoft-held key used from CI, a monthly fee, identity validation
first), or an OV certificate, whose key has had to live on a hardware token or a cloud HSM since 2023, which is
awkward from a hosted runner. Check the price and eligibility when this is picked up. ⚠️ The bundled variant
also ships `zig.exe`. Whether zig's Windows release is signed is unprobed. If it is not, a bundled install on a
SAC machine starts kama and then cannot start its compiler.

**macOS.** The maintainer already holds a Developer ID Application certificate and a notary API key (since
2026-09-30), in a login keychain. CI needs the same identity exported as a `.p12` repository secret and imported
into a temporary keychain on the runner, plus the notary key as a second secret. Notarization wants every Mach-O
in the submission signed with that identity, under the hardened runtime (`--options runtime`) and with
`--timestamp`, so the bundled `zig` is re-signed with ours. A ticket cannot be stapled to a bare Mach-O (only
to an `.app`, a `.dmg` or a `.pkg`), so a tarball's binary is checked online at first launch. Shipping a `.pkg`
instead, so the ticket travels with it, is the open choice.

<a id="s10-agent-tooling"></a>

### kama's own AI-agent tooling (KR-148)

Asked for 2026-10-14: kama should carry its own tooling so that an LLM or an agent can work in a kama codebase with
the compiler and the language server behind it, beside the `llms.txt` it already ships. The ask names a skill (one
that would likely drive the language server), agentic workflow helpers embedded in this repo, the `ponytail` skill
(github.com/DietrichGebert/ponytail) as a reference for the shape, and using the same tooling to develop kama itself.

**Brief, 2026-10-15 on `0.9.626` — its decisions open the next session.** The hosts and peers below were read from
their own docs or source that day; the timings were measured on this Mac.

**What kama ships today.**
- `kama agents install` writes `AGENTS.md` (200 lines, embedded in the binary); a one-line pointer to it for each of
  six tools that read their own file first; `AGENTS.package.md` for a library; and, with `--skill`, the 129-line
  `kama query` cookbook at `.claude/skills/kama/SKILL.md`. Claude Code now reads `AGENTS.md` natively when a project
  has no `CLAUDE.md` (v2.1.277+, code.claude.com/docs/en/memory), so the `--claude` pointer is for older versions and for a
  project that already has a `CLAUDE.md`.
- `kama query` costs 0.03 s on one fixture and 0.21 s for `--diagnostics` on `lib/std/process/process.kama` with its
  closure, but **1.75 s for `--search` at package scope over the stdlib's 14.6k lines**. Package scope analyzes every
  file the manifest claims, so the cost grows with the project and is paid per process. Every mode except `--search`
  takes a `LINE:COL` (1-based, 0-based), and the skill already has to say "try one column left".
- `kama lsp` holds the same analysis resident and answers diagnostics, hover, definition, references,
  implementation, rename, document and workspace symbols, completion, signature help, semantic tokens and an
  auto-import fix. It has **no call hierarchy** — KR-33's first residual.
- `llms.txt`, at the root and on kama-lang.org.
- This repo's own sessions use none of it. `.claude/skills/` vendors `ponytail` and `karpathy-guidelines` only, no
  language server is in the agent's loop, and load-bearing procedures live only in an assistant's per-account memory
  — for one, *a grammar change is four artifacts plus a pins commit*, which no repo doc states whole. AGENTS.md's
  *Where things are written down* forbids exactly that.

**What the hosts offer** (code.claude.com/docs: plugins-reference, code-intelligence, skills, marketplace-reference).
- **A code-intelligence plugin.** A plugin's `.lsp.json` names a server (`command`, `args`, `extensionToLanguage`).
  Claude Code starts it the first time a matching file is edited, **pushes its diagnostics into the conversation
  after every edit** ("Found N new diagnostic issues"), and gives the model a read-only `LSP` tool: definition,
  references, hover, document symbols, workspace symbol search, implementations, call hierarchy. Anthropic maintains
  such plugins for 12 languages (gopls, rust-analyzer, clangd, pyright, sourcekit-lsp, …). The one language *vendor*
  in the official list is Shopify (Liquid), whose own repo is its marketplace. When a server's binary is on `PATH`
  and an added marketplace lists a plugin for the extension, Claude Code offers to install it.
- **Skills** follow the open Agent Skills standard (agentskills.io, 46 clients listed: Codex, Copilot, Cursor,
  Gemini CLI, Junie, Kiro, …), and `.agents/skills/` is the cross-agent install path. Claude Code adds two things: a
  line `` !`command` `` in a skill runs when the skill loads and is replaced by its output, and `paths:` loads a skill
  only for matching files.
- **A plugin's source can be a `command`**, "when a tool installed on the user's machine produces the plugin
  directory"; Claude Code re-runs it once per session.
- **Hooks** (PostToolUse on Edit|Write) and **MCP servers**, whose tool definitions are charged to every session,
  are the other two channels.

**What peers ship.**
- **Go: `gopls mcp`**, experimental since gopls v0.20 (July 2025), over stdio or attached to the editor's session.
  - Its default tools are `go_workspace`, `go_package_api`, `go_diagnostics`, `go_rename_symbol`,
    `go_symbol_references`, `go_search`, `go_file_context` and `go_vulncheck`.
  - Its source leaves the position-based `go_references` off by default: it "requires a location, which models tend
    to get wrong. The symbolic variant seems to be easier to get right".
  - MCP cannot push, so the instructions (`gopls mcp -instructions`) tell the model: "After every code modification,
    you MUST call the `go_diagnostics` tool".
  - The Go blog (2026-02) gives the reason: diagnostics as "guardrails" for models that deny newer APIs exist.
- **Dart/Flutter** ships the most:
  - `dart mcp-server`: experimental, about 24 tools (analyze, LSP lookups, run tests, pub search, format);
  - an official Claude plugin repo, `flutter/agent-plugins`, bundling skills with that server;
  - rules files in four sizes;
  - **skills shipped inside packages.** A pub package carries `skills/`, and `dart run skills@ get` installs its
    dependencies' skills into `.agents/skills/`.
- **Deno** has an agent entry point (`deno.com/agents.md`) and a skills repo whose CI type-checks every code block and
  checks every `deno <subcommand>` against the installed Deno.
- **Kotlin** has `kotlin-agent-skills`: task-shaped skills with Claude and Codex plugin manifests.
- **Rust** has nothing official. rust-analyzer's maintainers declined: "not the job of rust-analyzer to implement an
  interface for LLMs".
- **ponytail**, the shape the ask named:
  - one canonical `SKILL.md`;
  - an `AGENTS.md` that is a "compact always-on instruction set for agents without skill support";
  - thin per-host adapters ("Keep adapters thin.");
  - the repo as its own Claude marketplace;
  - a CI script that fails when a rule copy "drifted from AGENTS.md".

  That is the design `kama agents` already has: one text, pointers never copies, and `check-agents.sh` holding the
  embedded copy byte-identical.

**The gap, in order of what it costs an agent.**
1. **Feedback depends on the agent remembering to ask.** An agent learns an edit broke the program only if it runs
   `kama check`. Every peer with a language server now has that pushed after each edit. kama has the server and does
   not wire it in.
2. **The skill is a copy that goes stale.** `--skill` writes the text of the compiler of that day, so a later
   compiler's query modes never reach it, and only Claude Code reads it where it is written.
3. **Positions are what models get wrong**, by the gopls team's finding and by our own skill's warning, yet every
   `kama query` mode but `--search` takes one.
4. **This repo does not use its own tooling**, so nothing exercises it daily.

**Recommendation.** One plugin whose every byte comes from the installed compiler, with the language server kama
already has as its channel. The CLI stays unchanged as the interface for every other host.

1. **A `kama` plugin, four small files, nothing copied:**

   ```
   .claude-plugin/plugin.json    {"name": "kama", "description": "…", "license": "MIT OR Apache-2.0"}
   .lsp.json                     {"kama": {"command": "kama", "args": ["lsp"], "extensionToLanguage": {".kama": "kama"}}}
   skills/kama/SKILL.md          frontmatter, then one line:  !`kama agents print --skill --body`
   skills/kama-package/SKILL.md  frontmatter (paths: kama.json), then:  !`kama agents print --package --body`
   ```

   An agent that edits `src/app.kama` to `int8 a = big;` then sees, without running anything:
   `Found 1 new diagnostic issue … a local is declared int8, so it cannot be initialized with a int32 — …`.
   The skill text is printed by the `kama` on `PATH`, so it describes the compiler actually in use, and the plugin
   needs no release of its own. Where a policy turns off skill shell execution, the line becomes a placeholder; the
   stub's one line of prose then says to run `kama agents print --skill`.
2. **Hosted in this repo.** `.claude-plugin/marketplace.json` goes at the root and the plugin under
   `agents/claude-plugin/`, four static files that are not embedded. Users add it with
   `/plugin marketplace add cosmic-canopy/kama` (sparse checkout). Listing it in Anthropic's directory is the
   maintainer's act. That listing is what makes Claude Code offer the plugin, unasked, to anyone with `kama` on `PATH`.
3. **`kama agents install --skill` also writes `.agents/skills/kama/SKILL.md`**, the cross-agent path, and
   `kama agents list` says Claude Code reads `AGENTS.md` natively from v2.1.277.
4. **Symbol-named queries.** Every cursor mode also takes a symbol instead of a position:
   `kama query kama.json --refs app::util::encodeTo`. It resolves as `--search` resolves, and an ambiguous name is
   refused, naming the candidates. gopls made this its default, for the reason above.
5. **Call hierarchy, pulled forward from KR-33.** `kama lsp` gains `callHierarchy/incomingCalls` and
   `outgoingCalls`, and `kama query` gains `--callers` and `--callees`. The LSP tool exposes the hierarchy, and "who
   calls this" is the question an agent asks before a change.
6. **A guard on the guidance**, as Deno has. Every `kama …` command line in the skill and in `AGENTS.md` runs against
   a fixture project, and the plugin's JSON is checked against the documented schema (strict keys), with
   `claude plugin validate` where that CLI exists. It joins `check-agents.sh`.

**Not recommended, each with its reason.**
- **An MCP server (`kama mcp`).** Go and Dart both ship one, and that is the strongest case for it. Against it:
  - It is a second way to ask what `kama query` and `kama lsp` already answer, and its tool list is charged to every
    session.
  - It cannot push diagnostics either: gopls has to tell the model to call `go_diagnostics` after every edit, and
    AGENTS.md already says the same of `kama check`.
  - Its one real gain, a warm index for a host with neither shell nor LSP, is the query floor (§9). That fix helps
    every caller if it is made under `kama query`.

  Proposed verdict: a **non-goal**, answered by the CLI plus the server, and revisited the day a host matters that
  has no shell.
- **A PostToolUse hook running `kama check`.** The plugin's pushed diagnostics already do this, from a warm analysis
  rather than a cold one per edit.
- **A kama flavour of ponytail.** ponytail is how to write less code in any language, and a user who wants it can
  install it. kama's own idioms already live in `AGENTS.md` and *coming-from-other-languages*.

**This repo: developing kama with the same tools.**
- Enable the plugin for this repo's sessions in `.claude/settings.json`: `extraKnownMarketplaces` names the repo
  itself, and `enabledPlugins` turns it on.
- The server and the skill's `print` resolve to `out/<os>-<arch>/kama` through a launcher, which `tools/kama-bin.sh`
  already makes one line. Never the `./kama` symlink, which a container build repoints to a Linux binary. On Windows
  the launcher runs a snapshot copy, because a running executable is locked (docs/platforms/windows.md).
- ⚠️ Measure first: `tests/` holds about 2,500 fixtures that no manifest owns, and the server analyzes those as one
  program up to its 500-file cap.
- Move the procedures that live only in assistant memory into the repo. The file-triggered ones fit a
  `paths:`-scoped skill under `.claude/skills/`: an edit to `src/kama.y` means four artifacts and a pins commit. The
  rest belong in AGENTS.md.

**Decisions owed** (the recommendation first in each):
1. **Claude Code's channel:** the `kama` plugin with `kama lsp` and the skill (rec.) · a hook · an MCP server.
2. **The skill's text:** printed by the installed compiler at load (rec.) · a copy generated per release.
3. **Where the plugin lives:** this repo's root marketplace (rec.) · a separate repo · a marketplace file on
   kama-lang.org. And whether to submit it to Anthropic's directory after it has run for one release.
4. **The Agent Skills path:** `--skill` also writes `.agents/skills/kama/` (rec.) · Claude only.
5. **Symbol-named `kama query` modes:** schedule with this row (rec.) · positions only.
6. **Call hierarchy:** pull KR-33's residual into this work (rec.) · leave it in KR-33.
7. **MCP:** a non-goal, as argued above (rec.) · schedule `kama mcp`, with `--instructions` printing the skill as
   gopls does.
8. **Skills shipped in packages:** a kama package carries `skills/`, and `kama agents install` gathers its
   dependencies' skills into `.agents/skills/<package>/`, as Dart does. Rec.: file it as its own row, because a
   package author's knowledge, such as how to use a vendored library safely, is exactly what an agent lacks · a
   non-goal.
9. **This repo:** dogfood the plugin against the in-tree compiler and move memory-only procedures into the repo
   (rec.) · leave it as it is.

**Size once decided: L.** The plugin and marketplace (S); `print --body`, the `.agents/skills` path and the `list`
text (S); symbol-named modes (M); call hierarchy (M); the guard (S); the dogfood launcher and its measurement (S).

- **`kama describe --json` (KR-84)** — GOALS §7's "other half" of self-description: the language surface
  itself (keywords, kinds, builtins, attributes, grammar) as data, independent of any source file, so an
  agent or an editor reads it rather than scraping KEYWORDS.md. `kama query --json` is the program half and
  ships. Unscheduled; GOALS.md names this row.

- **`kama stats <op>` — SHIPPED 2026-09-16, kept for the two things it measured.** Asked for as
  "kama diagnostics"; ⚠️ **that name was taken** — *diagnostics* means compiler errors and warnings
  everywhere in this repo, and `kama query --diagnostics` is a shipped mode. `kama stats` it is. The record
  is `kama --help` and [agents.md](agents.md) § *`kama stats`*; the guard is `tools/check-stats.sh`, whose
  every line count is verified by hand against a fixture built out of the traps.

  ⚠️ **Two things the implementation measured, both of which had been asserted wrongly first.**
  1. **A declaration's `endLine` is its SIGNATURE, not its end.** kama.ast.h says the span is "approximate
     for multi-token nodes (bison lookahead skew)", and the cost is concrete: every function ranked as ONE
     line. The body's `block` — and a type's last member — reduce after the closing brace and carry the
     real end, so the span is the furthest of the three. Anything else reading these spans wants the same
     treatment.
  2. **A string's start line was not where the lexer thought it was.** `SAVE_TOKEN_FROM_BUFFER` marked the
     range from `codeGenContext->line`, which the string-start rules never set — so it held the line of
     some EARLIER token, and every blank line between was counted as code. The string openers now mark
     their own line and each in-string newline marks its own, which is also what makes a blank line inside
     a multi-line string correctly CODE.

  Classification lives in the lexer (`kama.l` MARK_LINE -> `CompilationUnit::lineFlags`, one byte per line,
  because this is the per-token path the language server walks on every keystroke). A type counts once
  under its KIND with `generic` as a SUBSET — counting a `type value Box<T>` as both a value and a generic
  made the kind column not add up. Named constructors are method nodes carrying `isCtor`, not
  `ClassConstructorDeclarationNode`, and a `contract`'s members are methods like any other.

- **AI/agent tooling — SHIPPED.** `kama query --search NAME` / `--diagnostics` / `--json`, the
  `kama agents` command, and the `AGENTS.md` it writes into a project. Record: [agents.md](agents.md);
  guarded by `tools/check-agents.sh`. Residuals, none blocking:
  - **No call hierarchy (`callers-of`).** The type hierarchy shipped as go-to-implementation (`--impl`,
    `textDocument/implementation`, `0.9.577`): what implements a contract or one of its members.
  - **No stdin / unsaved-buffer mode.** Every query reads the file from disk, so an agent cannot ask
    about an edit it has not written out. The LSP can; the CLI deliberately cannot.
  - **A `fnptr` signature type is not in the index** (measured `0.9.463`, found beside the fixture that indexed compile-time names).
    `fnptr int32 Op(int32 x);` has no definition site: its declaration answers nothing, a use is `unresolved`
    in `--coverage`, and a label in a call through one (`g_op(x: 1)`) is indexed nowhere. A rename is
    REFUSED, not half-applied — there is no def site to offer F2 on — so this is navigation, not data loss.
  - **One full `analyze()` per invocation** — the §9 front-end cache is the fix, and a batch mode the
    cheaper rung.

- **No `scripts` table in `kama.json`.** *(Decided; not scheduled — recorded so it stops being
  re-proposed.)* npm needed one because npm had no build system. kama has `kama build` plus `select`,
  `flags` and `TARGET` entries, so a named configuration is already declarative and portable, which a
  table of shell strings is not. It would also become a second, per-project, undocumented build system
  that every consumer has to read to learn what `test` means. If tasks are ever wanted, the 2.0
  scripting runtime (§7) is the vehicle — a task written in kama, not a shell string — and that is a
  reason to spend the design budget there rather than here.

- **`kama fmt` — a native formatter, not an external tool.** *(Unscheduled.)* The language should print
  itself: one canonical form, applied by the toolchain, so a project never argues about style and a diff
  never carries noise that is not a change. Driven by the project's `kama.json` (the same manifest that
  already carries the flag universe and the toolchain pin), with a small, deliberately non-negotiable set
  of knobs — indent width, line width, brace style — rather than a style language. `kama fmt --check` is
  one more `tools/check-*.sh`, glob-enrolled automatically.

  **This entry used to be scheduled with mandatory braces, and used to argue tree-sitter was the cheap
  substrate. Both were wrong; the corrections were measured, and are recorded here so they are not
  re-derived.**

  - **It was never the migration tool.** The brace rule's entire migration was **2 sites in 1 file** —
    2,116 bodies were already braced and there were zero same-line bare bodies. Braces shipped alone.
  - **Do NOT link the vendored tree-sitter parser.** `tree-sitter-kama/src/parser.c` is a generated
    *table* — the only `ts_*` symbols it defines are `ts_lex`/`ts_lex_keywords`. The parsing engine is
    tree-sitter's **runtime library**, which this repo does not vendor (three headers only; `node_modules/`
    is gitignored). Linking it means vendoring a third-party C runtime into `src/` permanently *and*
    making the editor grammar load-bearing for the compiler. The old "the CST is already trustworthy"
    argument is true and still does not reach that conclusion.
  - **Use the compiler's own front end.** Comments die in exactly three lexer rules (`kama.l`: the
    `{reserved_preprocessor}` and `{single_line_comment}` actions, and the `IN_COMMENT` start state).
    Retaining them is a `vector<Trivia>` on `LexerInstanceData` — the same struct that already carries
    `identTokens`, an `unordered_set<std::string>` taking *one insert per identifier token on a ~14 ms
    parse*. At ~8k comments corpus-wide the cost is below measurement noise, and a `bool keepTrivia`
    gates it to the fmt path anyway. This is also the only route that keeps one parser, and it serves the
    LSP.
  - **Byte offsets are not needed** — attaching a comment requires only a *monotonic* position, and
    `(line, col)` already is one. (An earlier brief claimed the opposite and would have sent the work
    through a much larger lexer change.)
  - **The cost is the printer, not the parser.** 72 AST node types; the C emitter needed ~530 dispatch
    arms over them. `CEmitter::unparseExpr` (`kama.cemit.cpp`) is a partial precedent — it renders
    expressions back to kama text for `assert` messages — but it covers ~20 node types, is deliberately
    lossy (`return ""` on anything unhandled), and drops literal spelling (`'a'` → `97`), so it is proof
    of shape, not a foundation. Retaining raw literal spellings is a prerequisite either way.
  - **Policy calls to make against a working printer, not in the abstract.** The corpus already agrees on
    4-space indent (zero tabs), operator/comma spacing, no paren padding, no trailing commas, and ≤1
    consecutive blank line — a formatter enforcing only those is a near no-op. What it would *change* is
    the contested part: **6,090** one-line `{ … }` blocks, **1,586** one-line `fn` bodies, **3,486**
    hand-aligned lines, a de-facto line width of **110** (picking 100 rewraps ~14.5% of the corpus), and
    brace style — `lib/`, `prelude/` and `examples/` are 100% K&R while `tests/`, `bench/` and, most
    visibly, both `seed/` templates carry Allman.
  - **Free leverage:** `tools/check-treesitter.sh` already maintains a 1,000+ file corpus both parsers
    agree on — a ready-made test set for the two properties that matter, **idempotence**
    (`fmt(fmt(x)) == fmt(x)`) and **semantic preservation** (reparse, or compare emitted C).

- **C symbol naming — folded into the module-system campaign, and SHIPPED in it** (`0.9.81`–`0.9.84`).
  Both defects were downstream of a model with two ways to name a thing, which is why they were folded in
  rather than fixed where they showed. A kama identifier that is a C keyword is now REFUSED at the lexer —
  kama reserves the whole C11 + C23 set — rather than emitted raw for clang to choke on; and a generated
  `.c` is named by its module while a file-private symbol is named by its file, with units emitted in a
  canonical order, so `--keep-c` is reproducible. The campaign's design doc was deleted when it closed, per this
  file's own maintenance rule; the record is the git log, SPEC's *Modules* section, and `docs/packages.md`.

- **Devirtualize a contract-value call in DEBUG builds.** `Comparable<int32> c = l; c.compareTo(other: r);`
  costs nothing at `-O2` — clang folds the `static const` vtable pointer, devirtualizes, inlines the thunk,
  and reduces the whole call to six instructions with no call at all. At `-O0` the indirection survives, so
  a debug build pays for a fat pointer whose target the compiler knew when it wrote it one line earlier.
  kama already does the analogous analysis for inheritance — `buildVtables` keeps a whole-program override
  index so a never-overridden slot lowers to a direct call ([kama.cemit.cpp](../src/kama.cemit.cpp), guarded by
  `tools/check-ecs-zero-dispatch.sh`). The contract-value case needs less: a local "this fat pointer's
  `vtbl` was assigned a known constant and never reassigned" check. Low priority — release builds are
  already optimal, and this only buys debug-build speed.

- **Build configuration + cross-compilation — residuals.** The target/build-type/output selection model is
  done ([targets.md](targets.md), [SPEC.md](SPEC.md)). What is left:
  - **⚠️ No CPU-tuning knob.** kama passes **no** `-march`/`-mcpu`/`-mtune` anywhere, so every build targets
    the architecture's *generic baseline*. That is the right default (portable binaries — and it is why
    `zig cc` and clang measure identical, neither tunes), but there is no first-class way to say otherwise:
    the only route today is `"cflags": ["-mcpu=…"]` on a declared `select.TARGET` entry, so **a plain
    `kama build --release` cannot tune for the host at all**. Every peer has a shorthand (Rust
    `-C target-cpu=native`, Zig `-mcpu=native`, gcc/clang `-march=native`). Likely shape: a `cpu` field on a
    target spec, plus a `native` spelling for host builds. Wants a before/after benchmark first — kama's
    emitted C is fairly generic, so the win may be small outside float/SIMD-heavy code.
  - **Per-value `BUILD_TYPE` settings** (own opt-level/LTO/strip), deliberately deferred so `kama.json` does
    not become a build-settings language; and **numeric build options surfaced as `comptime` constants**
    rather than as flag comparisons (`@compileFor` stays tagging, not logic).
- **VS Code Marketplace publish** — the `.vsix` is built and attached to releases; Marketplace publishing is
  deferred, and gates on a public release.
- **Language server (LSP) — residuals.** `kama lsp` and its eight editors are documented in
  [editors.md](editors.md). Forward work:
  - **Tree-sitter grammar + Zed extension — residuals.** `tree-sitter-kama/` is guarded by
    `tools/check-treesitter.sh`; `editor/zed/` is the Zed extension. Forward work:
    - **Flip the grammar source to the public URL** when the repo goes public — a tag `rev` +
      `https://github.com/cosmic-canopy/kama` in `editor/zed/extension.toml`, and the `git`+`subpath` form
      in the Helix snippet. Both spellings are already written out in `docs/editors.md`; this is a
      two-line change gated purely on visibility.
    - **Close the Zed loop.** The Rust component is compile-verified against `zed_extension_api` and the
      queries are checked, but `zed: install dev extension` is a GUI action and has not been run.
    - **Registry/ecosystem registrations, all gated on the repo being public:** publish to the Zed
      extension registry; nvim-treesitter `install_info` with `location = 'tree-sitter-kama'`; the GitHub
      linguist PR (`provisioning/linguist/languages.yml.snippet` still points at the TextMate grammar);
      and upstreaming the Helix `[[language]]`/`[[grammar]]` entries — the same class of work as the
      `nvim-lspconfig`/`eglot-server-programs` registrations below.
  - **The fixed prelude-ANALYSIS floor per keystroke** — see *Cache the toolchain front end* in §9, which
    is the same defect measured on the build path and is where the fix belongs. M5 removed the prelude
    *parse* from every keystroke; analyzing it again on every buffer change is what remains, and it is a
    floor no file can get under. ⚠️ **Re-measure before acting on it.** The ~85 ms/keystroke figure this
    was sized against predates §9 lever 7, and `analyze` alone got 5.4× faster when the compiler started
    being built optimized; **closure pruning then took `analyze` a further 46 % on httpd** (26.5 → 14.2 ms)
    by shrinking what a keystroke has to analyze at all. Two large cuts have landed under this number
    since it was taken, so whether the floor is still worth a campaign is an open question, not a settled
    one — and note the *prelude* share is the part neither cut touches.
  - **A type argument's span runs into a NAMED size.** In `InlineArray<int32>#(LIMIT) a`, hover and
    go-to-definition on the first two letters of `LIMIT` answer `int32`; with a literal (`#(4)`) the `int32`
    span is exact (measured `0.9.463`, and so on `0.9.461`). References and rename use `LIMIT`'s own span,
    which is exact, so an edit is never affected — only what the cursor lands on.
  - **One build configuration per server process.** It is pinned by the first opened document that resolves
    a manifest, so in a monorepo whose packages declare *different* flag universes the unpinned packages get
    the pinned one's configuration. Softened, not fixed: the status bar says which is active and
    `kama.restartServer` exists. The real fix needs **per-configuration parse caches**, because
    `pruneInactiveDecls` rewrites cached units in place.
  - **Upstream editor registration** — a `kama` entry in `nvim-lspconfig`, in Helix's built-in
    `languages.toml` and in `eglot-server-programs`. Turns six pasted lines into zero for users, but these
    are PRs to *other* projects and gate on a public release.
  - **Three editor snippets are documented but unverified** — Vim (coc.nvim), Sublime Text and Kate. Each
    needs a human at a GUI; Sublime additionally needs its LSP package installed through Package Control.
- **Workspace-internal dependencies — one follow-on.** Workspaces work today ([packages.md](packages.md)).
  What is left: version reconciliation on publish — `kama publish` substituting a registry version for a
  workspace path dep.
- **The debugger shows kama, not the emitted C — SHIPPED `0.9.412`–`0.9.415`, kept for what it
  established.** Record: SPEC § *C names* (the `kama demangle` surface), [GOALS.md](GOALS.md) §
  *Production-grade build & debugging*, `editor/vscode/README.md`. Three layers, because no one of them
  can reach what the others do: `include/kama_lldb.py` renders VALUES (LLDB owns a value's children and
  summary); `editor/vscode/names.js` rewrites NAMES in the DAP traffic (locals, the call stack and watch
  come from the debug info, which no formatter touches); and `kama demangle` is what either can ask,
  because reversing a generic instance needs the resolved program.
  ⛔ **A SUBCOMMAND, not a name map** (maintainer, 2026-09-20) — a map is a record that can diverge from
  the binary being debugged, and a stale one misnames a frame SILENTLY.
  Four findings worth not rediscovering, each measured rather than assumed:
  - **An LLDB category defined `--language c` never applies.** Every provider registers, the category
    lists as enabled, and `frame variable` still prints raw structs. The category must be unscoped.
  - **A summary REPLACES a value's children** unless added with `-e`.
  - **Matching `^k_` catches only loose files.** `qualify()` has four scope shapes, and an exported
    module type (`std__collections__…`) carries no `k_` in its type name at all — only in its members.
  - **The DAP batch must be FRONT-LOADED**, which refines how this row was originally framed.
    `onDidSendMessage` is synchronous, so it cannot ask `kama demangle` anything; the one async window
    is `createDebugAdapterTracker`, which may return a Thenable.
  ⚠️ **Residual risk, and what it is measured at.** An extension may only register a
  `DebugAdapterDescriptorFactory` for a debug type IT defines, and `lldb` is CodeLLDB's — so the name
  layer is a TRACKER, which is documented to OBSERVE. It works because VS Code does not clone the
  message before the tracker sees it, which is behaviour rather than contract.
  ✅ **Verified live 2026-09-20 on VS Code 1.125.1 + CodeLLDB 1.12.3** (macOS): stopped in a `.kama`,
  the Call Stack read `probe`/`main` and Variables read `s = "hello"`, `pt = (x = 3, y = 4)`. So the
  approach is sound as shipped. If a future VS Code clones first, names revert to the C spelling — a
  degradation, not a break — and the fallback is a descriptor-factory PROXY in front of CodeLLDB, which
  means owning the adapter process and is why it was not the first choice.
  ⚠️ `tools/check-extension-names.sh` cannot see that regression: it asserts the rewriting RULES, not
  that VS Code honours them. Only a live session can, so re-run the manual check when the editor
  updates.
  ⚠️ It also turned up a defect underneath it — a macOS parallel debug build emitted no `.dSYM`, so its
  Mach-O debug map pointed at deleted objects and the binary could not be debugged AT ALL. Fixed
  `0.9.414`; `tools/check-debug-info.sh` drives both link arms. The Windows box has no `lldb` and cannot
  gate any of this.
- **Browser-debug ergonomics** — richer wasm source maps / a no-extension flow.
- **Package manager (ecosystem foundation).** A first-class dependency manager + registry so libraries distribute
  without vendoring — the point at which cross-package conformance coherence (SPEC § *`type adapter`*) becomes load-bearing.
  User docs (including the registry protocol a host must serve): [packages.md](packages.md). What remains is
  hosted-services and ops work:
  - **Official vs community packages — DECIDED and SHIPPED (2026-09-06).** The `@kama` scope is the mark
    and the channel (`packages.md` § Scopes says so); `@kama`/`@std` get reserved the day M3.3's host
    exists. **`@kama/sodium` shipped** — libsodium 1.0.20 vendored through
    `csources`/`cincludes`, six modules, proven native (debug/release), wasm and through a file-registry
    publish→install round trip. What it forced in-tree: `kama seed --license`, the `cincludes` key,
    the move-only propagation fix, `csources` as gnu11, `std::digest`; what it rowed: the four rows above
    NOW and the member-visibility question (a non-goal since `0.9.646`, SPEC § *Contracts*). Its AGENTS.md § "This package" is the first draft of
    the library-kind guidance addendum.

      **Decided direction:** follow where the ecosystem landed rather than per-developer signing keys.
      Go ships no package signatures at all and leans on the `sum.golang.org` transparency log; PyPI
      *removed* PGP in 2023 (almost nobody verified) and replaced it with OIDC Trusted Publishing +
      attestations; npm did the same via sigstore provenance; crates.io ships checksums only. So:
      **(a)** near-term, an allowed-signers set — real `ssh-keygen -Y verify` against a configured trust
      set, plus closing the warm-store and git-dep gaps; **(b)** then CI/OIDC provenance recorded in a
      transparency log, at which point verification becomes mandatory. Both gate on a live registry, since
      mandatory verification is meaningless before one exists.
  - **Where the official registry keeps its bytes — DECIDED 2026-09-27.** The index (`<pkg>/index.json`) lives
    in `cosmic-canopy/kama-registry` and deploys to Pages, where every change is a reviewed commit; the tarballs
    live in the R2 bucket `kama-registry-tarballs` behind `dl.kama-lang.org` (`provisioning/pages/main.tf`),
    with an indefinite bucket lock, so write-once is a property of the storage. The first version shipped with
    its tarball in git, which does not scale: a permanent version grows every clone forever, and Pages refuses
    any file over 25 MiB. A `_redirects` rule sends each tarball path to the bucket — after a rule that keeps
    `index.json` on Pages, since a redirect beats a static file (measured) — so index entries stay relative and
    a lockfile never records the bucket's host. **R2 over Backblaze B2**, the maintainer's call on these
    numbers (both vendors' pages, 2026-09-27): past the shared 10 GB free tier B2 stores for $6.95/TB against
    R2's $15/TB, and its egress is free through Cloudflare; R2 egress is free unconditionally, it sits in the
    same account, token and OpenTofu state as everything else, and its bucket lock is native. At today's size
    both cost nothing. Revisit if the registry reaches terabytes (engine-track asset packages, say): the
    redirect makes the move one line.
  - **Secret scanning by content, registry-side.** `kama publish` and the registry's `tools/check.py` both
    refuse secret-shaped file NAMES; a key pasted into `config.json` passes both. A content scanner
    (gitleaks-style) in the registry's CI is the second layer, and host-side it covers every compiler.
- **Longer-term — a "node.js-class" application framework in kama.** A fast, low-overhead server/app framework
  (HTTP already dogfooded via `examples/httpd`), aiming to beat the Node/Deno overhead profile on the no-GC/AOT
  (or VM-scripted) runtime — the flagship *application* of the language + package manager + scripting tiers
  together. See [WEB_FRAMEWORK_READINESS.md](WEB_FRAMEWORK_READINESS.md). Aspirational, post-ecosystem.

### Publish from Perforce and other VCSs (KR-101)

The publish seam's second implementation. `kama publish` asks source control four questions (`vcsSnapshot` and
`vcsRead` in `src/kama.driver.cpp`; the rule is [packages.md](packages.md) § *Publishing*): which files are
versioned under the package directory, is the working copy exactly that revision, what is the revision, and what
bytes did it record for each file. Perforce answers them with `p4 have` over the package path; `p4 opened`, plus
`p4 status` for edits made without opening the file; the have-changelist (recorded as `"revision": "p4:<n>"`);
and `p4 print -k` for the depot bytes. The bytes must be the depot's for the reason git's are the committed
ones: a client's `LineEnd` rewrites line endings in the workspace, and `+k` filetypes expand keywords there, so
the workspace is different bytes on different machines. Perforce has its own `.p4ignore`, so "an ignored secret
never ships" carries over, and `publish.exclude` and the secret-name check sit above the seam unchanged.
Mercurial (`hg files` / `hg status` / `hg cat`) and Subversion (`svn ls -R` / `svn status` / `svn cat`) fit the
same shape. Perforce comes first because it is the game-studio default, and studios keep packages as
subdirectories of one large depot — which is why the seam scopes the file list to the package directory. Not
buildable blind: it needs a Perforce server to test against.

<a id="s10-ext-old-prefix"></a>

### Retire the extension's paths for older compilers (KR-305)

Kama 0.9.818 moved a file's private names in C from `k_F<stem>__` to `kF_<stem>__`. The extension's demangler and its symbol scan read one spelling at a time, and the extension updates by itself where a
compiler does not, so extension 0.9.8 showed `Fapp__probe` for a program built by the released compiler and 0.9.7 shows `kF_app::probe` for one built by a newer. 0.9.9 reads both, by the maintainer's
ruling (2026-11-03): for now, and not to stay.

**The trigger: the second compiler release that writes `kF_`.** By then a project that has moved has had a release to move from, and one pinned to a compiler before 0.9.818 sees `Fapp__probe` again, in the debugger
alone: it is a cosmetic cost, on a pre-1.0 compiler, and it is what retiring it means. The work is `names.js`'s regex, `extension.js`'s scan, the three assertions in `check-extension-names`, and an extension
version bump. **`v0.9.841` (2026-11-04) is the first release that writes `kF_`, so the next compiler release is the trigger.**

**`nm`, added 2026-12-06 under the same rule.** `0.9.1075` gave every program whose `main` is kama's a build mark,
and gave `kama demangle` a `--table` of every name the program emits (SPEC.md § *C names*). Extension 0.9.14 gates
a session on the mark and takes its names from the table, so it needs no tool. Before that, it read the binary
through `nm`, which Windows has none of, which an MSVC image cannot answer, and which lists no types.

Two fallbacks keep a pinned compiler's sessions as they were:
- a binary with no mark is gated by `nm`, as before;
- a compiler that refuses `--table` gets its list from `nm`.

They come out at the second compiler release from `0.9.1075` on. The work is `symbolNames` and `demangleAll` in
`extension.js` and the tracker's `nm` branch, the fallback's grep in `check-extension-names`, and an extension
version bump.

<a id="s10-api-reference"></a>

### An API reference for a package (KR-268)

Filed 2026-10-30. A package cannot generate its API reference: `kama query --symbols`/`--type` report neither a
declaration's doc comment nor whether it is exported, and `kama doc` is an unknown subcommand. Rust has `rustdoc` and
docs.rs, Go `go doc` and pkg.go.dev, Zig `-femit-docs`. **Recommended:** the two fields in `kama query`'s JSON first,
since it answers from what the compiler resolved and a renderer outside the compiler then gets them right; then a
`kama doc` renderer, whose shape, and whether the registry hosts its output, wants its own brief. Beside KR-40.
Whether a symbol is exported shipped in `0.9.897` (`exported` on every query result); the doc comment stays here.
