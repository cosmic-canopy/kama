# kama for AI agents

kama ships the thing only kama can provide: **its own facts, verified**. `kama query` answers from
what the compiler resolved, so an agent gets a checked answer instead of a plausible one — and it
needs no editor, no language-server handshake and no second process.

This page is the reference. The short version an agent actually reads is `AGENTS.md`, which
`kama agents install` writes into your project.

## Install it into a project

A new project can have it from the start — `kama seed --agents` (or `--claude` / `--all-tools` /
`--skill`) runs exactly the command below once the manifest is written. For an existing project:

```sh
kama agents install kama.json             # write AGENTS.md — read natively by most agent tools
kama agents install kama.json --claude    # ...and a CLAUDE.md that imports it
kama agents install kama.json --all-tools # ...and a pointer file for every tool that reads neither
kama agents list                          # which tools are covered, and what each one gets
kama agents print                         # the content on stdout, to paste or pipe anywhere
kama agents print --package               # the package half, for a library that will be published
```

The content lives in **`AGENTS.md`, once**. Every other file is a pointer, never a copy, so there is
one thing to edit and nothing to keep in sync. `AGENTS.md` is an
[open cross-tool standard](https://agents.md) that most coding agents read natively; `kama agents
list` shows the ones kama knows and which of them need a pointer file.

A project whose manifest says `"kind": "library"` also gets **`AGENTS.package.md`** beside it — the half
only a package that will be published needs: the `"kama"` floor, `tests/` as one program, vendoring a C
library with a pinned script, the C seam, publishing. It is keyed on the manifest, not a flag, so a
re-install with `--force` writes it again without being told; an executable project never gets it.
`AGENTS.md` points at it under *Where the truth is*.

Nothing is overwritten without `--force`. If you already have an `AGENTS.md`, use
`kama agents print` and merge by hand.

## `kama query` — the verified-facts interface

```
kama query [<kama.json>|<kama_workspace.json>] <file> <mode>... [--json]
```

**Coordinates are 1-based LINE and 0-based COLUMN.** The two halves differ, so do not assume. On
line 6 of a file where `Point` begins at the 12th character, the column is `11`.

**Ask everything you want about a file in one invocation.** Modes are repeatable and freely
combinable, answered in the order given, from a single analysis — see [Cost](#cost) for why that
matters far more than it looks.

**The SCOPE is an operand, not a flag.** A leading `kama.json` widens the scope from the file's import
closure to every `.kama` that project claims, and switches paths to absolute; `kama_workspace.json`
widens it to every project in the workspace, which no flag could express. Without one, only the named
file and its closure are in scope.

**`--modules a,b` narrows a project's scope to some of its modules**, as `kama.json` names them (`.` is the
root module). They are analyzed with what they import, not every file the project owns, so a generator
asking about its simulation modules does not pay for the app's root, which imports the most; and the
answers still name each type by its full path (`game::sim::Spin`), which a bare file's query cannot.
The `<file>` must be in one of them.

### `--search NAME` — find a symbol by name

The one mode that takes a **name** rather than a cursor, which usually makes it the way in. Matching
is case-insensitive on a substring.

```console
$ kama query kama.json src/app.kama --search Widget
/abs/src/widget.kama:12:11 value Widget
/abs/src/widget.kama:15:16 ctor Widget.of
/abs/src/widget.kama:22:10 function defaultWidget
```

An empty name lists every symbol in scope. A miss prints `no symbols`. Results never include `std`
or a dependency — only code the package owns — unless you ask for them with `--deps`.

**`--deps` widens `--search` to what the package imports**: every file of each module its own code imports, from a
dependency or from `std`, whether the program uses the name or not. So one query finds a dependency's type where a
query rooted at that dependency's own manifest would need a second whole check. The package's own results come
first, and under `--json` every result names its `package` and `module` (`"package":"std","module":"std::time"`). A
module the package does not import is not searched, and `--modules` still leaves the package's other modules out.
`--deps` analyzes those modules whole, so a query takes longer: seconds, not a fraction of one, for a package that
imports `std::collections`, most of it spent analyzing `SortedMap` (KR-448).

```console
$ kama query kama.json src/app.kama --search Point --deps
/abs/.kama/deps/geo/src/geo.kama:2:11 value Point
/abs/.kama/deps/geo/src/geo.kama:4:16 ctor Point.of
```

### `--symbols` — one file's outline

```console
$ kama query tests/query/shapes.kama --symbols
6:11 value Point
7:17 field x
8:17 field y
8:34 ctor Point.at
11:14 resource Widget
12:10 field origin
13:16 ctor Widget.make
14:20 method Widget.originX
17:9 function midpoint
24:9 function main
```

A kind names what the declaration is. Beside the types, members and functions above: `static` is a module
`static` (mutable, so never a `constant`), `constant` is every `comptime` constant — module, type
(`Palette::K`) and enum — and an `extern const`, and `comptime-fn` is a `comptime fn` at either scope, which
runs only at compile time (a run-time call to one is refused). Compile-time code is indexed like run-time code:
a name in a `comptime fn` body or a compile-time initializer answers `--def` and `--refs`, including in a
branch the compiler never evaluates.

### `--complete L:C` — candidates, with real signatures

The highest-value mode for an agent, because the `detail` column is the **actual signature
including parameter names** — the thing a model most often invents. A `key=value` header describes
the cursor's lexical context, then one tab-separated `kind⇥label⇥detail` row per candidate.

```console
$ kama query tests/query/shapes.kama --complete 24:5
trigger=bare recv= callee= prefix=in active=-1 filled=
function	main	fn uint8 main()
function	midpoint	fn Point midpoint(a: Point, b: Point)
```

### `--type` / `--def` / `--refs` / `--impl` / `--sighelp`

```console
$ kama query tests/query/shapes.kama --type 6:11
value Point: type value Point

$ kama query tests/query/shapes.kama --refs 6:11
tests/query/shapes.kama:6:11
tests/query/shapes.kama:12:4
tests/query/shapes.kama:13:21
…                                  (ten in all — every spelling of `Point`, declaration included)

$ kama query tests/query/shapes.kama --sighelp 18:26
sig=Point.at(x: int32, y: int32) -> Point active=1
```

A parameter's passing mode is part of the signature everywhere one is shown: `--sighelp`, `--complete`'s `detail`
and an argument label's, so the label says whether the argument is written `written: ref a`. On a function, method
or constructor, at its declaration or at any use, `--type` adds the declaration as written, and `--symbols --json`
and `--search --json` carry it apart for a tool to read: `signature`, `returns`, and `params`, each with its `name`,
`type`, `mode`, `const` and `hardware`. `mode` is how the argument passes: `value`, `ref` or `out`. `const` and
`hardware` are the parameter's qualifiers, kept apart from the mode as the grammar writes them apart, so a
`const ref Shot read` reads `"mode":"ref","const":true`. A `const` parameter taken by value is still read-only to the
callee: a contract taken that way is a borrow of the caller's object, and `const` is what keeps the callee from writing
it (`"mode":"value","const":true`). Each type comes twice: `type` as the source spells it
(`Duration`) and `path` as the declaration it resolved to (`std::time::Duration`, or a module's own
`app::geo::Duration`), type arguments included (`std::collections::DynamicArray<app::geo::Spin>`); a return's is
`returnsPath`. A primitive and a type parameter keep their spelling. A `path` begins with the package's identity, its
full `name` (`@probe/lib::geo::Point`), which is unique across the graph and which no `import` spells: the answer's
`imports` (under `--json`, below) gives the name each package imports it by. Every symbol carries `exported`: whether its
module's `export` list names it, or, for a member, its type and the member's own visibility. A constructor the type
elected reads as written, `default ctor make()`, which is the one `T.default()` runs.

```console
$ kama query tests/query/modes.kama --sighelp 10:8
sig=hit(written: ref Shot, read: const ref Shot, copied: Shot) -> void active=0

$ kama query tests/query/modes.kama --type 4:8
function hit: fn void hit(ref Shot written, const ref Shot read, Shot copied)
```

A field answers the way a parameter does. `--type` reads `field head: Ref head`, and `--symbols --json` and
`--search --json` give its `signature`, `type` and `path`; an enum case's payload field (`Hit(float32 damage)`) does
too. A field that a `@generate`d serialization reads also carries `wire`, which is how a backend addresses it, read
off the derive itself so that the defaults come applied:
- `name` is the property's own unless `@field(name:)` renames it.
- `id` is the field's declaration index unless `@field(id:)` sets it. The index counts `@skip`ped and `@deprecated`
  fields, and on a type that extends another it runs along the chain from the root.
- `default` and `deprecated` are the `@field(default)` and `@deprecated` marks.

A `@skip`ped field reads `"wire":{"skip":true}`, and a field that no serialization derive reads has no `wire`:

```console
$ kama query tests/query/fields.kama --search head --json
… "kind":"field","name":"head","container":"Looker","exported":true,"signature":"Ref head","type":"Ref","path":"Ref",
  "wire":{"name":"wire","id":0,"default":false,"deprecated":false}}]}
