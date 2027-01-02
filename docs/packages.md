# Packages & projects — a quickstart

Single-file programs need no ceremony — `kama build hello.kama -o hello && ./hello`. Once a
program spans several files or pulls in a dependency, a **project** gives you a manifest, a
reproducible lockfile, and a one-step `kama run`.

A project is just a directory with a `kama.json` manifest. Nothing is global: dependencies
resolve *into the project* (`.kama/`), the lockfile pins them, and builds are a pure read of
that resolved view — they never reach the network.

## A minimal project

`kama seed` writes one, so the manifest below is something to read rather than something to type:

```sh
kama seed myapp            # prompts, with a sensible default on every answer
kama seed myapp --yes      # take every default; also what a script or CI gets
```

It asks for a name, a version, and a **kind** — `executable`, `library`, `app` or `monorepo` — then writes the
manifest, a starter source file, a `.gitignore`, and a README stub. Prompting happens only when it has a
terminal to prompt on; a pipe, a script or a CI runner behaves as `--yes`, so `kama seed` never hangs a
build. Every answer also has a flag (`--name`, `--version`, `--kind`, `--id`, `--members`), `--agents` adds
the [AI-agent guidance](agents.md) — and for `--kind library` the package half of it, `AGENTS.package.md`
(publishing, vendoring, its tests) — and `--license` writes the license and records it in the
manifest — the bundle a package publishes with: `mit` writes `LICENSE` and `"license": "MIT"`, `apache-2.0`
writes `LICENSE` and `"license": "Apache-2.0"`, and `mit-or-apache` — kama's own license, and the usual
choice for a kama package — writes `LICENSE-MIT` + `LICENSE-APACHE` and `"license": "MIT OR Apache-2.0"`. A
license is a flag and never a prompt, because it is a decision the author brings, and those three are the
bodies `seed` can write: any other value is refused by name. An MIT license names its copyright holder: `--holder
"<name>"`, else git's `user.name` (the name the commits will carry), and with neither `seed` refuses rather than
guess. A directory named `kama-<name>` — the repository convention every `@kama/*` package follows — seeds the
package `<name>`. It refuses to touch a directory that already has a `kama.json`, and if any other file it would
write already exists it writes **nothing** rather than half a project.

What `--kind executable` produces:

```
myapp/
  kama.json
  src/app.kama
  .gitignore
  README.md
```

`kama.json`:

```json
{
  "name": "myapp",
  "version": "0.1.0",
  "kind": "executable",
  "entry": "src/app.kama",
  "modules": {
    ".": { "visibility": "internal" }
  }
}
```

```kama
// src/app.kama
fn uint8 main() {
    return 0;
}
```

**`entry`, not `main`** — the key names the file holding the project's `main`, which is
Cargo's `[[bin]] path`. npm's `main` means the opposite thing: the entry point *importers* get. kama
expresses that with `source` and `export` instead, so the two never share a name. Spelling it `main`
is an error that says so.

There is no `source` key here because it defaults to `"src"`, which is where the seed put the files.

Build and run it in one step. **Name the project** — the operand is what picks what gets built:

```sh
cd myapp
kama run kama.json       # builds the project and runs it; the program's exit code is forwarded
```

