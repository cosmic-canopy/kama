# Changelog

Notable changes to the **kama for VS Code** extension. This file is the Changelog tab on the
[VS Code Marketplace](https://marketplace.visualstudio.com/items?itemName=cosmic-canopy.kama) and on
[Open VSX](https://open-vsx.org/extension/cosmic-canopy/kama), so it is written for people deciding
whether to install, not for contributors.

The extension version is **independent of the kama compiler's** `VERSION`: the two ship on separate
clocks, because bumping the extension on every compiler patch would push an auto-update to everyone for
a change that never touched the editor. Compiler changes are in the
[repository's history](https://github.com/cosmic-canopy/kama/commits/main).

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions are
[Semantic Versioning](https://semver.org/) — the Marketplace requires a strict `major.minor.patch`.

## [0.9.15] — 2026-12-18

### Fixed

- **The call stack leaves frames that are not kama's alone.** A frame whose C name held `__` was read as a kama path,
  so glibc's `__libc_start_call_main` showed as `::libc_start_call_main` beneath every kama program on Linux, and
  C++'s `std::__1::basic_string` as `std::::1::basic_string`. Only a name kama could have joined is rewritten now.
  The same fix in kama's own debugger formatters also keeps those frames' arguments, `main(argc=1, argv=…)`.

## [0.9.14] — 2026-12-06

### Fixed

- **kama names in the debugger on Windows.** The extension used to recognise a kama program by running `nm`, which
  Windows does not have, so a debug session there showed C names (`kF_app__probe`, `k_near`) on both ABIs. A program
  built for `x86_64-windows-msvc` showed them even with `nm` installed, and even from F5. From kama 0.9.1075, every
  program carries a small build mark that the extension reads itself, with no other tool, on Windows, Linux and macOS
  alike.
- **A variable's type reads as its stack frame does.** The type column showed
  `std::collections::DynamicArray<int32, kama::GlobalAllocator>` where the call stack said
  `std::collections::DynamicArray<int32>::add`, on every OS. The names now come from the compiler, types included (`kama demangle --table`, kama 0.9.1075).
- A program built by an older kama is recognised and named as before.

## [0.9.13] — 2026-12-05

### Changed

- **The debugger reads the names of files that are not plain identifiers.** From kama 0.9.1074 a source file may have any
  name, `日本語.kama` included, and the private names of one that is not a plain identifier (`café.kama`, `my-app.kama`)
  reach C as `kU_cafZC3ZA9__helper`. The call stack, the variables and the breakpoints show `helper`, as for any file.

## [0.9.12] — 2026-12-03

### Changed

- **`spawn job` is highlighted.** kama 0.9.1049 starts a task on the job pool with `spawn job step(…)`, and the editor colours
  `job` there as a keyword, as it does `fiber` in `spawn fiber`. Anywhere else `job` is an ordinary name, as before.

## [0.9.11] — 2026-11-26

### Changed

- **Workspace symbols can search what the project imports.** End a Ctrl-T query with `*`, as in `Point*`, to include the
  dependencies and `std` the project imports, as rust-analyzer does; your own symbols are listed first. A plain query
  still searches only your project. This needs kama 0.9.1032 or later, whose language server answers the `*` query.

## [0.9.10] — 2026-11-04

### Changed

- **The debugger reads kama's new names for generic types.** From kama 0.9.850 an instance such as `Pair<int32>` reaches C as
  `Pair__kama_of__int32__kama_end` (it was `Pair_int32`, which a type you named `Pair_int32` could collide with). The call
  stack, the variables and the breakpoints show it as `Pair<int32>`, and a program built by an earlier compiler still reads
  as before.

## [0.9.9] — 2026-11-03

### Fixed

- **The debugger reads a private function's name from any compiler.** 0.9.8, which was never published, read only the spelling kama 0.9.818
  began to write, so a program built by an earlier compiler would have shown `Fapp__probe` for `probe`. Both spellings read correctly now,
  so the extension no longer depends on which compiler a project uses.

## [0.9.8] — 2026-11-02

### Changed

- **The debugger reads kama's new C names.** From kama 0.9.818 a file's private declarations reach C as `kF_…`
  (they were `k_F…`), and from 0.9.819 a scoped package's as `kS_<scope>__<name>__…`. The call stack, the
  variables and the breakpoints show both as kama spells them — `kS_south__net__who` is `@south/net::who`.

## [0.9.7] — 2026-10-30

### Added

- **`give fn` is highlighted as a receiver modifier.** A consuming method (kama 0.9.777) is declared `give fn`, the
  slot `const fn` uses, and its `give` is coloured as `const` is there; `give` before a value or a call keeps the
  hand-off colour.

## [0.9.6] — 2026-10-27

### Fixed

- **The `fiber` in `spawn fiber` is highlighted.** `spawn fiber work(…)` starts a fiber (kama 0.9.741), and its
  `fiber` was left uncoloured; it now colours like `spawn`. Anywhere else `fiber` is an ordinary name — a local,
  a field, a named argument — and stays coloured as one.

## [0.9.5] — 2026-10-19

### Added

- **A kind clause is highlighted.** The `value` in `type resource Pair<T> value when [T: value]` colours like the
  kind word after `type` (kama 0.9.688).

## [0.9.4] — 2026-10-03

### Added

- `copyElements` is highlighted as a built-in, like `drop`. It is the new floor intrinsic that places copies
  of a range of elements into raw storage (kama 0.9.528).

## [0.9.3] — 2026-10-02

0.9.2 was never published; its change is part of this release.

### Changed

- **Licensed under MIT OR Apache-2.0**, at your option, like kama itself — the extension was MIT only.

### Fixed

- **`type adapter` is highlighted.** The `adapter` in `type adapter <int32, Uuid> implements C { … }` was
  left uncoloured; it now colours like the other kind words (`value`, `resource`, …). Needs kama 0.9.510 or
  later, where `type adapter` replaced `type intrinsic`.

## [0.9.1] — 2026-09-24

### Fixed

- **A missing compiler now says so, in words.** With no kama compiler available, the extension used to
  surface VS Code's generic *"couldn't create connection to server … spawn kama ENOENT"* — accurate, but
  meaningless if you installed the extension first and did not know the compiler is a separate install.
  It now explains that, and offers **Install kama** (the getting-started page), **Set kama.path…**, and
  **Retry**.
- **The compiler is found where the installer puts it.** `~/.kama/bin/kama` (or `$KAMA_HOME/bin/kama`) is
  now searched after `PATH`, so an install whose `PATH` line was skipped still works — and **Retry** after
  installing starts the language server without restarting VS Code.
- **`kama.path` takes effect immediately.** Changing it restarts the language server on the new binary; a
  `kama.path` that points at nothing is reported as that, rather than as "not installed".

## [0.9.0] — 2026-09-23

**First public release.** Versions before this one were development-only and were never published to
either marketplace, so everything the extension does is listed here rather than split across entries
nobody could install.

### Language support

- **Syntax highlighting** for `.kama` via a TextMate grammar, with a **semantic highlighting** layer
  over it — the compiler's resolver decides which names are types, fields, locals or parameters, which
  a regular expression cannot.
- **Live diagnostics** as you type, with no build step. These are the compiler's own errors, semantic
  ones included, not a separate linter that can disagree with it.
- **Hover**, **go-to-definition** (F12), **find-references** (Shift-F12) and **rename** (F2). Rename
  refuses symbols the project does not own, and renaming a parameter also rewrites its argument labels.
- **Completion** and **signature help**.
- **Document outline** (Ctrl-Shift-O, breadcrumbs) and **workspace symbols** (Ctrl-T).
- **Auto-import quick fix** (Ctrl-.) on a name you have not imported yet.

All of it is served by `kama lsp`, a JSON-RPC server built into the compiler — the same server behind
the Neovim, Vim, Emacs, Sublime Text, Helix, Kate and Zed setups.

### Debugging

- **Zero-config breakpoint debugging.** Set a breakpoint in a `.kama` and press F5 — no `launch.json`
  or `tasks.json` to write. kama emits C with `#line` directives back to your source.
- Values and frames read **as kama**, not as the generated C: `string`, collections, `Optional` and
  smart pointers inspect as themselves, and stack frames carry kama names.
- [CodeLLDB](https://marketplace.visualstudio.com/items?itemName=vadimcn.vscode-lldb) ships as an
  extension-pack member and is what runs the debugger.

### Commands and settings

- Commands: **Debug Current File**, **Select Build Configuration**, **Restart Language Server**.
- Settings: `kama.path` (the compiler to use) and `kama.trace.server` (LSP tracing).
- Compiler discovery, in order: `kama.path`, then a workspace-local `out/<os>-<arch>/kama` or `./kama`,
  then `PATH`.

### Requires

The kama compiler, installed separately — see
[kama-lang.org](https://kama-lang.org). The binary must be native to your OS: the extension runs
`kama lsp` as an ordinary host process, so a container-built Linux `./kama` in a macOS checkout will
not launch.

[0.9.1]: https://github.com/cosmic-canopy/kama/releases
[0.9.0]: https://github.com/cosmic-canopy/kama/releases