```

A parameter and a local name their type in the same way, at the declaration and at every use, with the words
written before it: `param into: ref Looker into`, `local seed: const int32 seed`, and `local r: const ref Ref r` for
a `foreach` binding. A `match` binding takes its payload field's type, so `case Some(value: got)` over an
`Optional<Ref>` reads `local got: Ref got`. In a generic body the answer is the generic's own spelling,
`param x: T x`, not one instance's. The editor's hover shows the same text:

```console
$ kama query tests/query/fields.kama --type 79:4
param into: ref Looker into
```

A constant answers its `type` and `path` too, and its `value`, which is the value the build bakes. A program's compile-time
facts can then be read without running any of it. Each kind of value is shown this way:

| Constant | `value` |
|---|---|
| a `bool` | a JSON boolean |
| a `string` | a JSON string; the `signature` spells it as a kama literal (`comptime string FORMAT = "glTF"`) |
| an integer | a JSON number, or a string when it is past ±2^53, so that no digit is lost |
| a float | a JSON number in its shortest exact spelling (a `float32`'s as a `float32`); NaN and the infinities are `"nan"`, `"inf"` and `"-inf"` |
| a case of a plain enum | its name, as a string |
| a fixed array | a JSON array |
| a value type | an object keyed by field name |
| a case with a payload | an object with its `case` and fields |
| a null pointer | `null` |
| an `fnptr` | the function's name |

The `signature` ends with `= value` for anything that is not an aggregate. A `static` answers its type and no
value, since its value changes at run time. An `extern const` also has no value, because its value is the header's.
A contract's required constant (`comptime string extension;`) answers its type and no value, since each implementer
states its own; `--impl` lists them, and a read through a bound (`T::extension`) goes to the requirement.
A generic type's constant that reads its type parameters has no single value, so it has none either:

```console
$ kama query tests/query/constants.kama --type 6:15
constant COUNT: comptime int32 COUNT = 2