`kama run` is `kama build` plus a launch, as `cargo run` is. It builds the project where `kama build` does, into
`out/<triple>/<debug|release>/` and its object cache, so a run after a run or a build recompiles only what changed. Only
what it launches is its own: the executable, linked into a directory of its own in the temp directory and removed when
the program ends, since a running executable cannot be replaced on Windows. On Linux and macOS a SIGTERM sent to
`kama run`, as a supervisor or `docker stop` sends one, is passed to the program, whose own end is then the run's. Two kamas building one project at once
take turns; the second says it is waiting and then finds the cache warm. `--no-cache` builds wholly in the temp
directory and writes nothing into the project, and a loose file (`kama run hello.kama`) always builds that way: one
file is not a project and has no `out/`. It runs on this machine; for an app built for
Android, on a device over adb ([targets.md § Android apps](targets.md#android-apps)); and for `--target WASM`, in a
browser, with `--headless` for tests and CI ([targets.md § `kama run` in a browser](targets.md#kama-run-in-a-browser)); and
for a target with a `packager`, as its platform package runs it ([targets.md § `packager`](targets.md#a-platforms-packaging-and-run--packager)).
A bare-metal target emits a freestanding object, with nothing to run; use `kama build --target …` for it. It runs only
an executable or an app: a library project, or an `OUTPUT` of `STATIC`, `SHARED`, `OBJECT` or `AAB`, is refused before
anything builds.

### Naming what to build — the operand is the mode

There are three ways to name a compilation, and **the operand's basename picks between them**:

| you write | you get |
|---|---|
| `kama build a.kama src/b.kama` | **loose** — just those files. No manifest is read at all. |
| `kama build kama.json` · `kama build libs/core/kama.json` | **project** — its `source` files, its dependencies, its flag universe, its `out/` root |
| `kama build kama_workspace.json` | **workspace** — every member, each built on its own |

Operands are either N `.kama` files **or** exactly one manifest, so "these files, and also that
project" is not so much rejected as unspellable. No `./` is needed anywhere: naming the file is what
matters, not qualifying it.

The rule that matters most is the first one. A loose build applies **no** manifest — not the one in the
directory above it, not the one in your shell's working directory. Before this, `kama build src/app.kama`
inside a project walked up, found the manifest and silently applied it, so there was no way to say "just
these files" and no way to tell which of the three you were getting. Commands that act *on* a project —
`pkg install`, `publish`, `toolchain pin`, `agents install` — name one for the same reason: the current
directory should not decide which manifest gets rewritten.

The one exception is `kama query`, and it is a different shape of command rather than a carve-out. A
query is *target-addressed*: it asks one question about one file, and the manifest says how far to look.

```sh
kama query kama.json src/app.kama --refs 12:11             # every use in this project
kama query kama_workspace.json libs/core/src/a.kama --refs 12:11   # ...and across every member
```

`kama lsp` is the other place discovery survives, and inherently: an editor hands the server a buffer
and a folder, never a command line.

### The kinds, and the workspace above them

A project **states its kind** in the manifest — it is a library or an executable, and nothing infers
that from the other keys. A third kind, `app`, is an executable the OS launches rather than a shell: on Android
`kama build` makes it an APK, and on a target with no app format it builds as an executable. It carries an `app`
block with the identity a store knows it by, whose `id` has no default, so `kama seed --kind app` asks for it, or takes
`--id`, and refuses without one; [targets.md § Android apps](targets.md#android-apps) has its keys. The fourth, `tests`, holds
[tests](#tests--kama-test) and no program. A monorepo root is **not a project at all**: it aggregates members and has no
sources, module tree or artifact of its own, so it has no `kama.json`, and its own file is a different
one.

| `--kind` | writes | on disk |
|---|---|---|
| `executable` | `kama.json` with `kind` + `entry` | `src/app.kama` with `fn uint8 main()` |
| `library` | `kama.json` with `kind` + a `modules` map | `src/<name>.kama` with an `export { … };` |
| `app` | `kama.json` with `kind`, `entry` and `app` (`id`, `android.targetSdk`) | `src/app.kama` with an `App` that `main` runs on `std::app` |
| `monorepo` | `kama_workspace.json` | one seeded library per `--members` name |

A monorepo takes the member names from you rather than inventing a directory convention:

```sh
kama seed acme --kind monorepo --members engine,server
```
`acme/kama_workspace.json`, which lists the members and nothing else:

```json
{
  "projects": {
    "engine": { "optional": false },
    "server": { "optional": false }
  }
}
```

Note what is *not* there: **no name and no version**. A **project** is the smallest sharable unit, so it
has both; a workspace is only a collection organizing a workflow, with nothing to name or to version. So
`--name` and `--version` are refused with `--kind monorepo` rather than quietly dropped.

Each member is seeded as a library, because that is what most members are; promoting one to an
executable is adding `entry` and a `main`. A member that imports a sibling still declares it as a path
dependency — see [Members are self-contained](#members-are-self-contained--declare-what-you-import).

A **project's name has to be a legal kama identifier**, of either kind, because the name is the
project's root module. `kama seed --kind library --name my-lib` is refused and says to use
`my_lib`: `import my-lib::{ … }` does not parse, so that package could never be imported by anyone —
and an executable is not the softer case it looks like, since its own symbols are qualified by the
same name. Some names are **reserved**: `std` and `core` (the bundled libraries), `global` (the floor's
retired qualifier), and — because a project's name heads every C name its modules emit (`<project>__…`,
[SPEC.md](SPEC.md) *C names*) — `k`, `kama`, and any name starting `k_` or `kama_`, whose prefix would open
one of kama's own C registers. For the same reason a name holds no `__` (kama joins C names with it, and no
`import` could spell `a__b` anyway), neither starts nor ends with `_` (project `geo_`'s module `x` and project
`geo`'s module `_x` would both be `geo___x` in C), and is not `k` plus an uppercase letter alone or before `_`
(`kF_app`), the prefixes kama builds; a module segment and a scope are held to all three. A **scope** is a legal identifier too, so
`@my-org/geo` is refused and `@my_org/geo` is not. A monorepo directory may be called anything: it has no
name in any file.
The same rule holds wherever a name is read — a project's `name`, `kama seed`, and every **dependency key**
(by its import name, so `"@x/core"` is refused too): a dependency named `core` would install and then never be
reached, since `import core::v` resolves to the floor. Only the compiler's own two manifests, `lib/kama.json`
(`std`) and `lib/core/kama.json` (`core`), are exempt, recognized by their path under the stdlib the compiler
resolves — so another compiler's checkout of kama's own `lib/` reads as a project claiming those names. And a
dependency's key **is** the package's own `name` unless `package` says otherwise ([§ A dependency's local
name](#a-dependencys-local-name--package)), because the package is what a build finds it by: `"shapes":
{ "path": "../geo" }` over a package named `geo` is refused at `kama pkg install`, naming both and offering
`"shapes": { "package": "geo", … }`.

## Build output — `out`

Everything a build generates goes under one root, so ignoring it is one line rather than a hunt:

```
myapp/out/aarch64-macos-none/debug/myapp
myapp/out/aarch64-macos-none/release/myapp
myapp/out/wasm32-emscripten-none/debug/myapp.html
```

The root defaults to `out` and the `"out"` key moves it. It is scoped by **target triple** and by
**build type** because those vary independently, and a collision between them is silent — you would get
yesterday's binary and no diagnostic. `-o` still overrides everything.

**The artifact is named for the project** — the manifest's `name` (a `@scope/` prefix stripped, so it is
filename-safe), or `entry`'s stem for a manifest with no name. Until 0.9.127 it took the stem of the
alphabetically *first source file*, so `name` and `entry` were both ignored: a project named `tests` with
`entry: src/main.kama` built a binary called `engine_test`, and adding a source that sorted earlier
silently **renamed the shipped executable**. A static library is `lib<name>.a` by the same rule, or `<name>.lib` on the
MSVC ABI.

A loose `.kama` file with **no manifest** is unchanged: `kama build hello.kama` still writes `./hello`
beside it. `out/` is a project's concept, and one file is not a project — and with no manifest to name
it, the file's own stem is the honest answer.

**A path dependency's view link is relative.** `.kama/deps/<name>` (a scoped package one level down,
`.kama/deps/@acme/geo`) points at `../../../<dir>` rather than
an absolute path, so **one resolved tree is valid under every mount point at once** — the same checkout
served from a host and a container, a second worktree, CI with a different root. An absolute link dangles
on the first move, and the error it produces blames the manifest (`declares no dependency named …`),
which is the wrong place to look. Re-running `kama pkg install` per environment is not an alternative:
each run overwrites the other's links. The content-addressed store (`~/.kama/store`) stays absolute — it
is machine-global and does not travel with the tree.

**A `path` is relative to the manifest that declares it, or absolute.** `{ "path": "/work/geo" }` names the
directory as written; it was once joined onto the project's own directory and never found. An absolute path
ties a manifest to one machine, which is why its natural home is a `kama.local.json` override, and a `path`
dependency of either spelling is refused at publish (see *Publishing*).

## Telling the tooling what your project contains — `source`

This key exists to replace an inference with a declaration. Editor tooling (the language server) has to
know which files make up your project before it can safely do a project-wide operation like renaming a
symbol across files. Without a manifest it has to infer — "every `.kama` under here" — and an inference
can be wrong, so it is **capped at 500 files**; past that, cross-file rename refuses rather than answer
from a set it doesn't trust. A manifest removes the guess, and with it the cap.

**`source`** — the one directory holding this project's `.kama` files, relative to the manifest,
searched recursively. It defaults to `"src"`, so most projects never write it:

```json
{
  "name": "myapp",
  "version": "0.1.0",
  "kind": "executable",
  "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } }
}
```

Now `examples/`, `tests/` and scratch files beside them are not part of the project, so a rename can
never reach into them and a same-named type over there can never be confused with yours.

**Every `.kama` under the root is compiled, whatever the import graph** — which is what lets the manifest
alone prove there is no unreachable module. A file that must not be built for some target says so **in
the file**, with a gate on its first line:

```kama
file @compileFor(!ARCH_WASM32);     // src/audio_native.kama is not part of a wasm build
```

There is deliberately no per-target `modules` or `source` key to exclude it from here: that would state
the platform split a second time, in a different file from the code it is about, and the two would drift.
See [SPEC.md](SPEC.md) *Conditional compilation* for the rules.

**Nor is there a per-target `dependencies` key**, for the same reason: a target arm holding one is refused
as an unknown key. A dependency is listed once, at the top level, and the file that imports it carries the
gate. A dependency no compiled file imports is not built, so a Linux-only package in a Windows build costs
its fetch and nothing else. A package some machines cannot fetch at all, a console's SDK under NDA, belongs
to a project of its own: one executable per platform, each depending on the shared code, since a workspace
member resolves only its own dependencies. Cargo, SwiftPM and pip state the split in the manifest and again
in the code; Go, like kama, states it once, in the code.

`source` is also what **importers** resolve through: a package's files are found under its source root
and nowhere else. Files sitting beside `src/` rather than inside it belong to no project — which is the
point, and the reason a package whose sources are in the wrong place fails to import rather than
quietly working.

It is **one** directory, not a list. Two roots would let `src/shapes/` and `gen/shapes/` silently be one
module with nothing in the model able to say which of them a name came from. It must also name a real
**subdirectory**: `"."` is refused, because it would put the manifest itself, `.kama/deps`, `out/` and
any vendored dependency *inside* the source root — and a project may not contain another project's
`kama.json` under its `source`. Keeping the source root one level down makes all of those structurally
outside it, with no exceptions to remember.

## Naming what you publish — `modules`

**Required, and non-empty.** A module is a **folder**, and `modules` is what gives a folder a name: a
nested map mirroring the tree under `source`, where a module's name is the chain of keys read down to it,
rooted at the project's `name`. Nothing in a source file says which module it is in — the file's location
does, and this map is where that location becomes an API.

```json
"modules": {
  ".":           { "visibility": "internal" },
  "collections": { "visibility": "public",
                   "modules": { "detail": { "visibility": ["collections"] } } },
  "oddly-named": { "visibility": "public", "name": "tidy" }
}
```

| key | folder | module |
|---|---|---|
| `"."` | `src/*.kama` | `myapp` |
| `"collections"` | `src/collections/` | `myapp::collections` |
| `"detail"`, inside it | `src/collections/detail/` | `myapp::collections::detail` |
| `"oddly-named"` | `src/oddly-named/` | `myapp::tidy` |

`kama.json` is JSON, so it holds no comments: a `//` in it is refused, naming its line.

- **`"."` is the project root** — the files directly under `source`. A project whose sources are all at
  the root still writes it, and that is the smallest legal map.
- **A folder with no entry is not a module**, and its files are not homeless either: they belong to the
  nearest listed folder above them. So nothing joins your API by accident, and adding a subdirectory is
  not automatically a published name.
- **The map is NESTED, never flat with `a/b` keys.** In a flat map, composition would be *inferred* from
  which other entries happen to exist — adding an unrelated `"collections"` entry would silently rename
  `collections/detail`'s public API. Nesting writes composition down instead.
- **`name` overrides one segment**, which is the escape for a folder whose name is not a legal kama
  identifier (`my-lib`) or simply is not the API word you want. A `::`-joined `name` is an error: that
  would smuggle hierarchy past the nesting.
- **`visibility` is required on every node**, including one whose folder holds no `.kama` files yet —
  making it conditional on file presence would mean *adding a source file invalidates the manifest*. The
  four forms are a list of modules, `"children"`, `"internal"`, or `"public"`.
- **`importsOnly` restricts what a module imports**, the importer's half of an edge, as `dependencies` is
  a package's. It is optional: a module that writes none imports whatever `visibility` lets it. One that
  writes it imports only the modules listed: its own package's spelled as a `visibility` list spells them
  (`"."` for the root), and every other module — std's, `core`'s, a dependency's — spelled as an `import`
  spells it (`"std::math"`, `"core"`, `"core::env"`, a dependency by its local name). `[]` imports nothing at
  all. A listed module admits its own symbols, not its children's, and a child module is held only by its
  own list. An import must pass both halves, and the error names the one that refused and the entry to add:

  ```json
  "audio":  { "visibility": "public", "importsOnly": ["frame", "world", "core"] },
  "render": { "visibility": "public", "importsOnly": ["frame", "world", "std::math"] },
  "sim":    { "visibility": "public", "importsOnly": ["world", "std::math"] }
  ```

  A game still imports `audio`, `render` and `sim`, which are `public`; `render` may not import `audio`; and
  `sim`, the simulation a replay must reproduce, reads no clock (`std::time`), file, socket or environment
  (`core::env`), and does not even print. A module whose code must be deterministic, OS-free (shared with an
  `EMBEDDED` build) or sandboxed says so here, and the compiler holds it in every build.

`kama seed` writes the root entry for you, so most projects start from a working example rather than a
blank key.

### Where the FFI goes — a `native` module, by convention

An `extern` is a file-private declaration like any other, keeping its literal C spelling: a file names an
extern it **declares**, or one it **imports** from a file that `export`s it. Every declaration of one C
symbol in the program must agree ([SPEC](SPEC.md#ffi--calling-c-)), so repeating
`extern fn UnsafePtr malloc(usize n);` in each file that calls `malloc` stays correct — and a C struct the
FFI module binds (`type extern value`) can be exported with it rather than re-declared by every user.

Calling an exported `extern fn` still requires an `unsafe fn` in the importing file. To offer a **safe**
surface, **wrap the extern in an ordinary `fn` and export that** — it is free: `--release` folds the
program into a single translation unit, so a pass-through wrapper compiles to the same instructions as
calling the extern directly.

The convention is to put those together in **one `native` module per project**, at the source root:

```
src/
  native/
    libc.kama      ← the externs, plus the wrappers that publish them
    curl.kama
  net/client.kama  ← import { myproj::native::alloc };
```
```json
"modules": { ".":      { "visibility": "public" },
             "native": { "visibility": "internal" },
             "net":    { "visibility": "public" } }
```
```kama
// src/native/libc.kama
export { alloc, release };
extern "<stdlib.h>";
extern fn UnsafePtr malloc(usize n);      // file-private: an extern never leaves its file
extern fn void free(UnsafePtr p);
unsafe fn UnsafePtr alloc(usize n) { return malloc(n: n); }
unsafe fn void release(UnsafePtr p) { free(p: p); }
```

`native` is **not a keyword and not a reserved name** — the compiler knows nothing about it. It is an
ordinary `modules` entry with ordinary `visibility`, and the value is entirely that "what does this program
call out to?" has one directory as its answer. Nothing requires it: a single-file program with no manifest
declares its externs inline, which is what most of this repo's own fixtures do.

## Composing projects — `kama_workspace.json`

A **workspace** is the scope above a project: a monorepo root, declaring the projects it composes. It is
a **separate file**, and everything about it follows from one invariant —

> **A project never reads its workspace file for anything that affects compilation.**

which is what keeps every member *extractable*: it must build identically whether or not its siblings
are checked out. The workspace file is for tooling — the language server's rename scope, and
`kama pkg install` across the repo — and never for what the compiler emits.

The one exception is machine-local: a gitignored
[`kama_workspace.local.json`](#local-overrides--kamalocaljson) beside it points the members' views at local
copies of their packages. The invariant protects the committed file, and an override reaches no lock, no CI
run and no published package, so a member still builds the same from a clean checkout.

`acme/kama_workspace.json`:

```json
{
  "projects": {
    "libs/*":        { "optional": false },
    "tools/codegen": { "optional": true  }
  }
}
```

The glob `libs/*` must match at least one project; `tools/codegen` is optional, so when it is absent it contributes
nothing.

```
acme/
  kama_workspace.json      <- libs/* and tools/codegen
  libs/
    core/kama.json         <- source: src/ (the default)
    ui/kama.json           <- source: src/ (the default)
  tools/codegen/kama.json
  scratch/notes.kama       <- claimed by nobody: never indexed
```

A member is any directory holding its own `kama.json`. A trailing `/*` expands to every immediate
subdirectory that has one. (The key is *not* called `packages`: `kama.lock` already uses that word for
resolved dependencies, and the distinction is the useful one — **packages are what you consume, projects
are what you compose**. For the same reason, name the directory something like `libs/` rather than
`packages/`.)

Editing a file in `libs/core` makes the whole workspace the rename scope, so renaming a type there
correctly updates `libs/ui`.

**Every entry states `optional`.** There is no default and no bare `{}`, because a project is the
smallest shippable unit and a checkout is routinely *partial* — submodules, role-scoped trees, a subtree
externals are not given. Which members may be absent is the first thing a reader of this file wants to
know, so it is spelled at every entry rather than inferred from silence:

- `"optional": false` and the directory is not there → an **error naming the path**.
- `"optional": false` on a **glob** that matches nothing → an error too. That is the question `optional`
  asks of a glob: `libz/*` expanding to zero directories is the same class of typo as a missing project.
- `"optional": true` → absent is fine; it simply contributes nothing.

**Neither workspaces nor projects nest.** There is one of these files per repository, and depth is
spelled with a deeper glob (`"group/libs/*"`) rather than a second file. A `kama.json` beside a
`kama_workspace.json` is an error for the same reason: a workspace root is not a project.

The only other key is **`dependencies`** — build-time tooling, built for the *host* rather than for the
target you are cross-compiling to, which is why it lives here rather than in a project. There is no
`name`, no `version` and no `toolchain`: a workspace is not a project, and which compiler builds a member
is settled by that member's own manifest.

### The manifest is checked, not skimmed

An **unknown key is an error**. `"sourses": ["src"]` used to be accepted and silently ignored, which
made a typo indistinguishable from a key that does nothing — and the manifest is where a project's
public surface is about to be declared, so a swallowed key would mean a swallowed decision. Every
command that reads the manifest at all validates the whole file, so the typo is caught by whichever one
you happen to run.

That holds inside an entry too. A `flags` entry is an object whose keys are `default`, a boolean, and `implies`, a list
of the manifest's other flags that it turns on (`"GZIP": { "implies": ["DEFLATE", "CRC32"] }`; SPEC, *Flags*):
`"DEFLATE": { "defualt": true }`, `"DEFLATE": { "default": "yes" }` and `"DEFLATE": true` are each refused, naming
the flag, and so is an `implies` naming anything but another of its flags. Until `0.9.941` each was read as a declared
flag that is off, with no word. `implies` is new in `0.9.1088`, so a published package using it needs
`"kama": ">=0.9.1088"`.

A library's `flags` and `select` groups are its consumers' too. Each name joins the build's one flag universe at the
library's own `default`, so a consumer's `--define` reaches it; only the program sets one (its `kama.json`, its
`kama.local.json`, its command line); and a name two dependencies declare must be declared by the program as well,
which says the two mean the same thing by it. A library's `implies` hold in its consumer's build whoever turns the flag
on, since they are what its own code needs. Each package's own gates may name only what its own manifest declares,
so a library checks alike on its own and inside its consumer. SPEC has the rules
([conditional compilation](SPEC.md#conditional-compilation--compileforflag-)).

The same applies to values with a closed set: `"kind": "libary"` is refused by name rather than being
read as "not an executable" — and to the workspace file, which has its own closed set: `"name"` there is
refused rather than ignored, because a workspace does not have one.

One refusal reads differently: a manifest written for a **newer** compiler. When its `kama` range excludes
the compiler reading it, the error says to update first and names what it could not read second — see
[What compiler a package needs](#what-compiler-a-package-needs--kama).

### Members are self-contained — declare what you import

A member should be **extractable**: liftable out of the monorepo to stand alone. That requires it to
declare every dependency it *imports*, not merely to be built alongside one that does. So a member
declares its siblings the same way it declares anything else — as a path dependency:

`libs/net/kama.json`, where `net` imports `config` and so declares it:

```json
{
  "name": "net",
  "version": "0.1.0",
  "kind": "library",
  "modules": { ".": { "visibility": "public" } },
  "dependencies": { "config": { "path": "../config" } }
}
```

Path dependencies are otherwise top-level-only, because a *fetched* package cannot reference a local path
reproducibly. Between two members of one `kama_workspace.json` that objection does not apply — the
workspace carries them both — so a path dependency there is permitted, and one pointing outside the
workspace is still refused.

The workspace that permits it is the one holding the package that **declares** the dependency, which need
not be the project you are building. A game in its own repository can path-depend on `../engine-repo/gfx`,
and `gfx`'s own `{ "path": "../engine" }` comes with it, as long as `engine-repo/kama_workspace.json` lists
both. A fetched package's path dependency is refused wherever it is: the store carries only the package.

Each package's imports are checked against **its own** manifest. If `libs/net` imports `config` while only
`apps/server` declares it, the build **fails** and names the line to add:

```
kama: error: libs/net/net.kama imports module 'config', but its own package
  (libs/net/kama.json) does not declare it — only apps/server/kama.json does, so
  this package will not build on its own.
kama: note: add to libs/net/kama.json: "dependencies": { "config": { "path": "../config" } }
```

An import that *nothing* declares is also an error, and it names the line to add when the package is in a folder of the
project: a package kept at `./geo` is a dependency like any other, `"geo": { "path": "./geo" }`. <!-- xfail: import_undeclared_folder -->
What a declared import reads is the package kama.json names, whatever folder of the same name the project also has. <!-- test: dep_beside_same_name -->
A single-package project never meets either rule: an import of its own modules needs no declaration.

**A package importing its own modules is exempt**, and that exemption is what makes a multi-module
library usable. A library's files reach across its own modules by spelling its own package name —
`lib/src/b/b.kama` importing `lib::a::av` — and no `dependencies` entry ever contains the package itself,
so the rule above would demand a line nobody can write. It only ever bit when the library was *consumed*,
because that is when its sources arrive through the dependency view rather than through the file's own
directory; standalone it built fine. So a multi-module library shipped, and then failed the first time
anything depended on it, with a diagnostic whose premise the previous command had disproved. Fixed in
0.9.126; the guard is `tools/check-packages.sh`, which also asserts that the free-ride rule still fires
for anyone *else's* undeclared package.

Your **editor** is not held to it. `kama lsp` (and the `kama query` CLI that mirrors it) reports the same
thing but keeps analyzing — refusing would strip cross-module hover and go-to-definition over a manifest
problem, when the code itself is fine and resolves.

The property is mechanically checkable, and worth wiring into CI: install and build each member from its
own directory, with no ancestor manifest in play.

```sh
for m in libs/config libs/net apps/server; do
    kama pkg install "$m/kama.json" && kama check "$m/kama.json" || exit 1
done
```

That `kama check` is also each member's portability gate: with no configuration flag it covers every
`@compileFor` and file gate the member contains, so a wasm-only or Windows-only file is analyzed even on
a Linux runner (SPEC *Conditional compilation*). Nothing cross-compiles — it is kama's own analysis.


## Adding a dependency

Dependencies come from a local path, a git repo, or a tarball URL. Add one with `kama pkg
add` (which edits `kama.json` and installs), or write it into the manifest by hand:

```sh
kama pkg add kama.json geo --git https://example.com/geo.git --rev v1.0.0
kama pkg add kama.json mathx --url https://example.com/mathx-1.2.0.tar.gz
kama pkg add kama.json utils --path ../utils        # a sibling checkout
```

`kama.json`:

```json
{
  "name": "myapp",
  "version": "0.1.0",
  "kind": "executable",
  "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": {
    "geo":   { "git": "https://example.com/geo.git", "rev": "v1.0.0" },
    "mathx": { "url": "https://example.com/mathx-1.2.0.tar.gz" },
    "utils": { "path": "../utils" }
  }
}
```

A dependency entry is closed, like every object in the manifest: it takes `package`, `path`, `git`, `url`, `rev`,
`integrity`, `version`, `registry` — each a string — `compileFor`, a gate on the build it belongs to
(`"compileFor": ["!ARCH_WASM32"]` for a native library a wasm build must not compile; docs/targets.md says how
it is judged), and `programHeaders`, your file for each header the package's C takes from you
([targets.md](targets.md#programheaders--a-header-a-package-takes-from-the-program)). Anything else is refused by name.

Import a dependency by its package name; the build only lets you import what the manifest
declares (an undeclared import is a hard error — no phantom dependencies):

```kama fragment
import { geo::area };
```

A dependency also brings its **build settings** with it: a package that needs `-lm`, or a `-D` its own
C expects, declares that once in its own manifest and every consumer gets it. What it can and cannot
contribute — and the order the lists compose in — is
[What a dependency contributes](targets.md#what-a-dependency-contributes).

Install resolves the whole dependency graph (transitively) and writes the lockfile:

```sh
kama pkg install kama.json   # materializes .kama/deps + kama.lock
kama run kama.json           # build + run against the resolved view
```

Other manifest surgery: `kama pkg remove kama.json <name>` drops a dependency; `kama pkg update kama.json
[<pkg>]` re-resolves pins (e.g. advances a branch) and rewrites the lock without touching
the manifest.

### Version ranges (git tags)

A git dependency can pin a **version range** instead of an exact `rev`. Give it a `version`
and no `rev`, and install resolves the **highest tag** that satisfies the range (tags are read
as SemVer, an optional leading `v` stripped):

```json
{
  "dependencies": {
    "geo": { "git": "https://example.com/geo.git", "version": "^1.2.0" }
  }
}
```

Supported ranges: exact `1.2.3`; caret `^1.2.3` (compatible-with — up to the next major, or the
next minor/patch for `^0.x`); tilde `~1.2.3` (up to the next minor); the comparators `>=` `>`
`<=` `<`; and `*` (any). Only `MAJOR.MINOR.PATCH` tags are candidates — pre-release/build-metadata
tags (e.g. `v1.3.0-rc1`) are ignored.

The lock pins the **concrete** version and commit the range resolved to, so builds stay
reproducible and offline — re-installing an unchanged project reuses the locked version without
contacting the remote. `kama pkg update kama.json` re-resolves and can advance to a newer satisfying tag. A
git dependency takes **either** `rev` (exact) **or** `version` (a range), never both. When two
packages request the same dependency with different ranges, the resolver intersects them and picks
the one highest version satisfying both; if no version satisfies all requestors, it's a hard error
naming both ranges.

## Registry dependencies

A **registry dependency** names just a `version` range — no `git`/`url`/`path`. It resolves through a
**registry**: a package index that lists published versions and their tarballs. With nothing configured it
resolves through the **official registry, `https://registry.kama-lang.org`** — built into the compiler, and
where `@kama/*` is served — so `"@kama/sodium": { "version": "^0.4.0" }` needs nothing else. Give a dependency
an explicit `registry` base, or configure one (see below):

```json
{
  "dependencies": {
    "geo": { "version": "^1.2.0", "registry": "file:///srv/kama-registry" }
  }
}
```

Install fetches the registry's index for `geo`, runs the same range engine as git-tag ranges over the
listed versions, picks the **highest satisfying** one, and fetches its tarball into the content-addressed
store — so a registry dep behaves exactly like a url dep once resolved, and the lock pins the concrete
version + integrity. `kama pkg add kama.json geo --version ^1.2.0 --registry <base>` writes one for you.

A registry base is transport-agnostic — `file://` (self-host / air-gap / offline testing) or `https://`.

### The registry is a static file tree

There is no registry *service* to run: a base URI plus two well-known paths, so any file host serves one
(the Go `GOPROXY` / cargo sparse-index shape). A dynamic service is optional and speaks the same protocol.

- **Index** — `<base>/<name>/index.json`, the published versions of one package:

  ```json
  { "name": "geo", "versions": [
      { "version": "1.2.0",
        "integrity": "sha256-<tarball-hash>",
        "tarball": "geo/1.2.0.tar.gz",
        "revision": "git:<commit>",
        "license": "MIT OR Apache-2.0",
        "description": "Points, polygons and areas",
        "repository": "https://github.com/you/geo",
        "keywords": ["geometry", "math"],
        "dependencies": { "mathx": { "version": "^1.0.0" } } }
  ] }
  ```

  `license`, `description`, `repository` and `keywords` are what a registry shows about the version, copied from
  its manifest ([What a registry shows](#what-a-registry-shows--description-repository-keywords)); each is
  present only when the manifest has it, and a reader that does not know one skips it.

  `revision` names the commit the tarball was built from (`kama publish` records it): check that commit out
  and you have the published source, and publishing it again — to another registry, from any machine —
  yields the same `integrity`.

- **Artifact** — whatever `tarball` points at: a gzipped tar of the package sources, the same format a
  `url` dependency takes.

- **Catalog** — `<base>/catalog.json`, every package's highest version with what a registry shows about it,
  sorted by name. It is what [searching a registry](#searching-a-registry) reads, and it is optional: a
  registry without one still installs every package by name. `kama publish` rebuilds it from all the indexes
  each time, so it never disagrees with them.

  ```json
  { "packages": [
      { "name": "geo", "version": "1.2.0", "license": "MIT OR Apache-2.0",
        "description": "Points, polygons and areas", "repository": "https://github.com/you/geo",
        "keywords": ["geometry", "math"] }
  ] }
  ```

The same tree can carry pages for people: `node tools/site/registry.mjs --registry <dir> --out <dir>` (in this
repository) copies a registry byte for byte and writes beside it a searchable list of its packages and one page
per package — install line, versions with their revisions and dates, dependencies, and the README out of the
tarball, its HTML shown and never run. That is what [registry.kama-lang.org](https://registry.kama-lang.org)
serves; the toolchain reads the same host and never sees the pages.

`tarball` is resolved **relative to `<base>`** (or absolute), so metadata and artifacts can live on
different hosts — an index on static pages, tarballs on a release host. Each version records its own
`dependencies`, so a consumer resolves the whole transitive graph from metadata without downloading
candidate tarballs.

A published `<name>@<version>` is **write-once**: its integrity is pinned forever and `kama publish`
refuses to overwrite it. That is the lockfile-drift and dependency-confusion guarantee at the source.

**A package is the unit of integrity — there are no partial downloads.** The lock pins one tree hash per
package and the store is keyed by it, so what a consumer fetches is exactly what was published, whole.
The "one large package, fetched in parts" shape other ecosystems offer is answered two ways here, neither
of which weakens that guarantee: **scoped siblings** (`@acme/geo`, `@acme/geo-extras`, `@acme/geo-cli` —
one scope, several packages, each fetched only by the projects that name it), or **several modules in one
package** — a consumer imports only the modules it names, and a build compiles only the functions its
program reaches: a file nothing imports is never read, and within a file it does read, a function no entry
point reaches is never compiled (`tools/check-function-prune.sh`). The entry points are `main`, every
`expose fn` and `@foreignEntry` body; from them a build follows every call, every function handed out as a value, and the
vtable of every type something reached converts to a contract. So the
download is the only cost the unused modules have, and a consumer's `-Wframe-larger-than` judges only code it
runs. `kama transpile` keeps every ordinary function, and the generic instances' bodies and the vtables something in it names. A package big enough for the download to matter is a
package that wants splitting by scope.

### Publishing

`kama publish` packages the current project and records it in a registry:

```sh
kama publish kama.json --registry file:///srv/kama-registry
```

`kama publish kama.json --dry-run` answers "what would ship?" first: it runs every check below and builds the
archive, then prints the files one per line and the archive's size and integrity — the integrity the real
publish will record — and writes nothing. It needs no `--registry`; given one, it also refuses a version that
is already published. It can be asked before the first commit, too: with no commit yet, or with uncommitted
changes, it lists the files git's index holds (tracked and staged), says why the tree is not publishable as it
stands, prints no integrity — there is no committed archive to hash — and exits non-zero, as publish would.

It archives **exactly the files git tracks** under the project's directory, hashes the archive, and adds a
version entry to `<registry>/<name>/index.json` alongside the tarball. **Published versions are
immutable** — re-publishing an existing version is refused; bump the `version` in `kama.json` instead.

Because a published version is permanent, what ships is decided by source control, never by what happens
to be on disk: a `.env` beside the manifest that `.gitignore` names — or that was simply never added —
cannot reach the tarball. A project may be a subdirectory of a larger repository; only the files under its
own directory ship, rooted at it, including the files of any submodule inside it. `kama.lock`,
`kama.local.json`, and `out/`, `build/` and `.kama/` never ship, even when tracked.

Publish refuses:

- a project that is **not in a git work tree** — git is the source control it reads today;
- **uncommitted changes** to tracked files, staged or not — the tarball is exactly the commit the index
  entry names, and there is no flag to publish anyway;
- a **submodule that is not checked out**, which would ship without its files;
- a file stored through a **git filter** such as Git LFS, whose committed bytes are a pointer, not the file;
- a tracked **symbolic link**: a package holds regular files only, as a Go module does. Git on Windows checks a
  link out as a text file holding its target, so a package carrying one built differently there. Commit a copy
  of what it points at, or leave it out with `publish.exclude`. `kama pkg install` refuses a url tarball or a git
  checkout that holds one the same way, by name, and never follows it (through `0.9.783` the install's tree hash
  did, so a link to a file outside the package read that file);
- a tracked file whose name **looks like a secret** — `.env` and `.env.*` (but not `.env.example`,
  `.sample`, `.template` or `.dist`), `*.pem`, `*.key`, `*.p12`, `*.pfx`, `*.jks`, `*.keystore`, the ssh
  private-key names (`id_rsa`, `id_dsa`, `id_ecdsa`, `id_ed25519`), `.netrc`, `.npmrc`, `.pypirc` and
  `kama.local.json`. The refusal says to remove it from the repository *and* rotate it, since it is already in
  the history. The official registry refuses the same names in any tarball, whichever compiler wrote it;
- a `kama.json` that git does not track;
- a **`path` dependency** in `dependencies`. A fetched package arrives without the directory it names, so no
  consumer could install the version, and a published version is permanent. Depend on the version and develop
  against the local copy with `overrides` in `kama.local.json`, which never ships — the override stands in for
  a version that is not released yet. A `path`
  **dev**-dependency is fine: nobody follows a fetched package's dev-dependencies. (Until `0.9.472` publish let
  one through and recorded it as `{}`, and the version was spent.)
- a package that **does not pass `kama check`**. A program that installs a package never analyses the functions it does not
  reach, so a broken one would first be found by whichever program calls it. The files that would ship are what is checked,
  not the folder they are in: a module file git does not track passes the project's own `kama check` and is missing from
  the package. It is checked against the dependencies as they are installed, so run `kama pkg install` first; one installed
  through an `overrides` entry is refused by name, since consumers get the released version and not the local copy;
- a manifest key **newer than the package's `kama` floor**: `publish` needs `"kama"` to start at `0.9.453` or
  later, and `description`, `repository` and `keywords` at `0.9.523` — otherwise every older compiler would
  refuse the package with only "unknown key" instead of saying an update is needed
  ([What compiler a package needs](#what-compiler-a-package-needs--kama)).

Some tracked files belong to the repository but not the package — editor and CI configuration, a notes file,
a fixture that only *looks* like a key. Leave them out with `publish.exclude`:

```json
{
  "publish": { "exclude": [".github/", ".claude/", "tools/", "NOTES.md", "tests/tls/server.key"] }
}
```

Each entry is a tracked path relative to the project root; one ending in `/` names every tracked file below
it. `publish.exclude` can only **remove** tracked files, never add an untracked one — unlike npm's
`.npmignore`, which replaces `.gitignore` and is the classic route for a `.env` onto npm. An entry that names
no tracked file is an error, so a typo cannot quietly ship what it meant to leave out, and the secret check
runs on what remains, so an excluded fixture key does not stop the publish.

The archive holds the **committed** bytes — read out of git, not off disk — so the same commit gives the
same tarball, byte for byte, on every machine: a Windows checkout with `core.autocrlf` has CRLF on disk and
still ships the LF that was committed. kama writes the archive itself (tar headers with a fixed owner, time
and modes; the files in path order; deflate and gzip written from RFC 1951/1952) rather than handing it to
the system `tar` and `gzip`, whose output differs between machines. That is what makes `revision` below a
claim anyone can check, and lets a mirror hold the same integrity as the registry it copies.

### What a registry shows — `description`, `repository`, `keywords`

Three optional keys say what a package is, for a registry's pages and its search. Nothing that builds reads
them; `kama publish` copies them, with `license`, into the version's index entry and the registry's catalog.

```json
{
  "name": "@acme/geo",
  "version": "1.2.0",
  "kama": ">=0.9.523",
  "license": "MIT OR Apache-2.0",
  "description": "Points, polygons and areas",
  "repository": "https://github.com/acme/geo",
  "keywords": ["geometry", "math"]
}
```

- `description` is one line — no line breaks or other control characters, no space at either end — of at most
  200 characters: the line a search result shows. The README is the place for the rest.
- `repository` is an `https://` URL, the link a registry page shows. Any other scheme is refused: a link a
  browser should not follow from a stranger's manifest (`javascript:`), or one most cannot (`git@…`).
- `keywords` are up to five words a search matches besides the name and description, each 1-20 characters of
  `a-z`, `0-9` and `-`, starting with a letter — one spelling each, so `SQL` and `sql` are not two keywords.

Each is checked wherever the manifest is read, so a malformed one fails the next build rather than a publish
weeks later. They are new in `0.9.523`, so a package using them sets `"kama": ">=0.9.523"`; `kama publish`
refuses one that does not.

### Searching a registry

```sh
kama pkg search postgres tls
kama pkg search geometry --registry https://kama.example.com
```

`kama pkg search` reads each `--registry`'s [catalog](#the-registry-is-a-static-file-tree) — or the built-in
registry's, with none named — and lists the packages that match **every** word, best first, one per line with
their latest version and description. A word matches a package when it appears, ignoring case, in its name, its
description or one of its keywords; the name itself ranks first, then part of the name, then a keyword, then the
description. Nothing matching exits 1, as `grep` does, so a script can tell. A registry's own search page applies
the same rule to the same file, so the two always agree.

### Scopes and the `registries` config

A package name may be **scoped** as `@scope/name`. A scoped dependency **imports under its bare last
segment** — `@acme/geo` is `import { geo::X };` in your code — unless you give it a local name (below), and the
scope selects which registry serves it. The full name is the package's **identity**: it is how the dependency
view holds it (`.kama/deps/@acme/geo`), how the lock records it, and what its C names carry
(`kS_acme__geo__…`, [SPEC.md](SPEC.md) *C names*), so two scopes' `geo` are two packages that can meet in one
program. A scope is a legal identifier for that reason (`@my_org`, never `@my-org`). **`@kama` is the official scope**: a package named `@kama/<name>` is maintained alongside the compiler
and served from the official registry, and a community package is unscoped or under its own scope; `@kama`
and `@std` are reserved the day a hosted registry exists, which refuses them from any other publisher.
`@std` is reserved for a different reason than `@kama`: **the standard library is not a package.** It
ships inside the compiler binary and is versioned with it — `kama --version` is a complete bug report, and
there is no `std` to install, pin or resolve; the scope exists only so nothing else can ever claim the
name. Bind scopes (and the default) with a top-level `registries` object:

```json
{
  "registries": {
    "default": "https://packages.example.com",
    "@acme":   "file:///srv/acme-registry"
  },
  "dependencies": {
    "@acme/geo": { "version": "^1.0.0" },
    "mathx":     { "version": "^2.0.0" }
  }
}
```

- A **scoped** name (`@acme/geo`) resolves through its bound registry; an **unscoped** name (`mathx`)
  resolves through `default`.
- A value may be an **ordered array** of bases to **layer** sources — lookup walks them in priority order
  and the first base that has a satisfying version wins (a private registry shadows a public one).
- With no `default`, the default is the built-in official registry, `https://registry.kama-lang.org`.
- `"default": false` **drops** the default entirely — the built-in one too — a fully-private / air-gapped
  setup where an unscoped name with no other source is simply unresolvable.
- Two of **one project's** dependencies cannot import under the same name — `@north/net` and `@south/net`
  would both be `net` — and neither can one under the **project's own name**, its root module. Both are
  refused where the manifest is read, naming the fix: a **local name**.

### The first-party packages — `@kama/*`

**Which home a capability gets is a ruling, made once per package.** The maintainer's rule is:
- **std**, if it belongs there: it must be general purpose and exhaustive, and it must not follow someone else's
  release cycle;
- **a first-party package**, if it stands alone: a tool, a server and a game each use it, and none needs another's
  frame loop or product;
- **otherwise it belongs to the product that needs it.** XR is an engine's, ruled 2026-11-02 (ROADMAP_DETAIL §8).

Each package below lives in its own repository under `cosmic-canopy`, with its own design, tests and gap tracker, and
is served from the official registry. A compiler or std gap one of them meets is filed in kama's ROADMAP. This table is
what kama has ruled first-party. The registry's `catalog.json` is what has been published, and at which versions.

| package | what it is | why a package, not std |
|---|---|---|
| `@kama/audio` | playback, mixing, effects and spatial sound, on the browser's Web Audio and the same API natively | an audio device, like a window, is a platform layer above std's building blocks, with a native engine of its own (ruled 2026-11-14) |
| `@kama/gdk_windows` | the PC half of the Microsoft GDK as a platform: its `GDK_WINDOWS` target, the hook that starts the game runtime around `main`, and the `makepkg` packager | a platform's SDK and tools are its vendor's, under its license and release cycle; kama names the target and provides the hooks, and the package fills them (KR-463, ruled 2026-12-09) |
| `@kama/gpu` | the safe WebGPU binding: wgpu handles as RAII resources, growing toward the whole of `webgpu.h` | no systems language ships one in std, and `webgpu.h` still breaks between releases (ruled 2026-10-16) |
| `@kama/graphics` | a lightweight 3D library on `@kama/gpu`: scenes, meshes, materials, lights, cameras and loaders | a library above a package, naming no engine concept (KR-309, ruled 2026-11-04) |
| `@kama/http` | planned (KR-173): `fetch` and `EventSource` in the browser, HTTP/1.1 natively, WebSocket | HTTP stays out of std on every target (ruled 2026-10-14) |
| `@kama/image` | image codecs for every target: decoding and encoding PNG first, then the formats renderers and tools read | std keeps the building blocks a codec needs (`deflate`, `zlib`, `crc32`), as it keeps TCP under HTTP. Go and Java ship image codecs in their standard libraries; Rust, C#, Python and Zig leave them to libraries (ruled 2026-11-14) |
| `@kama/imagediff` | image comparison on `@kama/image`'s `Image`, for golden-image tests on every target: byte for byte, and NVIDIA's FLIP, a perceptual metric, ported to kama | a library above a package, and no language's standard library ships an image metric (npm's pixelmatch, Rust's `nv-flip` and PyPI's `flip-evaluator` are libraries). Not a module of `@kama/image`, so a program that decodes a PNG carries no test metric and no FLIP notice; Filament keeps `libs/imagediff` beside `libs/image` the same way (ruled 2026-11-20) |
| `@kama/jolt` | Jolt Physics through its C API, vendored and compiled by kama for every target: rigid bodies, shapes, a character controller and queries, deterministic across platforms | a physics engine is a third party's, on its own release cycle, which std must not follow; a game, a tool and a server each use one (ruled 2026-12-10) |
| `@kama/postgres` | a PostgreSQL client: the v3 wire protocol in kama over `std::net`, TLS through `@kama/tls` | a database's protocol is not a platform's; Go's std holds only `database/sql`'s interface, and its drivers are libraries (ruled 2026-11-14) |
| `@kama/redis` | a Redis and Valkey client: RESP2 and RESP3 in kama over `std::net`, TLS through `@kama/tls` | as `@kama/postgres` (ruled 2026-11-14) |
| `@kama/sodium` | libsodium 1.0.20, vendored: authenticated encryption, signatures and key exchange, typed against misuse | ciphers carry the constant-time burden, which is libsodium's job; a declared std non-goal (SPEC, *Why a digest is in `std` when ciphers are not*) |
| `@kama/tls` | TLS 1.2 and 1.3, client and server, over any `ReliableStream`: Mbed TLS 4.1 LTS, vendored | TLS is a declared std non-goal, so a secure socket is this package or a reverse proxy (SPEC, as above) |
| `@kama/window` | a window and its events: several windows and a headless mode, one coalescing event queue, keys and text, gamepads | as `@kama/gpu`: it stands on a third-party platform layer (GLFW) with its own releases (ruled 2026-10-16) |

A new `@kama` package is added here when it is ruled, before it is published.

### A dependency's local name — `package`

A dependency's key is the name **this** project's files import it by. When that is not the package's own
bare name, `package` names the package (Cargo's spelling):

```json
"dependencies": {
  "@north/net": { "version": "^1.0.0" },
  "snet":       { "package": "@south/net", "version": "^2.0.0" }
}
```

```kama fragment
import { net::who, snet::who as southWho };
```

- The local name is this manifest's alone. Each package resolves its imports through **its own**
  dependencies, so a library deeper in the graph that imports `@south/net` as `net` keeps doing so, and a
  package's own files still name it by its bare name (`lib::a` inside `@acme/lib`, `mylib::a` in a project
  that calls it `mylib` — one module either way).
- The key with `package` is a plain identifier, since an `import` spells it. A `package` whose bare name *is*
  the key says nothing, so it is refused: write the package's name as the key. One package under two keys
  is refused too.
- An application called `net` can depend on `@north/net` as `nnet`. What stays refused across the whole
  graph is one **identity** twice: an unscoped `net` anywhere under a project named `net` would be one module
  with it. `kama pkg install` refuses that tree, and `kama build`/`kama check` refuse a view already on disk
  that holds one.
- `kama pkg add <kama.json> snet --package @south/net --version ^2.0.0` writes such an entry, `kama pkg
  update <kama.json> snet` takes the key, and a `kama.local.json` override names the package it replaces by
  its full name (`"@south/net"`), whatever a consumer calls it.
- A view laid out by a kama before 0.9.820 held a scoped package at its bare name; a build refuses it as out
  of date, and `kama pkg install` lays it out again.

Because the lock pins **content identity (the integrity), not the URL**, a scope can be **re-pointed** to a
mirror by editing `registries`: a mirror serving the same bytes re-resolves identically. A mirror serving
**different** bytes under the same `name@version` is rejected (the dependency-confusion guard).

### Integrity — what is actually guaranteed today

**Content integrity is enforced and hard-failing.** Every fetch is checked, and a mismatch stops the
install with nothing entering the store:

- a **git** dep pins the resolved `commit` and the canonical **tree hash** of its unpacked sources;
- a **url** or **registry** dep verifies the tarball's sha256 against the index's `integrity` — or records
  it trust-on-first-use when none is given, after which the lock pins it;
- the content-addressed store is **keyed by the tree hash**, so identical content from any source collapses
  to one entry and a re-install is byte-identical;
- re-resolving a locked `name@version` to *different* bytes is a hard error (the dependency-confusion
  guard), which is what makes re-pointing a scope to a mirror safe.

This is the same layer Go's `go.sum`, cargo's index hashes and npm's lockfile integrity provide, and it is
the guarantee you should rely on.

### A package's code at build time

**Installing a package runs none of its code.** `kama pkg install` fetches, verifies and lays out source, and nothing
more, so the route npm's install scripts give an attacker does not exist. A package's kama and C run where your program
runs them, inside your program.

The one exception is a platform package's **packager** ([targets.md](targets.md#a-platforms-packaging-and-run--packager)): a
kama program the package carries as source, which kama builds and runs on this machine to package an app and to start
it under `kama run`. A console's or a store's own tools must run there, so a package can supply that glue. A packager runs:

- **only when your program adopts the package's target** (`"from"`) and you build an app for it or `kama run` it. It
  never runs because the package is a dependency, and never on `kama check`, `kama query` or in the editor;
- **as the source the lock pinned**, by the tree hash above, so what runs is what you could have read.

It is not sandboxed: it runs with your rights, as Cargo's `build.rs` and Zig's `build.zig` do. kama names it, and the
package it came from, the first time it builds a packager into an output folder. Whether an adopted packager must also
be listed by its hash, as npm 12's allowlist does, is decided with the generate step of KR-338, which would run before
every build.

### Signing (optional, and not yet an identity check)

`kama publish kama.json --key <ssh-key>` signs the tarball with an SSH key (via `ssh-keygen -Y`, the same SSHSIG
mechanism `git commit -S` uses) and records the signature + signer public key in the index:

```sh
kama pkg install kama.json            # warn-only: a bad signature warns, the install proceeds
kama pkg install kama.json --verify   # a signature must be present and cryptographically valid, else it fails
```

**Be precise about what this proves.** Verification runs `ssh-keygen -Y check-novalidate`, so it confirms
only that *the signature is valid for these bytes under the key embedded in the signature itself*. There is
no allowed-signers set, so **nothing binds that key to a publisher** — a tampered package re-signed with an
attacker's key verifies. Two further limits: verification runs on a **cold fetch** only (a warm store hit is
not re-checked), and git dependencies carry no signature at all.

So today, signing is a mechanism in place ahead of its policy. **The integrity guarantees above are the ones
that carry weight.** A trust model — an allowed-signers set, then CI/OIDC provenance recorded in a
transparency log — is tracked in [ROADMAP_DETAIL.md](ROADMAP_DETAIL.md) §10, and verification becomes mandatory with it.

Verification needs `ssh-keygen` on `PATH`; where it's absent, signing and verification skip gracefully.

## Tests — `kama test`

A test is a function marked `@test`, in any file of the project ([SPEC.md](SPEC.md) *Tests* has what one may say):

```kama
fn int32 twice(int32 n) { return n + n; }

@test fn void doubles() { assert(cond: twice(n: 3) == 6, msg: ""); }
```

```console
$ kama test kama.json
FAIL  geo::area::ofAnEmptyRect (src/area/rect_test.kama:4): assertion failed: got == 1 (geo/area/rect_test.kama:7)
    it is 0
skip  geo::area::onTheGpu (src/area/rect_test.kama:10): needs a device
kama test: 2 passed, 1 failed, 1 skipped in 0.14 s
```

It builds one program of the project's tests and runs each test in a process of its own, as many at once as the computer has
cores. Nothing lists the tests, so none can be forgotten. A `.kama` file on its own works too, and a workspace runs every
member's tests, whichever of them fail. Tests that share a costly value, one made by a `@testFixture(shared: true)` function,
run in one process, in order.

| option | |
|---|---|
| `--filter <text>` | the tests whose name holds the text; `geo::area` is a module's |
| `--list` | name the tests, and run none |
| `--jobs <n>` | how many run at once; `@test(alone: true)` still runs with nothing beside it |
| `--timeout <seconds>` | how long a test may run that has no `timeout:` of its own; 60 with neither |
| `--no-skip` | a test that its `unless:` function skips is a failure, for a machine that is meant to run them all |
| `--release` | test the release build |
| `--json` | one object on standard output: `ok`, the counts, and each test's `name`, `file`, `line`, `status`, `seconds`, `why` and, for a failure, `output`. With `--list`, the tests and what each one's `@test` says. For a workspace, one line for each member |
| `-- <words>` | what `args()` holds in a test |

The status is 0 when every test passed; 1 when one failed, the filter matched none or the project has none; and 2 when the
program did not build. A sanitizer needs no option of its own: with `--cc "clang -fsanitize=address"` a report is a failed test.

**`--target WASM` runs the tests in a browser**, each in a page of its own, one after another. It is the browser `kama run`
picks, always headless, and takes the same settings ([targets.md](targets.md#kama-test-in-a-browser)). A phone and a board
have no `kama test` yet.

**Where tests go**, by what they need to reach:

- **In the file they test**, for a function that file does not export.
- **In a file of their own** that opens with `file @compileFor(KAMA_TEST);`, which puts it in no build but `kama test`'s. It
  imports what the project's other files export, `internal` modules among them, and may import a
  [dev-dependency](#dev-dependencies).
- **In a project of their own**, which sees a package as its users do:

```json
{
  "name": "geo_tests", "version": "0.1.0",
  "kind": "tests",
  "dependencies": { "geo": { "path": ".." } },
  "modules": { ".": { "visibility": "internal" } }
}
```

**A test that starts a program** gets its path from `std::test::program(name: "tool")` ([SPEC.md](SPEC.md) *Tests*). An
executable project's own program needs no listing. Any other is listed in `programs`, by its project's name and the folder of
that project, which is how a project of tests beside a tool reaches it:

```json
{
  "name": "tool_tests", "version": "0.1.0",
  "kind": "tests",
  "programs": { "tool": ".." },
  "modules": { ".": { "visibility": "internal" } }
}
```

`kama test` builds a program that some test names, and no other, as `kama build` does and into that project's own `out/`: with
the tests' `--release`, `--target`, `--cc` and `--cxx`. The project's own program takes its `--select` and `--define` too. One
that does not build ends the run with status 2.

A project of kind `tests` has no `entry` and no `main`. `kama build` and `kama run` point at `kama test`, a workspace's build
passes over it, and it cannot be published.

## Dev-dependencies

Dependencies needed only for development (test kits, fixtures, tooling) go under
`dev-dependencies`. They are **off the import path for normal builds** and only resolve/link
under `--dev` and in the project's own [tests](#tests--kama-test):

```json
{
  "dev-dependencies": {
    "testkit": { "git": "https://example.com/testkit.git", "rev": "v1.0.0" }
  }
}
```

```sh
kama pkg add --dev kama.json testkit --git https://example.com/testkit.git --rev v1.0.0
kama pkg install kama.json   # also materializes .kama/dev-deps
kama test kama.json          # dev-dependencies on the import path, for the project's tests
kama run kama.json --dev     # ...and for the program itself
kama build kama.json --dev
```

A production build that tries to import a dev-dependency fails to resolve it — the boundary
is enforced, not advisory. Dev-dependencies are also strictly non-transitive: a package you
depend on never drags *its* dev-dependencies into your build.

## Reproducibility — the lockfile and the store

- **`kama.lock`** records the exact resolved graph: each package's source, its pinned
  identity (git commit sha / tarball integrity hash), and its direct dependencies. It's
  deterministic — re-installing an unchanged project produces a byte-identical lock. Commit
  it. What a [local override](#local-overrides--kamalocaljson) brings in on one machine is not in it: that is pinned in
  `.kama/local.lock`, which nobody commits.
- Fetched packages live in a **content-addressed store** (`~/.kama/store`, overridable with
  `$KAMA_STORE`), keyed by the hash of their unpacked contents and shared across projects.
  `.kama/deps/<name>` links into the store. What a build compiled of a fetched package's C is kept there too, for your other
  projects ([targets.md](targets.md#kama-cache--rebuilds-skip-what-did-not-change)).
- Integrity is verified on fetch: git deps pin the commit and the tree hash; url and registry
  deps verify the tarball's sha256 (trust-on-first-use when no `integrity` is given, hard-fail on
  mismatch thereafter). A registry dep records the base it resolved from, but the lock pins the
  **integrity**, not the URL — so a scope can be re-pointed to a mirror without invalidating it.
- **A refused install changes nothing.** `kama pkg install` links into `.kama/deps.staging` and moves it over
  `.kama/deps` only once the whole resolution has succeeded, so a collision, a `kama` range or an unreachable
  registry leaves the view it found — never a half-linked one a build would then compile.
- **Builds never fetch.** They read the already-materialized `.kama/deps` view. A build that
  finds declared dependencies but no resolved view tells you to run `kama pkg install` — it
  never silently reaches the network. Once a project is installed, everything works offline.

## Local overrides — `kama.local.json`

A `kama.local.json` sitting next to `kama.json` is a **per-machine override that deep-merges over
the manifest**. It's for settings that are yours, not the project's — so it is **gitignored by
convention** (the build never records it in `kama.lock`, and it can't perturb a reproducible or CI
build; that's the whole point).

Deep-merge means it layers field-by-field, not whole-file: a `log.tags` entry it adds sits
*alongside* the project's tags rather than replacing them, a scalar it sets wins, and a `flags`
entry it declares *extends* the valid flag universe. It is the program's own, so a dependency's flag it declares is
set as the program's `kama.json` would set it.

A `kama.local.json` that bends the build to this machine without touching the committed manifest:

```json
{
  "log":        { "level": "debug", "tags": { "audio": "trace" } },
  "flags":      { "MY_EXPERIMENT": { "default": true } },
  "select":     { "TARGET": { "RPI": { "triple": "aarch64-linux-gnu", "cc": "aarch64-linux-gnu-gcc" } },
                  "BUILD_TYPE": { "FAST": { "inherits": "RELEASE" } } },
  "overrides":  { "geometry": { "path": "../geometry" } },
  "registries": { "default": ["file:///srv/mirror"] },
  "toolchain":  "v1.3.0"
}
```

`log`, `flags` and `select` are read at build time, by the compiler; `overrides` and `registries` at install time, by
`kama pkg install`; and `toolchain` selects which compiler runs. Like `kama.json`, it is JSON, with no comments.

Precedence, high to low: **`--log`/`KAMA_LOG` (runtime) > `kama.local.json` > `kama.json`**.

**Build-time fields** (`log`, `flags`, `select`) are read by the compiler and merge field-by-field, as
above. **`select`** declares this project's build-configuration groups — extra targets (each with an
optional cross toolchain), extra build types, and any single-select axis of your own. It is described
in full in [SPEC.md](SPEC.md#conditional-compilation--compileforflag-), with the practical
toolchain setup in [targets.md](targets.md); the short version is that a
group takes exactly one value, that value's name becomes a `@compileFor` flag, and `--select
GROUP=VALUE` picks it. A local manifest may add targets and change defaults, so a developer can point
a cross target at their own sysroot without editing the committed file.

**Install-time fields** are read by `kama pkg install`:

- **`overrides`** — redirect a package to a **local directory** for local development (Cargo
  `[patch]` / Go `replace`). It reaches the package **wherever it sits in the dependency graph**: one your
  program declares, or one a dependency of a dependency names, which your `kama.json` never mentions. The
  override relinks the materialized view (`.kama/deps/<name>`, or `.kama/dev-deps/<name>` for a
  dev-dependency's) at your local copy, so your build compiles the local code. It changes where the code
  comes from, never who may import it: a package your program does not declare stays one it cannot
  `import`. The directory may be relative to this file or absolute; an absolute path is the natural
  spelling in a file that never leaves your machine. A name that no package in the graph depends on is
  refused, since a misspelled override would otherwise build the registry's copy without a word.

  An overridden package **is** its local copy: the version and the dependencies are the ones its own
  `kama.json` states, whatever its release says. So packages that change together are tried together before
  any of them is published:

  - a dependency the copy **added** is installed, and one it **dropped** is not in the view;
  - the directory must hold **that package**, at a version **every range on its name admits**: yours and each
    dependency's, an overridden dependent's as its copy states it. One that misses is refused, naming the
    dependent whose range it misses, and so is one whose `kama.json` states no version;
  - a copy's own `path` dependencies are followed.

  (Through `0.10.26` a copy's `kama.json` was read only where no release satisfied the range on it: a
  dependency it added could not be installed, and two copies that moved together were refused for what their
  releases ask.)

  None of it is **ever written to `kama.lock`**. The published packages are resolved first, as if there were no
  override, and that is the lock: the same bytes on every machine, and what CI (which has no `kama.local.json`)
  installs. What your machine has beyond it, a dependency a copy added or a newer version one asks for, is named by
  the install as `local, not locked`. It is held to its registry's hash like any other, and pinned in the project's
  `.kama/local.lock`, so the next install takes the same version and needs no network; `kama pkg update
  <kama.json> <name>` moves it. (Go keeps what a `go.work` adds in `go.work.sum`, for the same reason.)

  Where the **published** packages have no answer, because the version you are developing is not published yet or a
  release still asks for the old version of a package you moved, the local copies **stand in** and are left out of the
  lock, which then holds only what they depend on. The install succeeds here, and CI names what is not published yet.
- **`registries`** — a local registry config that layers over `kama.json`'s (same shape: a `default`
  chain and per-`@scope` chains). Point a scope at a private mirror, or supply a `default` a checkout
  doesn't commit. Lock-safe for free: the lock pins content integrity, not the registry URI.

**A workspace's overrides — `kama_workspace.local.json`.** A project developing several packages beside the
programs built on them would otherwise write the same `overrides` into every program. A
`kama_workspace.local.json` beside [`kama_workspace.json`](#composing-projects--kama_workspacejson) holds
`overrides` and nothing else, its paths relative to itself:

```json
{ "overrides": { "@acme/gpu": { "path": "../gpu" }, "@acme/window": { "path": "../window" } } }
```

Every project the workspace **lists** takes them, whether it is installed through `kama pkg install
kama_workspace.json` or on its own, and a project's own `kama.local.json` wins name by name. A project listed
from outside the workspace's folder (`"../b"`) takes them from the workspace's install alone: on its own, nothing
above it names the workspace. A project in the
folder that the workspace does not list takes none, as with everything else a workspace decides. A member
whose graph does not hold a name skips it, since it may be another member's, and the workspace's install
refuses a name that no member's graph holds. Like `kama.local.json`, it is gitignored by convention (`kama
seed` writes both into `.gitignore`), and the same rules hold: never locked, no new import edge, every range
satisfied.

The **`toolchain`** field is read by the PATH selector and overrides the committed pin locally (see
below).

## Toolchain versions

kama is its own version manager — there's no `nvm`/`pyenv`/`rustup` to wrap around it. Each
installed compiler version lives in its own directory under `~/.kama/versions/<v>/`, and the
`kama` on your `PATH` is a thin **selector**: every command resolves *which* version to run for
the current directory and hands off to it. There is no `activate` step.

Resolution order, highest priority first:

1. **Local override** — a `"toolchain"` field in `kama.local.json` beside the project's `kama.json`.
   Gitignored and dev-local, for testing this checkout under a different version without touching the
   committed pin.
2. **Project pin** — a `"toolchain"` field in the `kama.json` the command names (`kama build
   app/kama.json` runs app's pinned compiler, wherever you run it from; nothing walks up from the
   current directory). This makes the toolchain version a reproducible build input, alongside the
   source, `kama.json`, and `kama.lock`. A loose `.kama` file is not a project and inherits no pin.
3. **`KAMA_VERSION`** environment variable — a one-off override for the current command, without
   editing any file (handy for a project that has no pin, or to test a build under another version).
4. **Global default** — recorded in `~/.kama/default`, used when nothing else applies.

```sh
kama toolchain list                        # installed versions, the default (*), what this dir resolves to
kama toolchain install v1.3.0              # add a version alongside (doesn't change the default)
kama toolchain default v1.3.0              # set the global default
kama toolchain pin v1.3.0 kama.json        # pin that project — writes "toolchain": "v1.3.0" into it
kama toolchain uninstall v1.2.0            # remove a version (refuses to remove the current default)

kama update                                # install the latest and make it the default
kama update --version v1.3.0               # install a specific version and make it the default
```

A version is always spelled as its release tag, `v` included — it names the download and the
directory under `~/.kama/versions/`. A pin or selection to a version you don't have installed fails with a clear message telling you to
run `kama toolchain install <v>` — it never silently falls back to another version.

### What compiler a package needs — `kama`

`toolchain` pins which compiler **runs** for a project. `kama` is the other half: the **range of compiler
versions a package's source needs**, declared by the package and checked wherever that package is built —
in its own directory, and in every project that depends on it:

```json
{ "name": "geo", "version": "1.4.0", "kind": "library", "kama": ">=0.9.200" }
```

The value is a version range in the same syntax a dependency uses (`>=0.9.200`, `^1.2.0`, `~1.2.0`, an
exact version, `*`), and it is checked twice. `kama pkg install` refuses to materialize a dependency whose
requirement this compiler does not satisfy, naming the package and both versions; `kama build` checks the
root project and every dependency in the view the same way, so an installed tree that a newer manifest has
outgrown cannot build silently. The comparison is against the compiler's `MAJOR.MINOR.PATCH` — the
`+g<sha>` a development build carries is not part of it.

Why a range and not a pin: the package's author knows the **oldest** compiler that has what the source
uses; which newer one a consumer runs is the consumer's choice, made with `toolchain`. `kama seed --kind
library` writes `"kama": ">=<this compiler>"`, so a new package starts with the floor it was written
against — raise it when the source starts to need more, and only then. Two limits, stated plainly: the
registry index does not carry the requirement yet, so resolution picks the highest satisfying *package*
version and the compiler check happens at install rather than steering the choice; and the key cannot
reach backwards — a compiler older than the key itself reports `unknown key \`kama\``, a refusal without
the reason, but still a refusal and never a wrong build.

The range is also what makes a **new manifest key** safe to use. A compiler refuses a key it has never heard
of, and a package that uses one — `publish`, say, new in `0.9.453` — is unreadable to every older compiler.
When a manifest's `kama` range excludes the compiler reading it, that refusal leads with the range: *"the
package needs kama >=0.9.453 … — `kama update` … What this compiler could not read: unknown key
\`publish\`"* — an update is the fix, not an edit. So when a package starts using a manifest key, raise its
`kama` floor to the release that introduced the key. (Compilers from `0.9.457` on; an older one names only
the key.) `kama publish` holds a package to that for every key whose release it knows — `publish` and the
registry metadata keys — so no registry version is unreadable to an older compiler without saying why.

## Command reference

| Command | What it does |
|---|---|
| `kama seed [<dir>] [--kind executable\|library\|app\|monorepo]` | Turn a directory into a project — manifest, starter source, `.gitignore`, README, optionally `AGENTS.md` — or, with `monorepo`, into a workspace of them. Interactive on a terminal; a pipe or a script behaves as `--yes`. Also `--name`, `--version` (projects only), `--id <id>` (app only, required), `--members a,b` (monorepo only), `--license mit|apache-2.0|mit-or-apache` (the license file(s) plus the manifest's `license`), `--holder <name>` (the holder an MIT license names; default git's `user.name`), `--force`. |
| `kama run <kama.json> [-- <args>]` | Build the project and run it: here, an Android app on a device (`--target <android triple>`, `--device <serial>`), or a wasm build's page in a browser (`--target WASM`, `--headless`, `--scale <n>`, `--window <W>x<H>`). A workspace errors and names its executable members. `kama run <page.html>` runs a page `kama build` wrote, as it is. |
| `kama build <file>…\|<kama.json>\|<kama_workspace.json> [--dev]` | Build a native/wasm/embedded artifact. The operand picks the mode; a workspace builds every member. |
| `kama test <file>…\|<kama.json>\|<kama_workspace.json> [--filter <text>] [--list] [--jobs <n>] [--timeout <s>] [--no-skip] [--release] [--json] [-- <args>]` | Build the project's `@test` functions and run each in a process of its own ([Tests](#tests--kama-test)). |
| `kama pkg install <kama.json>\|<kama_workspace.json> [--verify]` | Resolve `kama.json` (dev-)dependencies into `.kama/{deps,dev-deps}` + `kama.lock`; `--verify` requires + checks registry signatures. |
| `kama pkg add [--dev] <kama.json> <name> (--git U [--rev R \| --version V] \| --url U [--integrity H] \| --path P \| --version V [--registry BASE])` | Add a dependency and install (bare `--version` = a registry dep). |
| `kama pkg remove <kama.json> <name>` | Drop a dependency and install. |
| `kama pkg update <kama.json> [<pkg>]` | Re-resolve pins and rewrite the lock. |
| `kama pkg search <words…> [--registry BASE]…` | List the packages in a registry's catalog whose name, description or keywords match every word (the built-in registry with no `--registry`). Exits 1 when nothing matches. |
| `kama publish <kama.json> --registry <base> [--key <ssh-key>]` | Archive exactly the files git tracks, as committed, + record (and optionally sign) it in the registry index. Refuses a project outside git, one with uncommitted changes, and a package that does not pass `kama check`. `--dry-run` (no `--registry` needed) lists what would ship and its integrity, and writes nothing — before the first commit too, listing git's index and saying why it is not publishable yet. |
| `kama toolchain list` | Installed versions, the global default, and what the current dir resolves to. |
| `kama toolchain install <v>` | Install version `<v>` into `~/.kama/versions/<v>` (alongside; keeps the default). |
| `kama toolchain uninstall <v>` | Remove an installed version (refuses the current default). |
| `kama toolchain default <v>` | Set the global default version. |
| `kama toolchain pin <v> <kama.json>` | Pin that project's toolchain in its `kama.json`. |
| `kama update [--version <v>]` | Install the latest (or `<v>`) and make it the default. |