$ kama query tests/query/constants.kama --search TWO --json
… "kind":"constant","name":"TWO","exported":true,"signature":"comptime Pick TWO","type":"Pick","path":"Pick",
  "value":{"case":"Two","a":3,"b":4}}, …
```

`this` answers for the type around it. `--type` reads the receiver as the member receives it: `this: P` in a
method, a constructor or a destructor, `this: const P` in a `const fn`, and `this: Shared<N>` in a `shared fn`, where
`this` is the handle. A generic type's reads as written (`this: Box<T>`), and an adapter's member reads its target.
`--def` lands on the type's declaration, and `--refs` lists the type's references. `this` is a keyword, so a rename
is refused on it, and it is not one of the type's references:

```console
$ kama query tests/query/receivers.kama --type 13:50
this: const Shared<N>
```

`--refs` lists the symbol's own uses. On a contract member that is the declaration and every call that reaches
it through the contract — through a fat pointer or a generic's bound — and not the members implementing it, which
`--impl` lists (it answers for a contract too: the types implementing it, an enum or a `type adapter` block
included). Inside a generic, a type parameter and a `comptime` parameter are declarations like any other: `--def`
on a `T` lands on `<T: Shape>`, `--refs` stays inside that generic, and `--type` reads `type-param T: Shape`.

```console
$ kama query tests/query/coverage/dispatch.kama --impl 10:43
tests/query/coverage/dispatch.kama:15:20
tests/query/coverage/dispatch.kama:20:20
```

A symbol's `kind` is what the declaration is, generic or not: `value`, `resource`, `view`, `enum`, `contract`,
`adapter` (a `type adapter` block), `function`, `method`, and so on. A generic one also has `typeParams`, each with
its `name`, its `bounds` and, if it has them, a `default` and `pinned` (a contract's `T is This`), and
`comptimeParams`, each a `name` and a `type`. Its `signature` is its head as written, on a type too:

```console
$ kama query tests/contract_for_clause.kama --type 35:9
function sizeOf: fn int32 sizeOf<T: Sized>(T x)
```

Every type, enum and adapter block carries `implements`: each contract it satisfies, as kama's bound check decides
it. That covers a contract it declares, one a declared contract refines, a `@generate`d one, and one an adapter block
confers. Each comes as a `path`, and a conformance that only some instances have carries the condition as `when`:

```console
$ kama query tests/conditional_copyable.kama --search Cell --json
{"schema":3,"mode":"search","file":"tests/conditional_copyable.kama","query":"Cell","results":[
  {"line":4,"column":14,"uri":"tests/conditional_copyable.kama","kind":"resource","name":"Cell","exported":false,
   "signature":"type resource Cell<T> implements Copyable<This>(bare: give) when [T: Copyable<T>]",
   "typeParams":[{"name":"T","bounds":[]}],
   "implements":[{"path":"Copyable<Cell<T>>","when":[{"type":"T","bounds":["Copyable<T>"]}]}]}, …]}
```

A `@generate` on a generic type holds for an instance when every field that names a parameter conforms, so its
`when` names those fields' types. `--impl` at a contract answers from the same list as `implements`, so the two
always agree. An instance (`Cell<int32>`) has no entry of its own: its answer is the template's `implements`, read
through its `when` conditions. An adapter block over one instance, such as `type adapter <DynamicArray<uint8>>`, is
listed on that block's entry.

### `--diagnostics` — structured, on stdout

The same list `kama check` prints, but on stdout and **without a pass/fail exit** — `query` reports,
`check` judges. It sees exactly what analysis sees, which is not everything; read the next section.

### `--coverage` — what the index knows about every identifier

One line per identifier the *source* spells, in source order, so a name the index never learned
shows up as `-` rather than waiting to be noticed.

```console
$ kama query tests/query/shapes.kama --coverage
6:5 value -
6:11 Point decl:value
7:17 x decl:field
```

### `--json`

One envelope for every mode, so a caller can dispatch on `mode` and read `results` without a
per-mode parser. `schema` is a version you can pin.

```console
$ kama query kama.json src/app.kama --search Widget --json
{"schema":3,"mode":"search","file":"/abs/src/app.kama","query":"Widget",
 "imports":{"app":{"app":"app","std":"std"}},"results":[
  {"line":12,"column":11,"uri":"/abs/src/widget.kama","kind":"value","name":"Widget","exported":true,
   "signature":"type value Widget","implements":[],"package":"app","module":"app"}]}
```

`imports` is how code is written from a `path`. It has an entry for the queried file's package and for every package
the results' paths, `package` and `module` name. Each entry maps every package that package's files can import to
the name they import it by. That name is the key in its manifest's `dependencies`, which for a scoped package not
renamed is its last segment. A package imports itself by its own last segment, and imports `std` as `std`. To write
an `import` in a package, replace the identity at the head of a `path` with that package's name for it. A program that
keys `@probe/lib` as `plib` reads `"app2":{"@probe/lib":"plib","app2":"app2","std":"std"}`, so
`@probe/lib::geo::Point` is written `plib::geo::Point` there. An identity missing from a package's entry cannot be
imported there: a dependency's dependency is not the program's. A diagnostic names a type by its identity too.

A new field is added without bumping `schema`. `exported`, `path` and `returnsPath` arrived that way in `0.9.897`,
a `--search` result's `package` and `module` in `0.9.1032`, `imports` in `0.9.1109`, a field's `signature`, `type`, `path` and `wire` in `0.9.1136`, and a constant's `value` in `0.9.1230`. A field whose meaning changes bumps it. `schema` 2
(`0.9.1086`) is that kind of change: a generic's `kind` became what it is, so `generic-type` and `generic-fn` are
retired, and a `view` and an adapter block stopped reading as `value` and `class`. The same version added
`typeParams`, `comptimeParams`, `implements` and a type's `signature`. `schema` 3 (`0.9.1101`) changed a parameter's
`mode` to say only how it passes. `const ref` is retired as a mode and reads `"mode":"ref","const":true`. A `const`
parameter taken by value now says so, where it used to read as a plain `value`. A `hardware` parameter says so too.

A miss is `"results":[]` — never one of the text form's magic strings (`no definition`, `no type`,
`no references`, `no signature`, `no symbols`, `no diagnostics`). `check --json` adds `ok` and keeps
its exit code, so a wrapper testing `$?` keeps working.

The text forms are deliberately left as they are: four shapes, each suited to its own question when
a human greps it. `--json` is the one format for machines; there is no plan to harmonize the text.

### Many questions, one analysis

Every mode above is repeatable and combinable. Ask them together and they are answered from **one**
analysis, in argv order — each answer preceded by a `## <question>` line:

```console
$ kama query src/app.kama --def 24:9 --type 24:9 --refs 24:9
## --def 24:9
src/widget.kama:12:11
## --type 24:9
value Widget: type value Widget
## --refs 24:9
src/app.kama:24:9
src/widget.kama:12:11
```

Under `--json` the batch is the same envelope one level up, and each record carries an `ask` echo so
you can pair answers to questions without relying on order:

```console
$ kama query src/app.kama --def 24:9 --symbols --json
{"schema":3,"mode":"batch","file":"src/app.kama","results":[
  {"schema":3,"mode":"def","file":"src/app.kama","ask":"--def 24:9","results":[…]},
  {"schema":3,"mode":"symbols","file":"src/app.kama","ask":"--symbols","results":[…]}]}
```

**A single question is unchanged** — no `## ` line, no `ask`, the flat per-mode envelope — so
existing scripts keep working. A malformed `L:C` anywhere in the list is rejected before *any* answer
is printed (exit 2, empty stdout): a partial batch that exits nonzero is worse than no batch.

## `kama check` type-checks by KIND and by WIDTH

This is the sharpest edge in the toolchain for an agent, so it is stated plainly:

| | catches |
|---|---|
| `kama check` | name resolution, unknown functions/methods/types, named-argument mismatches, ownership/move analysis, serde marks, **and a type mismatch by kind** |
| `kama build` | all of the above, plus whatever the C compiler still catches — but only for the ONE configuration it is building |

`kama check` is also the only command that reaches code your build's flags leave out: it covers every
`@compileFor` and file gate in your own files, adding configurations until each has been active once, and
tags a diagnostic from another configuration with the flags that reproduce it — `[--target WASM]`. Pass
any configuration flag to check exactly that one instead. See SPEC *Conditional compilation*.

A **kind** is one of four families: a number, a `bool`, a `string`, or a value of some declared type (named by
its type in the message: an `Optional<int32>`, a `Result<string, …>`, with how to take the value out). Crossing between
two of them is rejected by `kama check`, in kama's own words, against your `.kama` line:

```
error: a local is declared `int32`, so it cannot be initialized with a `string` — a number was expected
```

It reaches **every place a value crosses into a destination of a stated type** — an initializer, an
assignment, a `return`, a `match` arm, a call argument, an enum payload — and the value can be any
expression: a call result, an element, a cast, a comparison, a ternary. Where kama is not certain of a
type it says nothing rather than guessing, so a green `check` is not a proof the program has no type
error; it is a proof that none of the ones kama can see are there.

**Width is checked at those same places**, because **kama has no implicit numeric conversion** — the
Rust/Swift/Go rule. `int8 a = big;` is an error and wants `cast<int8>(big)`:

```
error: a local is declared `int8`, so it cannot be initialized with an `int32` — kama has no implicit
numeric conversion. Convert it explicitly: `cast<int8>(…)`
```

It is not only narrowing. **Every** crossing is a conversion and every one wants a `cast`: widening
(`int64 a = someInt32`), a signedness flip (`uint8 a = someInt8`), int/float in both directions, and
anything involving `usize`/`isize`. If two types differ, the conversion is written down.

**`isize` is the size type** — every `length()`/`count()`/index is one, on `string`/`View`/`Fixed` and every
collection. `usize` is for the C ABI only (`sizeof`, allocation, `extern fn`). Declare loop counters `isize`
and the casts disappear. Bare `int`/`uint`/`double`/`float` are not kama types.

**And the cast itself is checked at runtime.** `cast<T>` preserves the *value*, so one that does not fit
`T` **traps** — in every build, the way an out-of-range `float → int` already did. The escapes say which
meaning was intended: **`truncate<T>(x)`** keeps the low bits (wrapping, for a checksum or a wire byte),
and **`try cast<T>(x)`** yields `Optional<T>` for a value that came from outside the program, where a bad
value is bad input rather than a bug. An agent's failure mode here is reaching for `truncate` to quiet an
unexpected trap; the trap usually means the destination is too narrow.

It also applies **between an operator's two operands**, which is where an LLM writing kama is most
likely to trip: `int32 + uint8` does not compile, and neither does `i < n` with an `int32` counter
against a `usize` length — the single commonest shape to get wrong. Write `cast<usize>(i) < n`.
Comparisons are included on purpose: C answers `-1 < 1u32` with *false*, and a rule that covered
assignments but not comparisons would leave the sharpest edge in place.

What is **not** a conversion, and needs no cast:

| | |
|---|---|
| a literal, typed by its destination | `int8 a = 100;` · `float32 f = 3;` · `uint8 b = 255;` |
| arithmetic over literals — still the literal | `int8 a = 2 + 3;` |
| arithmetic on one type, which yields that type | `uint8 c = a + b;` on two `uint8`s |
| a shift, which takes its type from the left operand | `int64 x = y << someInt32;` |

A **named** constant is not a literal: `comptime int32 N = 5;` states a type, so `int8 x = N;` wants a
cast. And a constant that does not fit its destination is rejected for that instead — `int8 a = 300;`
and `cast<int8>(300)` are errors, not 44.

Where kama is not certain of a type it still says nothing, so the same caveat applies as for kinds: a
green `check` proves none of the errors kama can see are there, not that there are none. The places it
is deliberately silent are a type parameter, a comptime parameter, a `foreach` binding, a `borrow`
alias, an `extern fn` result, and arithmetic mixing two types.

Both halves are pinned by `tools/check-query.sh` **and** `tools/check-agents.sh`, so neither can rot.
That mechanism has now fired twice as designed: those guards once asserted that a KIND mismatch was
missed, and failed the day it started being caught; they then asserted a WIDTH mismatch was missed, and
failed the day *that* started being caught — which is what forced this section to be rewritten rather
than left stale.

## `kama stats` — what the project IS, in numbers

`kama query` answers about one file; `kama stats` answers about the whole project, from the same
analysis. It takes the operand rule `build`/`check` use (a `kama.json` is the project, `.kama` files are
just those) and prints a human table, or `--json` for a machine:

```sh
kama stats kama.json          # the report
kama stats kama.json --json   # {schema,mode,file,lines,types,functions,generics,ffi,gates,modules,largest,errors}
```

Reach for it before reading a codebase you do not know, and instead of `wc -l`/`cloc` — the numbers come
from the compiler, so they are exact where a text tool guesses (a `//` inside a string is not a comment, a
blank line inside a multi-line string is code) and include facts no text tool has at all:

| it reports | why it matters |
|---|---|
| lines: total / code / comment / blank | classified by the LEXER, per file and per module |
| types per kind, functions per kind, constants, fields | `value`/`resource`/`contract`/`enum`, free/method/`ctor`/dtor/operator |
| generic **templates vs instantiations** | how many monomorphs the program actually produced — nowhere in the source text |
| the unsafe + FFI surface | `unsafe fn` count, `extern` headers/fns in, `expose fn` out (that list *is* the ABI) |
| gates | `@compileFor` sites, how many configurations cover them, and what is out of THIS build |
| per-module lines + **export counts** | which module is quietly becoming the API |
| the largest declarations | where the weight is, by real line span |

## `kama demangle` — reading a name that came out of the C

kama lowers to C, and the C preprocessor is not scoped, so every name kama owns reaches C in a prefixed
register: `k_` for the ones you wrote, `kama_` for the compiler's own ([SPEC.md](SPEC.md) § *C names*). A
generic type additionally carries its arguments mangled into the name. None of that is meant to reach you
— a diagnostic, a hover and a `kama query` answer all show the name as written — but three things read it
straight out of the binary and cannot: **a debugger**, a **C compiler's own error output** (`--keep-c`),
and anything reading a crash log or an `objdump`.

```sh
kama demangle app.kama -- kF_app__Pair__kama_of__int32__kama_end__make     # -> Pair<int32>::make
kama demangle app.kama < names.txt                     # a line in, a line out, until EOF
```

Names are rewritten **in place**, so a whole line survives its surroundings —
`int32_t kF_app__Pair__kama_of__int32__kama_end__sum(kF_app__Pair__kama_of__int32__kama_end* self)` comes back as
`int32_t Pair<int32>::sum(Pair<int32>* self)`. Paste the compiler error, not just the identifier.

It takes the operands `check` takes, because **it is not a lexical rule**: rendering
`std__collections__DynamicArray__kama_of__int32__kama_and__kama__GlobalAllocator__kama_end` back to `DynamicArray<int32>` — argument
spellings restored, the allocator left at its default dropped — needs the resolved program, so it runs the
same analysis. That is also why it reads a **batch** over stdin: the analysis is paid once per process and
each answer after it is a lookup, which is what lets one process serve a whole debug session. Give it the
same file set the binary was built from; it answers for the program it analyzed, so a name from some other
program comes back as much-demangled-as-it-can-be rather than wrong.

## Cost

Every invocation re-parses and re-analyzes the prelude and every imported `std::` module, so there
is a fixed floor per process — on an Apple-silicon Mac at `0.9.419`, about 0.03 s for a file with no
imports and 0.07 s for one importing from `std::collections`, `std::fmt` and `std::math`, whether or
not a symbol from them is used.

**Answering a question off the built index costs well under a millisecond against that floor**, so the
cost of a query is essentially the cost of *starting* one. Ask everything about a file in a single
invocation rather than shelling out per identifier: three questions in one process cost the same as one,
while the same three as separate processes cost three floors, and the gap widens linearly with every
question you add.
(The floor itself is tracked in [ROADMAP_DETAIL.md](ROADMAP_DETAIL.md) §9 — the fix is a cached front end.)

## Why not the LSP?

`kama lsp` is a full JSON-RPC 2.0 language server ([editors.md](editors.md)) and the right choice
for an editor. For an agent it is the wrong shape: a stdio handshake, a lifecycle to manage, and a
long-lived process. `kama query` is one process, as many questions as you have, structured output —
and it is answered by the same index the server uses, so the two cannot disagree.
