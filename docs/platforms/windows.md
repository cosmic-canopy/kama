# Developing kama on Windows

Windows is the platform this repo is least often built on, and that shows up as a specific failure
mode: things break in ways that stay green in CI, because everything that tested Windows ran inside
the shell that built it. The whole of the 2026-08-11 triage was that shape — see the commits from
that day for the detail.

This page is what a contributor (or a fresh AI session) needs to pick up Windows work without
rediscovering the environment. The *plan* lives in [ROADMAP.md](../ROADMAP.md); this is the how.

## The environment

The CI leg is msys2 / UCRT64 with mingw-w64 clang, and a local checkout should match it.

```powershell
winget install --id MSYS2.MSYS2 -e
```

Then, from `C:\msys64\usr\bin\bash.exe -l`:

```sh
pacman -Syuu --noconfirm                       # twice; the first pass updates the runtime
pacman -S --needed --noconfirm make bison flex diffutils git perl \
    mingw-w64-ucrt-x86_64-clang
```

`diffutils`, `git` and `perl` are **not** optional. `tools/run-checks.sh` refuses to start without them,
because a guard that cannot find `diff` does not report a missing tool — it reports the comparison as
failed, and a clean tree gets blamed for it.

`python` (msys2's, `/usr/bin/python3`) IS optional, and not in CI's list: without it `check-packages` skips its
member-set assertions — exactly which files a publish ships — and `check-query` its JSON checks, so install it to
run those here. ⚠️ Keep Windows' own `python3` off the PATH (Git Bash, `MSYS2_PATH_TYPE=inherit`): it is the
Microsoft Store's stub, not a Python, and `command -v` finds it, so those guards use it instead of skipping.

Everything must run with `MSYSTEM=UCRT64` set, or `uname -s` reports `MSYS_NT` and the build lands in
a different `out/` directory than the one the tests look in. Driving that shell from *outside* msys2
— another terminal, an editor task, an agent — needs two things that pull against each other:

```sh
MSYSTEM=UCRT64 /c/msys64/usr/bin/bash.exe -lc 'pushd /c/path/to/kama >/dev/null; ./run_tests.sh'
```

- **`-l` is required.** Without a login shell `/ucrt64/bin` is not on `PATH`, so there is no `clang`
  and no `bison` — `-c` alone gets you a shell that cannot build.
- **`-l` also `cd`s to `$HOME`,** and `run_tests.sh` resolves `tools/kama-bin.sh` relatively, so it
  dies on a path that is not there. Hence the explicit `pushd`. ⚠️ `CHERE_INVOKING=1` is **not** the
  answer, whatever it does elsewhere: this msys2's `/etc/profile` never mentions it, and msys2's
  environment filter does not pass it to the child anyway (`MSYSTEM` it does pass). It was in this
  page until someone ran it.
- A `tools/check-*.sh` invoked by **absolute path** needs neither — each resolves `ROOT` from `$0`.

⚠️ **`uname -s` carries the OS build number** — `MINGW64_NT-10.0-26200-ARM64` — so `out/<platform>/`
is not a name anything outside that shell can reconstruct. The VS Code extension globs `out/*/` and
takes the newest rather than trying. UCRT64 and CLANGARM64 report the *same* `uname` and so share one
`out/` directory — `PLATFORM=` separates the build but **not** the harness, which is its own trap:
see [Two msys2 environments](#two-msys2-environments-and-why-the-build-system-cannot-tell-them-apart).

## Running things

`./dev` works as documented. The container legs (`./dev test san|wasm`) need Docker or podman and are
not usually available on a Windows box, so `./dev test` and `./dev check` are the local gate.

`./dev test msvc` runs the same suite on the other Windows ABI, `x86_64-windows-msvc`. It needs the Build Tools for
Visual Studio with their C++ workload, which kama finds by itself ([targets.md](../targets.md)), and nothing else:
msys2's clang compiles for both ABIs. CI runs it as its own job, beside the mingw leg. A fixture's own C that reaches a
POSIX header (`<pthread.h>`, `<unistd.h>`) builds on mingw, whose headers carry them, and fails here, so such C wants
a `_WIN32` arm, as `tests/app_event_wait.d` has.

`tools/check-gdk-windows.sh` builds, packs and runs the real `@kama/gdk_windows` against the Microsoft GDK (KR-463).
It runs in `./dev check` where the GDK is installed, whose installer sets `GameDK` and `GameDKCoreLatest`, with a
checkout of [kama-gdk-windows](https://github.com/cosmic-canopy/kama-gdk-windows) beside kama or named by
`KAMA_GDK_WINDOWS`. Elsewhere it says what it lacks and skips. The run also needs Gaming Services. CI's windows-x64 leg
supplies the GDK, extracted from Microsoft's GitHub release, and the package, so every push builds and packs it. A
hosted runner is Windows Server, which has no Gaming Services, so the title runs only on a machine like this one.

```sh
make -j4                    # ~100 s here
./run_tests.sh              # ~1819 s; the cost is per-fixture C compilation, not the tests
./dev fixture <name>...     # the inner loop
```

If the suite looks slow, it is not hung. It is ~1819 s here against ~75 s in the Linux container, and
what it is spending that on is process startup plus the C compile — **not** a network or socket
timeout, whatever an older note may have said. `net_addr_ctor` opens no socket at all and cost the
same 40 s as `net_refused`.

⚠️ Both halves of that comparison are of their own date, and only the first is current. This page read
`~906 s` from 2026-08-11 until 2026-09-06, when the same box measured `~1819 s` — a corpus that grew
from 972 assertions to 1583 over the same weeks, not a regression. Per-assertion the box got slightly
*faster*. Re-measure before reading any trend into these, and re-measure the container leg too: `~75 s`
is the older figure and has not been taken against today's corpus.

⚠️ **Do not compare against a CI number to size this up.** A `~1837 s` figure for the CI runner was
briefly recorded here as if it were the native-x86_64 control. It is not usable as one: it was taken
on a leg that was `continue-on-error` and RED, and several of this suite's failure modes are ~40 s
timeouts, so dozens of failures inflate the wall clock for reasons unrelated to the platform.

**The likelier explanation for this box specifically is emulation, and it is worth checking before
blaming Windows.** `uname -s` reporting `…-ARM64` while `uname -m` reports `x86_64` means the kernel
is ARM64 and the msys2 environment is not: every process — `clang`, `kama.exe`, and each fixture
binary — is x86_64 running under Windows' x64 translation layer. `file "$(which clang)"` says which
you have. See
[Two msys2 environments](#two-msys2-environments-and-why-the-build-system-cannot-tell-them-apart).

⚠️ **Measured 2026-09-06, and it is worse than one translation layer: this box is also a VM.**

```
PROCESSOR_IDENTIFIER = ARMv8 (64-bit) Family 8 Model 0 Revision 0, QEMU
Win32_Processor Name = virt-10.0                    (12 cores)
/ucrt64/bin/clang    = PE32+ … x86-64               Target: x86_64-w64-windows-gnu
```

So the `~1819 s` was taken through **two** layers — QEMU-virtualized ARM64, then x86_64 emulation on
top — across ~1525 `kama build` invocations per leg. **Do not read that number as a property of
Windows.** If you are optimizing here, this box is its own control and that is fine; but a lever whose
justification is only these numbers belongs on this page as local configuration, not baked into
`run_tests.sh` as a repo default.

## Two msys2 environments, and why the build system cannot tell them apart

On an ARM64 Windows host both of these can be installed at once, and they select **different
compilers for the same source tree**:

| `MSYSTEM` | `which clang` | that clang is | matches CI? |
|---|---|---|---|
| `UCRT64` | `/ucrt64/bin/clang` | x86-64 — **emulated** on an ARM64 host | yes |
| `CLANGARM64` | `/clangarm64/bin/clang` | ARM64 — native | no |

⚠️ **They are indistinguishable to the build system.** Measured, both from this box:

```
UCRT64      uname -s=MINGW64_NT-10.0-26200-ARM64  uname -m=x86_64
CLANGARM64  uname -s=MINGW64_NT-10.0-26200-ARM64  uname -m=x86_64
```

Identical on both keys — `uname -m` says `x86_64` in *both*, because `bash.exe` is itself the
emulated x86_64 binary reporting on itself, not on the compiler it is about to invoke. msys2 ships no
native ARM64 runtime, so `bash` and `make` stay emulated whichever environment you pick.

So `out/$(uname -s)-$(uname -m)/` used to be the **same directory** for both, and there was no safe
way to keep both builds:

- **No `PLATFORM=`** → the second build silently overwrote the first *in place*. The harness then
  tested whichever compiler built last while reporting the platform of the other. This is the
  stale-binary trap that `./dev` exists to make unrepresentable, and here it was representable.
- **`PLATFORM=<name>`** → the build landed in `out/<name>/`, and the harness **never saw it**, because
  `tools/kama-bin.sh` resolved `$KAMA` from `uname` rather than from `PLATFORM`. The other
  environment's binary was still sitting at that path, so the `-x` test passed and the fallback was
  never reached. You built ARM64, and `./run_tests.sh` tested the stale x86_64 one without a word.

**FIXED.** Both the `Makefile`'s `PLATFORM ?=` and `tools/kama-bin.sh` now derive the name from
[`tools/platform.sh`](../../tools/platform.sh), which keys off **`$MSYSTEM`** on msys2 — the variable
that actually selects the toolchain, and one msys2 does pass to child processes. The two environments
now land in `out/UCRT64-x86_64/` and `out/CLANGARM64-x86_64/` and cannot collide.

⚠️ The derivation lives in **one** script on purpose. It was spelled twice — identically — which was
safe only for as long as both stayed the same one-liner; the moment one gained the `$MSYSTEM` arm and
the other did not, `make` would build into a directory the harness never looks in, which is the same
trap wearing different clothes.

Two residuals worth knowing:

- **The root `./kama` is still "whichever built last"** — `ln -s` degrades to a **copy** on msys2, so
  it is a snapshot, not a pointer. `kama-bin.sh` falls back to it when this platform has no build yet
  (that fallback is load-bearing for an installed tree, which has no `out/` at all), so switching to a
  not-yet-built environment gets you the other one's binary. Build first, or `export KAMA=<abs path>`,
  which `kama-bin.sh` honors and `tools/run-checks.sh` passes down to the guards.
- **`Makefile`'s `-static` rule still keys off `uname -s` matching `MINGW*`,** and should. That asks a
  different question — "are we on msys2 at all" — which is answered the same way in every environment.

`UCRT64` remains the one that matches CI, which is why everything on this page uses it.

*(Whether the native ARM64 toolchain is meaningfully faster for the suite is untested — do not assume
it from the emulation fact alone. `bash`, `make`, and the per-fixture process churn stay emulated
either way, and this suite's cost is dominated by process startup.)*

## The Linux legs, from the same machine (WSL2)

A Windows host has no Linux of its own, and some failures only Linux shows: its `-Werror` build, epoll and io_uring,
LeakSanitizer, inotify. WSL2 gives it a real Linux kernel and userland on the same hypervisor, and `./dev` already runs
`san`, `tsan`, `msan` and `linux` **natively on a Linux host**, so no container is needed. Set up once (2026-11-14, WSL
3.0.5, kernel 6.18, Ubuntu 26.04 to match CI's `ubuntu-26.04` runner):

```sh
wsl --install --no-distribution             # elevated, once: turns on the Virtual Machine Platform
wsl --install -d Ubuntu-26.04 --no-launch   # then, as root in it: CI's packages and a user to build as
wsl -d Ubuntu-26.04 -u root -- sh -c 'apt-get update && apt-get install -y flex bison make clang lldb python3-lldb git && useradd -m -s /bin/bash <you>'
```

- **Build as a user, not root.** A fixture that expects `PermissionDenied` passes for the wrong reason as root. Set
  `[user] default=<you>` in the distro's `/etc/wsl.conf`.
- **Keep Windows' PATH out:** `[interop] appendWindowsPath=false` in the same file. Otherwise a lookup for a browser,
  `node` or a compiler can find a Windows `.exe`, which CI never would.
- **Clone into the Linux file system, never build on `/mnt/c`.** `/mnt/c` is a 9p mount, slow for a build. Its inotify
  also accepts a watch and then reports nothing, not even a change made from Linux (measured for KR-330), which is why
  `std::fs::Watcher.watch` answers `Unreported("9p")` there. Clone the
  Windows worktree as a remote and fetch from it to test a local commit:
  `git clone -o win -b dev /mnt/c/<path-to>/kama ~/kama`, then `git fetch win && git checkout --detach win/dev`.
  `git config --global --add safe.directory /mnt/c/<path-to>/kama` first, since the files there belong to another uid.
- **Cap the VM** in `%USERPROFILE%\.wslconfig` (`[wsl2] memory=4GB`, `processors=`, `swap=`): its default is half the
  machine's memory. It stops by itself about a minute after its last process ends.
- **A capped VM wants `KAMA_JOBS` for the compiler's ASan guard.** `tools/check-compiler-asan.sh` runs one sanitized
  compiler per processor by default. At 4 GB and ten processors, memory and swap filled and one transpile took 25
  minutes; at `KAMA_JOBS=3` the whole guard took 60 (2026-12-17).
- **Raise `vm.max_map_count` before the TSan leg.** WSL starts without systemd, so the distro's own
  `vm.max_map_count=1048576` (`/usr/lib/sysctl.d/`, Ubuntu's since 24.04) is never applied and the kernel's 65530
  stays. `fiber_sched` makes about 17,000 mappings natively and more than 62,000 under ThreadSanitizer, so there it
  fails with `ENOMEM` from `mmap` ("fiber: the stack could not be reserved", or "ThreadSanitizer failed to
  deallocate"), on any leg's flags; at Ubuntu's value it passes (measured 2026-12-25). Once per VM start:
  `wsl -d Ubuntu-26.04 -u root -- sysctl -w vm.max_map_count=1048576`.
- One build took 254 s there at `KAMA_JOBS=4`, and a fixture runs as it does on CI's Linux runner.

## The language server, while you are changing the compiler

A running executable is **locked** on Windows, so while `kama lsp` is up, `make` cannot relink
`out/<platform>/kama.exe` and the build fails. macOS has no equivalent problem, which is why the
workflow differs here. Point the editor at a snapshot instead:

```sh
mkdir -p out/lsp && cp out/<platform>/kama.exe out/lsp/ && cp -r include out/lsp/
```

…and set `"kama.path"` in VS Code's **user** settings to `out/lsp/kama.exe`. `out/` is gitignored, so
nothing enters the worktree. Refresh the snapshot when you want the editor to see new behavior, then
run *kama: Restart Server*. (The `include/` copy is what lets the snapshot resolve `kama_runtime.h` —
`resolveRuntimeDir` probes `<exeDir>/include`.)

## Things that are true on Windows and nowhere else

Worth knowing before debugging, because each of these produced a confident wrong answer once:

- **Smart App Control blocks every executable a build produces, and it can switch itself on.** It
  refuses any unsigned program it has no reputation for, and that covers msys2's `clang++.exe`, the
  `kama.exe` you just built, and every program that `kama` compiles. Through msys2 it looks like a
  permissions problem: `make: clang++: Permission denied`, or `…/kama: Permission denied` with
  `rwxr-xr-x` right there in `ls -l`. Started from PowerShell, it names itself: *An Application Control
  policy has blocked this file*. Windows 11 Home starts SAC in evaluation mode, and on 2026-10-04 one box
  switched itself to enforcing overnight with nobody touching it. Check
  `(Get-MpComputerStatus).SmartAppControlState`, and look for event 3077 in
  `Microsoft-Windows-CodeIntegrity/Operational`. SAC has no per-app exception, so a machine that builds
  software runs with it Off (Windows Security → App & browser control). Signing a release `kama.exe`
  helps a user start kama, never the programs it builds (KR-135).
- **emsdk's `clang` can shadow msys2's.** With emsdk's `upstream/bin` ahead of msys2's on `PATH`, a native
  build runs emsdk's clang, which has no Windows sysroot, and fails on `'stdio.h' file not found`: it reads
  as a broken install. The failure names the program the OS resolved (`kama: clang
  (C:/…/emsdk/upstream/bin/clang.exe) failed (exit 1)`, since `0.9.811`). Put emsdk after msys2 on `PATH`,
  or name the compiler with `--cc`.
- **msys2's `lldb` has no Python.** `pacman -S mingw-w64-ucrt-x86_64-lldb` (23.1.3) is built without scripting: it
  stops on a `.kama` line of a debug build on either ABI, but `kama demangle --lldb-init`'s module cannot load in it
  ("This script interpreter does not support importing modules"), so values show as their C lowering.
  `check-lldb-formatters` skips such an lldb by that message, and `check-debug-info` uses it for breakpoints. WSL's
  lldb (Ubuntu's `lldb` and `python3-lldb`, as CI's Linux leg installs them) runs the formatters guard.
- **Edge exits at once when `__COMPAT_LAYER` is set.** Windows sets that variable on a program it runs with a compatibility
  fix (`DetectorsAppHealth` on one box's VS Code), and all it starts inherit it. Edge started so starts itself again without
  it, and the process that was started exits 0 within 50 ms. `kama run --target WASM` read that as the browser's end and
  stopped with 129 until `0.9.1367`, which starts the browser without the variable. A script that waits on Edge must too.
- **`long` is 32-bit** (LLP64). `strtol` silently saturates above `INT32_MAX`; use `strtoll`.
- **Every path handed to the OS is converted, and the conversion lives on the STACK** (`kama__wpathbuf`
  in `include/kama_os.h` — a `wchar_t[32776]`, 64 KB, one per fs wrapper and two in `kama_rename`). POSIX
  has no such step, so this is the only platform where an `fs` call has a large frame. Two facts worth not
  re-deriving: **a kama-built exe's main thread reserves 8 MiB** (`-Wl,--stack,8388608` since `0.9.529`; it
  was 2 MB) and an isolate gets the same 8 MiB, so a buffer is under 1% of a stack, not a risk. And the
  stack form is **2.7× faster** than the `malloc`/`free` pair it replaced (22 ns/op vs 61, measured
  `0.9.408`), so this is not a cost paid for the no-heap property.
  The consequence for a program: `-Wframe-larger-than=N` below ~132 KB (`kama_rename`'s 131,192 bytes;
  `kama_mkdir` is 65,608) cannot be set on the Windows arm of a project that imports `std::fs`. Kept
  deliberately (2026-10-04). Sizing the buffer to the path would make the frame variable, which such a flag
  and a computed stack bound (KR-79) both stop seeing. A heap fallback for long paths would make every
  `std::fs` call a heap fact on every target.
  ⚠️ **Those wrappers are `KAMA_NOINLINE` and must stay so.** `createDirAll`/`removeDirAll` recurse once
  per directory level; fold a 64 KB buffer into the recursing frame and a ~32-deep tree overruns the
  stack, at runtime, inside `rm -rf`. `tools/check-long-path.sh` builds a 64-level tree for exactly this
  and reports exit **127** when it regresses (which is what a crash looks like here — see below).
- **A GUI-subsystem process has valid std HANDLES and unbound CRT fds, and `AttachConsole` widens the
  gap.** `print` goes through `_write(fd, …)`; the fd is what matters and the handle lies about it.
  Launched from a terminal, a `--subsystem windows` build starts with `GetStdHandle(-11)` **null** and
  `_get_osfhandle(1)` **-2**; `AttachConsole(ATTACH_PARENT_PROCESS)` then INSTALLS a std handle as a side
  effect, so any handle test placed after it reads back the handle the attach just made and concludes
  the process was handed a stdout. That is how the fix for a clobbered redirect broke the terminal case: the rebind was skipped exactly
  where it was needed, and the program printed nothing. Decide on `_get_osfhandle`, never on
  `GetStdHandle`.
  ⚠️ **NO AUTOMATED GUARD COVERS THE TERMINAL CASE** — it needs a process whose stdout is a real console,
  and no agent or CI shell here has one (`check-target.sh` records the three arrangements that were tried
  and measured vacuous). **This is the by-hand check, and it does reproduce:** build one program three
  ways, then from a *console-attached* PowerShell run each under a fresh console and read the result back
  from a file, because the screen cannot be read:

  ```powershell
  # `Start-Process cmd … -Wait` WITHOUT -NoNewWindow and WITHOUT -WindowStyle Hidden.
  # Both of those flags stop it reproducing — measured.
  Start-Process cmd -ArgumentList "/c","$d\gui.exe","$d\out.txt" -Wait ; Get-Content "$d\out.txt"
  ```

  A probe that writes `GetStdHandle`/`GetFileType`/`_get_osfhandle(1)` plus the result of `_write(1,…)`
  to that file is what turns "it printed nothing" into a diagnosis. Fixed, fd 1 goes -2 → a real
  descriptor and `_write` returns the byte count; broken, it stays -2 and `_write` returns -1 with
  ERROR_INVALID_HANDLE (6). Check `GetConsoleCP()` before trusting a shell to be console-attached:
  `GetConsoleWindow()` returns 0 under a pseudoconsole even when there IS one, which is what made two
  earlier attempts conclude, wrongly, that no agent shell could test this at all.
- **cmd.exe is the shell `system()` uses.** It has no `/dev/null` (use `NUL`), no `command -v` (use
  `where`), it cannot start a `#!/bin/sh` script, it reads a leading `/` as a switch, and it strips
  the outer quotes off a line that begins with one.
- **cmd.exe's command line stops at 8,191 characters**, and every C compile and link reaches it (`system()`,
  and the `-j` pool's `cmd /c`). `CreateProcessW` takes 32,767 and clang takes `@file` of any length, so the
  limit is the shell's. A package with enough `csources` directories (`@kama/sodium`: 120 sources in 78, one
  `-I` each) answered *"The command line is too long."* and could not build here at all.
  Since `0.9.393` a command that would not fit moves the lists the DRIVER generated
  (includes, inputs, objects) into response files beside the objects; a command that fits is byte-for-byte
  what it was. `tools/check-long-command.sh` holds it down.
- **A text-mode `std::ofstream` writes `\r\n`.** kama's own `std::fs` opens everything binary, but the driver
  wrote `kama.lock`, the emitted C and the generated header in text mode, so a lock written here differed byte
  for byte from the same lock written anywhere else (fixed `0.9.392`). Every stream the driver opens is
  binary now; `tools/check-lf-output.sh` holds it down. ⚠️ And msys2's `grep` strips a CR at end of line
  before matching, so `grep -c $'\r'` counts ZERO on a CRLF file — count the bytes with `tr -cd '\r' | wc -c`.
- **`%RANDOM%` is seeded from the system clock**, so processes started in the same tick draw identical
  sequences. It is not a unique-name source for concurrent children.
- **Concurrent appends to one file are not atomic**, unlike POSIX `O_APPEND` under `PIPE_BUF`.
- **A `std::fs::Watcher` pins its root's parent against rename** (KR-330). Each root is an open directory handle, and
  Windows refuses to rename a directory's parent while a handle to it is open (`ERROR_ACCESS_DENIED`, measured). A
  watched file is watched through its directory, so it pins its directory's parent. Renaming the watched directory
  itself is allowed and reported nowhere by the OS: the watcher notices the new path after the next read completes, and
  reports `RootGone` then. Go's fsnotify has open issues from people this surprised. Linux pins nothing.
- **`_isatty` means "is a character device"**, and `NUL` is one. Use `GetConsoleMode` for a terminal.
- **The CRT opens stdin/stdout/stderr in TEXT mode**, which rewrites `\n` ⇄ `\r\n`. kama sets binary
  mode in `main()` and in `kama_args_init`; anything new that writes bytes must not undo that.
- **msys2 rewrites POSIX paths in ARGUMENTS** when spawning a native child, but **not in environment
  variables**, and **not inside a payload it cannot see into** — a `file://` URI in a JSON-RPC frame is
  just a string. `kama_native_path` in `tools/kama-bin.sh` covers the second case; `furi` in
  `tools/check-lsp.sh` covers the third. A `/c/Users/…` that reaches native kama unrewritten resolves
  against the CURRENT DRIVE as `C:\c\Users\…`, which exists nowhere, and the failure is silent: the
  server finds no manifest and answers under defaults rather than reporting a path it cannot open.
- **`getaddrinfo` is a Winsock call and needs `WSAStartup`**, exactly like `socket`. Every other entry
  point in `kama_os.h` reaches it through a socket that already called `kama_net_init()`; the resolver
  does not, so it needs its own call. Without one, a resolve performed *before* the program's first
  `bind`/`connect` fails with `WSANOTINITIALISED` while the same call after one succeeds — and it fails as
  `HostUnreachable`, which reads like a network answer rather than a missing init. `tests/net_resolve`
  scored 111 of 127 on exactly that: the flag lost was the `resolve("localhost")` that ran before its
  listener bound.
- **AF_UNIX (`std::net::UnixStream`/`UnixListener`, KR-104) is Windows 10 1803+ and STREAM-ONLY.** There is no
  `SOCK_DGRAM` for it, so `UnixDatagram` is not declared for Windows. A socket file is a reparse point that
  `kama_unlink` (`_wunlink`) removes like any file, which is how a listener drops its path. The socket carries NO
  credentials: `SIO_AF_UNIX_GETPEERPID` gives the peer's process id and nothing else, so `peerCredentials()`
  reads who that process runs as from its access token (`OpenProcess` + `OpenProcessToken`, advapi32, which is
  already linked) — at the time of the call, not at connect as Linux's `SO_PEERCRED` does, and a more privileged
  peer's token may be refused. `sun_path` is a narrow `char[108]`; how Windows reads a non-ASCII path there is
  unmeasured. `<afunix.h>` was diffed as the note below asks: it adds five macros, none lowercase.
  PASSING a descriptor (`sendDescriptors`) has no SCM_RIGHTS here: each handle is put INTO the peer process
  (`WSADuplicateSocketW` for a socket, `DuplicateHandle` into `OpenProcess(PROCESS_DUP_HANDLE)` for a file's
  C-runtime descriptor) and a `KFD1` frame ahead of the bytes tells the peer where; it re-imports them with
  `WSASocketW(FROM_PROTOCOL_INFO…)` / `_open_osfhandle`. Both ends must be kama. Since each handle already
  exists in the peer when the send returns, the sender closes its copies at once.
  ⚠️ All of it unverified on a Windows machine when written (2026-09-30) — the cross build compiles; CI runs it.
  There is no `socketpair` either, so `UnixStreamPair.open()` (`0.9.653`) binds a listener to a private path in
  `GetTempPathW`'s directory (`kama-pair-<pid>-<n>.sock`, the next name on `AddrInUse`), listens with a queue of one,
  connects, removes the path at once, accepts, and refuses the pair unless `SIO_AF_UNIX_GETPEERPID` names this
  process on both ends. Two facts it relies on were unmeasured when written: a blocking connect completing on a
  one-deep queue before the accept, and the queued connection surviving the delete. CI's `net_unix_pair` is the probe.
- **`<iphlpapi.h>` defines `interface`, `hyper` and 19 more lowercase macros**, despite `WIN32_LEAN_AND_MEAN`:
  its chain reaches `<rpc.h>`/`<rpcndr.h>` (`#define interface struct`). A kama name spelled that way then breaks
  the C, and at `0.9.376` `UdpSocket.joinMulticastV4(interface:)` failed to compile EVERY program importing
  `std::net`. So `kama_os.h` declares `if_nametoindex` itself (`0.9.377`). Before adding a Windows SDK header to
  the seam, diff its `clang -dM -E` lowercase macros against the current set. Even without it, `<windef.h>` leaves
  `near`, `far`, `pascal` and `cdecl` defined.
- **kama's `<windows.h>` is trimmed only in a program whose every C header is kama's own or standard C**
  (`0.9.647`). There the runtime headers also define `NOGDI`, `NOUSER` and `NOMINMAX`, which drop GDI, USER and
  `min`/`max` for the whole TU. Name one header of your own (`extern "my.h";`) and no TU is trimmed: `<windows.h>`
  is include-guarded, so what a trim removed could never come back for your header, and a release build folds every
  module into one TU. A `NOMINMAX` in your own `cflags` is respected either way.
- **A kama name can no longer be rewritten by any of that (KR-67, `0.9.390`–`0.9.398`).** Every name kama
  owns reaches C prefixed — `k_` for what the user owns, `kama_` for what the compiler owns (SPEC § *C
  names*) — so `float32 near`, a parameter `far`, a contract slot `min` and a local `errno` all compile
  here now. This box is the WITNESS for that work: the hostile macros are Windows', and
  `tests/c_macro_names.kama` carries a name from each platform's set in every position, calling through the
  vtable and fn-pointer slots (a function-like macro only fires where a `(` follows). `tools/check-c-names.sh`
  re-measures the premise — that nothing here defines a macro in `k_`/`kama_`/`KAMA_` — wherever the suite
  runs, because a macro surface moves with every SDK.
  ⚠️ What is NOT closed: the DECLARED C surface keeps its spelling by design, so an `extern fn` name, a
  `type extern value` field or an `expose` field named `near` is still the author's problem — as it must be,
  since the C on the other side spells it that way.
- **IPv6 on Windows, measured 2026-09-17 (`0.9.377`, `net_ipv6` 127, `net_udp_multicast` 31):**
  * `IPV6_V6ONLY` defaults ON. With the seam's `setsockopt(…, 0)` deleted, both dual-stack cases fail (127 → 109),
    so that line is load-bearing here, where Linux and macOS would pass without it.
  * `if_nametoindex` takes the NDIS name: `loopback_0` → 1, `ethernet_32769` → 4. The friendly
    `Loopback Pseudo-Interface 1` and a POSIX `lo` are `NotFound`.
  * V6 multicast DOES deliver on loopback, from a socket bound to `::` with the loopback index, as on macOS
    and unlike Linux's `lo`.
- **Binding a wildcard (`::`, `""`, `0.0.0.0`) raises a Windows Defender Firewall prompt** for every new
  executable, and each fixture is a fresh `.exe` in a fresh temp dir, so `net_ipv6` and `net_udp_multicast`
  prompt on every run. The dialog does not block the program, and Cancel is harmless: it refuses INBOUND
  traffic from the network, while the fixtures talk over loopback. To silence it on a dev VM, run in an admin
  shell: `Set-NetFirewallProfile -Profile Domain,Public,Private -NotifyOnListen False`. ⚠️ `False` is a
  `GpoBoolean` (`True`/`False`/`NotConfigured`), NOT PowerShell's `$false`, which fails to cast. Check with
  `Get-NetFirewallProfile -All | Select-Object Name, NotifyOnListen`.
- **`abort()` exits 127; it is not a death by signal.** So the POSIX `>= 128` trap predicate matches
  nothing here, and 127 is a value a program can also *return* — the runtime's own message on stderr is
  the discriminator. `run_tests.sh` (trap fixtures) and `tools/check-release-arith.sh` each carry this
  branch. A bare `__builtin_trap` *does* surface as `128 + SIGILL`, which is why the two are not one rule.
- **A binary that has just aborted stays locked**, so the next link over the same path dies with
  "cannot open output file: Permission denied" — the running-executable rule, extended by however long
  the OS or a crash reporter holds the image. Give each build its own output path rather than retrying.
- **A file a script has just run can stay held after the program exits**, so the `rm -rf` that removes its
  scratch tree says "Device or resource busy". Under `set -e` that fails a guard that passed: CI #672's
  check-builtin-path, on the copy of `kama.exe` it had just run. The guards remove their trees with
  `kama_rm_tree` (`tools/kama-bin.sh`). Like Go's `testing.TempDir` cleanup, it retries that error and
  "Permission denied" for about 2 s, so a file still held after that, by a process the guard left running,
  still fails the guard.
- **There is no `<dlfcn.h>` and no `-ldl`.** mingw-w64 ships neither, so a POSIX `dlopen` host does not
  fail at load time — it fails to COMPILE, and a guard around it reports the feature as broken when what
  broke is the harness. `LoadLibraryA`/`GetProcAddress`/`FreeLibrary` are the same three operations
  (`tests/support/expose_shared_check.sh`).
- **A directory junction stores an ABSOLUTE path**, by definition of its reparse point. `kama pkg install`
  materializes `.kama/deps/<name>` (a scoped package inside an `@scope` folder, `.kama/deps/@acme/geo`; the
  `rmdir /s /q` that replaces a view removes those junctions, never what they point at — check-packages case
  48) with `mklink /J` because the relative alternative — a directory
  *symlink* — needs `SeCreateSymbolicLinkPrivilege` (Developer Mode or elevation), which an ordinary
  install cannot depend on. So a resolved dependency tree is **not relocatable here**, and
  `tools/check-packages.sh`'s relative-link case asserts only what survives: the link is made, and the tree builds
  where it was resolved.
- **To a `std::fs::Root` a junction always points out**, for the same reason: its target is a full path, so nothing
  in it says the path stays beneath the root (Go's `os.Root` rules the same). A `Root` opened on a project therefore
  answers `OutsideRoot` for a path through `.kama/deps/<name>`. The rule is held by `NtCreateFile`'s
  `OBJ_DONT_REPARSE`, which is Windows 10 1607's. `tools/check-fs-root-junction.sh` holds the junction cases on any
  Windows box, with the DOS device names, streams and drive paths that are outside a root too; the symbolic-link
  cases of the `fs_root*` fixtures skip on a box that cannot make a link (see the next entry).
  A `Root`'s `remove`, `rename` and `hardLink` open the entry itself and act through its handle
  (`NtSetInformationFile`, with the new name as one component under the destination directory's handle), so a
  junction AT the name is the entry: it is moved or removed, and what it names is left. `Root.symlink` makes the link
  beneath the directory's handle (`NtCreateFile`, then `FSCTL_SET_REPARSE_POINT`), writing the bytes
  `CreateSymbolicLinkW` writes for the same target.
- **A symbolic link wants Developer Mode, or an elevated process.** Without either, `symlink` answers
  `PermissionDenied` and every fixture's link half skips, so only junctions are tested. Developer Mode is Settings →
  System → **Advanced** → Developer Mode on Windows 11 24H2 and later (the page was *For developers* before), or the
  `AllowDevelopmentWithoutDevLicense` DWORD set to 1 under `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock`;
  it takes effect at once, with no sign-out. It covers both ways kama makes a link, by path and beneath a handle: an
  unelevated process whose token does not hold `SeCreateSymbolicLinkPrivilege` made both (measured, 26H2). An
  elevated process holds the privilege disabled, and kama enables it on a thread's copy of the token for the call;
  `Root.symlink` does so as a retry after `ERROR_PRIVILEGE_NOT_HELD`. **Run 2026-12-16 (`0.9.1178`, 26H2, Developer
  Mode off), elevated at high integrity with the privilege listed Disabled:** a probe made a relative directory link, a
  relative file link and an absolute one beneath a `Root`, and each one's reparse bytes were identical to what
  `std::fs::symlink` (`CreateSymbolicLinkW`) wrote for the same target. The same probe built with the retry switched
  off answered `PermissionDenied` for the first link, so the first attempt is refused and the retry is what makes it.
  Unelevated, both builds answered `PermissionDenied` and left no file behind. `fs_links`, `fs_root`,
  `fs_root_write`, `fs_remove_tree`, `fs_root_race` and `archive_tar_extract_race` passed both ways. No CI leg can tell
  this apart, because every fixture's link half skips on `PermissionDenied`; rerun the probe by hand after changing
  the retry.
- **`system()` is cmd.exe, and cmd's `echo` does not strip quotes** the way `/bin/sh` does. That matters
  to any guard using `--cc "echo <compiler>"` to read a command line back: kama quotes every input path,
  so the identical, correct command reads `…app.c ` on POSIX and `…app.c" ` here. Match on a
  quote-stripped copy, or the ordering assertion fails on the platform whose quotes survived.
- **`_fullpath` does not resolve reparse points**, where POSIX `realpath` resolves symlinks. Directory
  junctions (`mklink /J`, how `kama pkg install` materializes `.kama/deps/<name>`) therefore stayed
  unresolved, and every "which package owns this file?" test answered differently than on macOS.
  `absolutePath` opens a handle and asks `GetFinalPathNameByHandle`, which is the only API that knows.
- **`-lfoo` prefers the DLL import library over the static archive.** mingw-w64 installs both
  `libfoo.dll.a` and `libfoo.a` for most of its packages, and the linker takes the import library — so
  a bare `-lpthread` bound `libwinpthread-1.dll` out of `/ucrt64/bin`, which exists on no other
  machine. The binary then dies at process start with `STATUS_DLL_NOT_FOUND` (`0xC0000135`), before
  `main`, so no build-time check and no `try` catches it. `-Wl,-Bstatic -lfoo -Wl,-Bdynamic` pins one
  library without the blast radius of a blanket `-static` (which would also re-bind `-lglfw3` and
  break `--webgpu`). `kama build` did that for winpthreads until `0.9.1052`, when isolates, the job pool
  and channels moved onto Win32's own threads and locks and the library went; the C++ runtime's tail
  (`-static-libgcc -Wl,-Bstatic`) is the same lesson. `docs/targets.md` § *Runtime linkage* is the
  user-facing half.
- **GNU `ld` cannot read an object of more than 32,767 sections.** It takes a section's number as a signed 16 bits (measured on
  binutils 2.47), so a reference into a later one fails to link, `relocation truncated to fit: IMAGE_REL_AMD64_REL32`. COFF spends
  three sections on a function under `-ffunction-sections` and one on a constant under `-fdata-sections`, and a `--release` is
  one C file, so through `0.9.1403` a program of about 11,000 functions did not link. kama now leaves both flags off its own C on this
  ABI: it compiles only what a program reaches, so they had little to drop (0 to 2% of the `.exe`, over seven programs). A
  package's vendored C keeps them, since it is an object a file. The MSVC ABI's
  linker links 24,000 functions with the flags on, some 96,000 sections.
- **winpthreads committed a thread's whole stack.** Through `0.9.1051` an isolate started through
  winpthreads with its 8 MiB stated stack, and Windows took the size as what to commit, not reserve: 64
  idle isolates held 514.6 MB of private memory. `_beginthreadex` with
  `STACK_SIZE_PARAM_IS_A_RESERVATION` (kama_isolate.h) reserves it instead, and the same 64 hold 4.4 MB.
- **There is no AddressSanitizer, and no sanitizer runtime of any kind.** mingw-w64's `compiler-rt`
  package ships `builtins`, `profile`, and the three `fuzzer` archives — measured with `pacman -Fl`,
  asan files: **0** on all three of ucrt64 / mingw64 / clangarm64. It is not a package you forgot: the
  clang package does not even depend on `compiler-rt`, and adding it to the CI install list changes
  nothing. ⚠️ **clang accepts `-fsanitize=address` anyway and fails at the LINK**, so a whole project
  compiles before the first sign of trouble, and a compile-only probe reports the sanitizer as
  *available*. Anything probing for it must link:

  ```
  ld: cannot find .../libclang_rt.asan_dynamic.dll.a: No such file or directory
  ```

  This is why `tools/check-compiler-asan.sh` skips here rather than failing. The guard asserts memory
  safety in portable C++ that no Windows machine is needed to check, and the Linux and container legs
  assert it — but it went in without a probe, and the Windows leg was red for it.
- **git does not create real symlinks** without `core.symlinks` (needs Developer Mode or elevation);
  it writes a text file containing the target path instead. Do not commit symlinks.
- **A `.exe` suffix is load-bearing** in any path comparison against a running binary — and in any
  filename predicate a test writes. `find … -name app` matches a filename, not a stem, so a guard
  asserting that a build produced `app` reports "the output went somewhere else" when it went exactly
  where it should. `case "$(uname -s)" in MINGW*) EXE=".exe"` is the idiom (`tools/check-toolchain.sh`).
- ⚠️ **`opendir` on a `\\?\` path past `MAX_PATH` lists the WRONG DIRECTORY — silently.** mingw-w64's
  dirent returns a valid `DIR*` and then enumerates the **current working directory**; measured twice on
  a 357-character tree, which listed this repo's scratch files instead of the one file actually there.
  Unprefixed at that length it fails honestly, so adding the prefix turns a reportable error into a wrong
  answer. `FindFirstFileA`/`FindNextFileA` on the same tree is correct (3 entries). Nothing under
  `include/` or `src/` uses dirent on Windows any more — `std::fs` uses the `W` pair, and the compiler's
  `listDir` goes through `src/kama.winpath.cpp` — and this entry is why a future one must not either.
- **A UTF-8 `activeCodePage` manifest makes the NARROW API UTF-8, process-wide.** Windows 10 1903+.
  Measured: the same program given a `日本語` argument sees `63 63 63` (`???`) without it and the exact
  nine UTF-8 bytes with it — and `argv`, `fopen`, `_mkdir`, `stat`, `system()` and the `A` family all
  follow, with no call-site changes. It does **not** lift `MAX_PATH`: that is the `\\?\` prefix's job,
  and the prefix works with the narrow CRT too (`_mkdir` to 356, `fopen` to 365, with
  `LongPathsEnabled = 0`). `kama.exe` carries one (`src/kama.manifest`); `std::fs` is wide and needs none.
- ⚠️ **cmd.exe parses a batch FILE in the CONSOLE code page, not the process code page.** Measured: a
  UTF-8 `.bat` holding `type "…\日本語\x.txt"` prints the file under `chcp 65001` and says "The system
  cannot find the path specified" under `chcp 437` — which is what a console-less process (kama under
  msys2 bash, the LSP under an editor) gets by default. The identical text on cmd's COMMAND LINE works
  under both, because a command line arrives as UTF-16. So a manifest cannot rescue a generated `.bat`,
  and the `-j` pool hands its lines to `CreateProcessW` instead of writing them to disk.
- ⚠️ **GNU `ld` and `ar` are narrow programs: a non-ASCII path in their argv is `???` and "Invalid
  argument", input or output.** Measured on the UCRT64 toolchain (binutils 2.47) against a `日本語`
  directory: `clang -c` into it, out of it and with `-I` on it all work — clang is LLVM and reads its
  UTF-16 command line — while `ld` cannot find an object in it, cannot open an output in it, and `ar`
  fails both ways. The same tree through its **8.3 alias** (`6A7A~1`) links fine, which is what the
  compiler hands them (`toolPath`).
- ⚠️ **…and 8dot3 name creation is OFF by default on every volume but the system one, so the alias is
  not always there to borrow.** `fsutil 8dot3name query C:` reports it enabled; the registry state is
  `2` ("per volume"), which means enabled on the system volume — where a user profile, and therefore
  the common non-ASCII directory, lives — and **disabled elsewhere**. That is not a corner: it is the
  GitHub Windows runner, whose temp is `D:\a\_temp`, and it is any data volume.
  **`GetShortPathNameW` does not fail there.** It substitutes an alias for each component that has one
  and returns the LONG name for each that does not, reporting nothing about which happened — so kama
  read success, handed `ld` a path still carrying `日本語`, and the build died on
  `cannot open output file …/???-??????/out/app.exe: Invalid argument` while every dev box on `C:` went
  green. Since 0.9.439 `kama_win_shortpath` judges the RESULT, and where no usable alias exists it
  stands the directory in with a **junction** under `%TEMP%` (removed at exit; a junction needs no
  privilege, a symlink would). To reproduce the no-alias volume without one:
  `fsutil 8dot3name strip /s /f <dir>` removes the aliases from an existing tree.
- ⚠️ **cmd.exe's redirections stop at MAX_PATH.** `>"<300-char path>"` on a `cmd /c` line says "The system
  cannot find the path specified" even though the directory exists and the CRT with a `\\?\` prefix can
  write there. The 8.3 alias answers this one too: every component shrinks to eight characters.
- ⚠️ **A non-ASCII `%TEMP%` breaks clang's own one-step link, with no non-ASCII path on the command
  line.** `clang hello.c -o hello.exe` — every path ASCII — compiles to a temporary object under `%TEMP%`
  and hands THAT to `ld`, which cannot read it (`ld: cannot find …\???\hello-dbca23.o`). `-save-temps=obj`
  works, `-fuse-ld=lld` would, and a user whose Windows account name is non-ASCII has exactly this `%TEMP%`.
  It is the toolchain's, not kama's: kama's own intermediates go beside the output, which is why its
  per-TU `-j` path is unaffected; the single-invocation path (one TU, or `-j 1` with several) is not.
  The same step is why kama never names a generated `.c` after a user's name: the temporary object is named after the
  `.c`, so `日本語.c`'s reached `ld` as `???-6b1135.o` under an ASCII `%TEMP%`. Through `0.9.1073` a lone source's `.c`
  took the source's name and a release's single `.c` the output's; both take a source name's C spelling now
  (`kU_ZE6Z97…`, SPEC *C names*).

- **`std::fs` permissions are an access list here (KR-92, `0.9.448`).** `File.openWith`, `createDirWith` and
  `setPermissions` write the nine Unix bits as a protected DACL — the owner (which always keeps the right to
  change and delete its own file), the file's group and Everyone only when granted something, SYSTEM always,
  deny entries first where the owner has less than the others — and `stat` maps a DACL back the same way. The
  mapping, and why each piece is what it is, is the comment block above `kama__acl_build` in
  `include/kama_os.h`. What is Windows-only about it:
  - ⚠️ **Everything is in caller buffers, on purpose.** The obvious API (`SetEntriesInAclW`, the MARTA
    `Get/SetNamedSecurityInfoW`) hands back `LocalAlloc` memory, and `--no-heap` reads this header's text on
    EVERY target — so a single such call would make `File.openWith` a heap fact on Linux. Those names are
    listed in `CEmitter::foreignAllocators` so that the day one appears, the build says so
    (`tools/check-header-scan.sh` plants one). `<aclapi.h>` is also where `rpc.h`'s `#define interface struct`
    comes from — the macro that broke `std::net` in 0.9.376.
  - ⚠️ **`SetKernelObjectSecurity`, not `SetSecurityInfo`**: the MARTA call propagates inheritable entries to
    a directory's existing children (slow, and a surprise); the kernel call sets the one object. ⚠️ **And it
    IGNORES `PROTECTED_DACL_SECURITY_INFORMATION`** (measured, KR-99): given that flag alone it returns TRUE and
    leaves an inherited list unprotected, while the descriptor's `SE_DACL_PROTECTED` bit alone protects it. So the
    seam sets the bit and passes no flag (`0.9.456`).
  - **An existing file is given the list of ITS owner and group**, read from the file, not the caller's —
    `chmod` semantics. A new file names the caller's token user as owner explicitly, so an elevated
    administrator's file belongs to the user and not to Administrators (the token's default owner). An
    existing file the caller may write but not re-list (a shared file someone else owns) is accepted only when
    its list already reads back as exactly the bits asked for — what POSIX does, where the `fchmod` is skipped
    when nothing would change and refused to a non-owner otherwise. An owner's list, by contrast, is written
    whole even when the bits already match, so an entry no bit expresses — an Administrators grant — does not
    survive the owner's `openWith` or `setPermissions`.
  - **The group maps weakly.** A file's group is usually the machine's "None" (or "Domain Users"), which every
    local user is in, so group bits are close to other bits here. When a token's primary group IS the user
    (a service running as SYSTEM), there is no separate group entry and the group bits echo the owner's.
  - **Read-back**: owner bits come from entries naming the owner or an every-user group (Everyone,
    Authenticated Users, Users), deny before allow, in list order, as Windows' own access check decides. A
    FILE's DOS read-only attribute clears every write bit, and `setPermissions` clears the attribute when it
    grants any write bit; a directory's is left alone both ways, because Windows does not honor it there
    (Explorer sets it to mark a customized folder). A list this process may not read (another user's private
    file) falls back to the CRT's `st_mode`.
  - `tools/check-windows-acl.sh` (Windows only) reads the result back through Windows itself — SDDL via
    PowerShell's `Get-Acl`, so no locale renames "Everyone" — and requires exactly owner + SYSTEM for a private
    file, a private directory and an existing file given a private list; a deny entry that keeps the owner out of
    `0o077`, by Windows' own access check; and that Win32-OpenSSH loads a private key kama wrote and refuses the
    same bytes at `0o644`. ⚠️ It asks System32's `ssh-keygen` by full path: msys2's and Git Bash's are MSYS
    builds, which skip the key check on a `noacl` mount and accept anything.
  - **Verified on Windows (KR-99), 2026-09-27, `0.9.454`–`0.9.456`,** on a native x86-64 Windows 11 26200 box as a
    UAC-filtered administrator at medium integrity: `tests/fs_permissions.kama` and `fs_permissions_api` pass (42),
    as do the whole suite and every guard. A private file is `D:P(A;;0x1f019f;;;<owner>)(A;;FA;;;SY)` — the owner's
    read, write and control rights, nothing to execute. A `0o077` file leads with `(D;;CCDCLCSWRPWP;;;<owner>)` —
    the six data rights, none of the control ones — and the owner's read of it is refused although Everyone may
    read. The token's primary group (`None`, `…-513`) is accepted as a new file's group. And Win32-OpenSSH 9.5p2
    loads the key, the case the row was filed for. Still never run: the DOS read-only attribute (nothing kama
    writes sets it), the shared-file branch (it needs a second account) and a descriptor over 4 KB
    (`kama__sd_mode_big`).
  - ⚠️ **A plain create's bits are its DIRECTORY's, so where a test runs decides them.** This checkout, under a
    user profile, hands a new file entries for the owner, SYSTEM and Administrators only; msys2's `/tmp` adds Users
    and an Authenticated-Users Modify grant; CI's `D:\a` workspace hands out something else again.
    `fs_permissions_api` asserted POSIX umask bits of a plain create — the owner reads and writes, nobody else
    writes — and passed here, then failed CI's Windows leg at `0.9.457`; like `fs_umask.d`, that half is POSIX-only
    now. A test that asserts a Windows file's bits must set them (`openWith`, `createDirWith`, `setPermissions`).
  - **`Metadata.owner`/`group` are the descriptor's SIDs (`0.9.522`)** — `Optional`s, read by the same
    `GetFileSecurityW`/`GetKernelObjectSecurity` call that yields `permissions`, and `None` only where that call is
    refused (another account's private file). A link's own owner comes from opening the reparse point itself
    (`FILE_FLAG_OPEN_REPARSE_POINT`, `READ_CONTROL` only); a pipe's or a console's from its handle. ⚠️ **A new file's
    owner is the token's DEFAULT owner, not always the user:** an administrator running elevated (CI's runner) owns
    what it creates as `BUILTIN\Administrators` (`S-1-5-32-544`), so `tests/fs_owner.kama` accepts either. Still
    never run on Windows when written: all of it — the fixture cross-builds (`zig cc`), and CI is its first run.
  - ⚠️ **`Get-Acl`'s SDDL is not the order on disk.** It lists deny entries first and then sorts by SID, so SYSTEM
    (`S-1-5-18`) prints before a user's `S-1-5-21-…` whatever order the list holds. kama writes deny entries,
    owner, group, Everyone, SYSTEM; read the descriptor in C
    (`ConvertSecurityDescriptorToStringSecurityDescriptorW`) when the order is the question.
- **`kama publish` reads the committed bytes through a binary pipe — measured (KR-99, `0.9.455`).** `git cat-file
  --batch`, fed through a cmd.exe `<` redirect and read with `_popen(…, "rb")`: the golden package's sha256 is the
  one macOS and Linux produce (`check-packages` 26i), and a committed CR and Ctrl-Z ship intact (26n). Only 26n can
  tell — against a compiler built with `"r"` every other publish case passed, the golden included, and 26n failed,
  because a text-mode read folds CRLF to LF and stops at 0x1A.
- **A request to stop is a console event, and a parent can send a child exactly one of them** (`0.9.1409`).
  `GenerateConsoleCtrlEvent` takes a process GROUP: Ctrl+Break reaches the group named, and Ctrl+C cannot be limited to one.
  So `terminate()` is Ctrl+Break, only for a child in a group of its own, and `Unsupported` for another or from a parent with no
  console. kama never sends it to a group it has seen end, whose id may be another's by then. **A Job Object's
  `ActiveProcesses` does not say that it has ended:** a process leaves its job a moment after a wait on it has returned (up
  to 2 ms measured, on a loaded box), and through `0.9.1522` `terminateGroup()` could answer `Ok` for a group with nobody
  left. kama opens each process the job lists and asks whether it has ended. A handler
  (`SetConsoleCtrlHandler`) runs on a thread the system makes, and for a close, a logoff or a shutdown its return ends the
  process, so kama's does not return from those. mingw 11's `werapi.h` does not compile on its own, so a cross build with
  Debian's mingw needs a stand-in for that one header; msys2's is fine.
- **`rmdir /s /q` cannot delete a FILE,** where POSIX's `rm -rf` deletes either — and the driver's `rmRfCmd` is
  exactly that here. Twelve call sites handed it a file, so until `0.9.455` every url or registry install left its
  download (`.tmp-<pid>-<name>.tgz`) in the package store, and every `kama publish --key` its `.sig` beside the
  registry. A file is `remove(osp(…))`; `check-packages` asserts that nothing `.tmp-*` survives.
- **A child's piped streams are a named pipe pair, and an end handed out goes through a relay thread** (KR-3 step 8,
  `0.9.902`). The parent's end is overlapped, so a fiber parks on it, and the child's is synchronous;
  `\\.\pipe\kama-<pid>-<n>-<random>`, made again under a new name if another process holds it. An overlapped end
  cannot be turned synchronous: `ReOpenFile` and `FileModeInformation` are both refused on a pipe (measured), and
  `ReadFile`'s documentation calls such a handle broken under a reader that passes no OVERLAPPED. So
  `intoDescriptor()` and `duplicateDescriptor()` put an anonymous pipe in its place, under the same descriptor number,
  and a thread copies between the two until either side ends, as Rust's std does. A child's OWN standard streams are
  still synchronous, so a kama child reading its stdin on a fiber holds its core (`proc_fiber_pipe` case 128).
- **`TransmitFile` runs two at a time on a client edition, machine-wide** ("the third request will wait until one of
  the previous requests is completed"; measured, two of four moving after 300 ms). So `sendFile` copies on Windows 10
  and 11, and sends zero-copy only on a server edition (`0.9.903`), which is what CI's runner is: CI tests the zero-copy
  path and a desktop box the copy. `fiber_sched`'s checks 45–47 call the zero-copy send directly, so a desktop tests it
  too, one copy at a time as the suite runs it. Eight copies at once wedge a desktop: check 45's reader gives up after
  500 ms with nothing, its queued 64 MiB send never finishes, and every other process's `TransmitFile` waits behind it.
  Four more of its facts, all measured: it moves the file's position, and refuses (WSAEINVAL) a range the position
  has passed; it refuses a count running past the end of the file, where 0 means "to the end"; on a socket made
  without `WSA_FLAG_OVERLAPPED` it holds the thread for the whole count even when given an OVERLAPPED; and once
  cancelled, the socket refuses every later send (WSAECONNABORTED). kama seeks around each call, cuts the count at the
  end, copies on a synchronous socket (its `FileModeInformation` says so), and answers a write deadline with `TimedOut`
  on a stream then fit only to close.
- **A fiber's wait on any handle is a wait completion packet into its scheduler's port** (`0.9.900`–`0.9.903`): the
  scheduler's high-resolution timer, a child's process handle, a pipe operation's event, a `TransmitFile`'s. The packet
  calls are `ntdll`'s, reached through `GetProcAddress` as Microsoft Learn says. A port refuses to be a packet's target,
  so a `Poller` cannot nest in a scheduler that way, and `Poller.wait` on a fiber waits for KR-3 step 7's pool.

## Where the remaining work is

**The suite is green here: 1583 passed, 0 failed** (`./run_tests.sh`, ~1819 s — 1409 s of fixtures after
410 s of guards; measured 2026-09-06 at 0.9.209), and the `windows-test` CI leg is no longer
`continue-on-error`. Windows is a supported platform, not a
best-effort one, and a program kama builds here is distributable as it stands.

⚠️ **Building `kama.exe` needs `windres`** (binutils) since `0.9.219`, for the manifest. The msys2 clang
package depends on it transitively (clang → gcc → binutils), so the install line at the top of this page
is still complete; a toolchain assembled some other way fails the build loudly at the `.res.o` step.

**What shape a Windows *application* is, as opposed to a Windows console tool**, used to be two open
entries here. One has shipped:

- **Subsystem — SHIPPED.** A GUI program asks for it; console stays the default. See
  [targets.md § Subsystem](../targets.md#subsystem) for the full surface.

  ```sh
  kama build game.kama -o game.exe --target WINDOWS                      # PE32+ executable (console)
  kama build game.kama -o game.exe --target WINDOWS --subsystem windows  # PE32+ executable (GUI)
  ```

  ⚠️ **It needed no Windows machine to build or to guard** — `file` reads the PE subsystem field
  directly, so `tools/check-target.sh` builds both ways and asserts the word in parentheses. Worth
  knowing before scheduling anything else here around hardware. Three things make that work, and each
  cost a wrong turn:

  * **`zig cc` is the cross toolchain.** The driver resolves it for any non-host target
    (`resolveCCompiler`, `kama.driver.cpp`), and it brings its own `lld`, which is what accepts
    `--subsystem`. Apple's `ld` does not — a hand-rolled `clang --target=aarch64-windows-gnu` fails with
    `unknown options: -Bdynamic`, which looks like a flag problem and is a *linker* problem.
  * ⚠️ **`--cc <override>` suppresses the target triple.** The driver assumes an explicitly named compiler
    knows its own target, so an override must supply `-target <triple>` itself.
  * ⚠️ **`kama: built <path>` does not prove a file exists.** The driver reports success on the C
    compiler's exit status without stat-ing its own output, so a `--cc` that silently produces nothing
    still prints "built". Any guard that goes through `--cc` must assert on `file` output, never on the
    build message.

  ⚠️ **The one part a cross-build cannot check — VERIFY THIS ON REAL HARDWARE.** A GUI-subsystem process
  gets no console, so `kama_args_init` (`include/kama_runtime.h`) calls
  `AttachConsole(ATTACH_PARENT_PROCESS)` and rebinds the standard streams so `print` still reaches a
  terminal that launched it. Building proves it compiles and links; only a Windows host proves it
  *works*. Two specific things to confirm, because both were reasoned rather than measured:

  * **It is the FILE DESCRIPTORS that must be rebound, not `stdout`/`stderr`.** `print` goes through
    `kama_raw_write` → `_write(fd, …)` and never touches a `FILE*`, so the obvious
    `freopen("CONOUT$", "w", stdout)` fixes a stream kama does not use and leaves `print` silent. The
    code opens `CONOUT$`, wraps the HANDLE with `_open_osfhandle`, and `_dup2`s it over fd 1 and 2 —
    plus `SetStdHandle`, since the CRT fd and the Win32 std handle are independent namespaces.
    (The ROADMAP prose specified `freopen`; it was wrong, for this reason.)
  * **Double-clicked from Explorer there is no parent console**, `AttachConsole` fails, the rebind is
    skipped, and output is discarded — which is the correct behaviour, but confirm it does not hang or
    crash.

- **The filesystem and process seam is UTF-16 at the edge — SHIPPED `0.9.217`.** Every path, command
  line, environment block and cwd that `include/kama_os.h` hands to Windows is converted UTF-8 → UTF-16
  immediately before a `W` call (`kama__wide` / `kama__wpath`), and a name coming back (`readDir`, the
  inherited environment) is converted the other way. No `A` function and no narrow CRT path call remains
  in that header. That is the [utf8everywhere.org](https://utf8everywhere.org/) prescription, which is
  kama's stance (`lib/std/path/path.kama:6-7`), and what Rust, Go, Zig, .NET and libuv all ship. A path
  whose ABSOLUTE form passes 248 characters is normalized by `GetFullPathNameW` and given the `\\?\` prefix,
  so the `MAX_PATH` ceiling is gone without asking the user for a registry setting.
  `tools/check-long-path.sh` and `tools/check-path-unicode.sh` hold both halves down. They were landed RED
  first (exit 2 and exit 12), which is the observation that they guard anything.
  - ⚠️ **The length that counts is the absolute form's.** Win32 makes a relative path absolute against the
    working directory, and MAX_PATH applies to the result. Until `0.9.1180` both seams judged the path as
    written. So a relative path under 248 whose absolute form passed 260 still failed: from a 195-character
    directory, `writeText(path: "s/<70 characters>")` answered `NotFound`, and `kama build c/<69
    characters>.kama` could not open its input.
  - **The rule now is Rust's `get_long_path`.** Only a path that is already absolute (`X:\`, `X:/`, `\\`,
    `//`) is judged as written. Every other path is made full first, and goes to Win32 as written only when
    that full form is short too.
  - The guard's cases B and C hold this down, from a 205-character directory, for the runtime and for the
    compiler. They were landed RED first (exit 2, "cannot open input file").
  - It costs a short relative path one `GetFullPathNameW`, which sits inside the noise of the call it
    precedes (an `exists()` measured 20.8 µs relative against 20.4 µs absolute, ±1.5 µs between rounds).
  - The line stays at 248, not Rust's 247. An absolute, unprefixed 247-character directory is created with
    `LongPathsEnabled=0` (measured 240–252, `0.9.1179`).

  ⚠️ One thing this did NOT close, and it is a **non-goal** rather than pending work:
  **`CreateProcessW`'s cwd and executable stay ≤ 260** — a Win32 limit, not a seam limit (below), so
  nothing kama does can lift it. `std::process` says what answers the need in `Command.cwd`'s own doc
  comment: hand a child absolute paths rather than a deep `cwd()`.

- **The compiler itself is UTF-8 and long-path clean — SHIPPED `0.9.219`.** The other side of the same
  boundary: `kama.exe`'s own argv, the manifests and sources it reads, the directories it lists for
  module discovery, the output directory it creates, the C it writes and the compiler command lines it
  runs. Held by `tools/check-compiler-path.sh`, a kama-spawns-kama guard (the shell cannot pass a
  non-ASCII argument — below) that builds and RUNS a two-module project under `日本語-Привет`, under a
  330-character directory, under both, and with a non-ASCII output name — and, since the junction fix
  below, installs and builds through a **path dependency** at a 327-character project, with a short-path
  control beside it. Landed RED first: exit 14,
  `kama: …\???-??????\kama.json does not exist`. Then it went RED four more times before it was green,
  each at the next ceiling — the record below is in that order. **None of it is "go wide"**:
  `<windows.h>` cannot enter the driver's TU (its token enum collides), and measured, it never needed to.

  * **Encoding is the manifest** (`src/kama.manifest`, embedded by `windres` via `src/kama.rc` in the
    Makefile's MINGW branch): the process ANSI code page is UTF-8, so the narrow CRT and every `A` call
    see kama's bytes with zero call-site changes. Windows 10 1903+; older keeps the old behaviour.
  * **Length is the `\\?\` prefix, applied at the OS edge only** — `osp()` in `kama.driver.cpp` wraps
    the argument of every `fopen`/`ifstream`/`stat`/`_mkdir`/`remove`/`rename`, and nothing stored or
    compared ever carries it. Same rule (248, judged on the absolute form) and normalization as the runtime's
    `kama__wpath`, in `src/kama.winpath.cpp`, the one TU under `src/` that includes `<windows.h>`.
  * **Directory listing is `FindFirstFileW`**, because `opendir` on such a path lists the WRONG directory
    (below). `listDir` replaced all seven `opendir` loops.
  * **The `-j` pool no longer writes `.bat` files.** cmd.exe parses a batch FILE in the console code page
    (below), so the manifest could not have saved it; the line goes to `CreateProcessW` verbatim.
  * **The linker and the archiver get 8.3 aliases.** GNU `ld` and `ar` ANSI-decode their argv and cannot
    open a non-ASCII path in either direction, and cmd.exe's `>out 2>err` redirections stop at MAX_PATH
    (both below); clang's own compile step has neither limit. `toolPath()` spells every object, the `-o`
    and the two redirections by the 8.3 alias of the longest existing prefix when the path is non-ASCII
    or 248+ characters once absolute, and byte-for-byte otherwise. A non-ASCII OUTPUT NAME has no alias yet (the file
    does not exist), so it is linked under an ASCII stand-in in the same directory and renamed into place.
  * **Two spellings of the verbatim prefix are stripped** — `\\?\`, which `GetFinalPathNameByHandle`
    always answers in (`absolutePath`), and `//?/`, which is what **msys2 hands a native child for a long
    POSIX argument** and what `cygpath -m` prints for one (measured: `kama build /tmp/<319 chars>/kama.json`
    arrived as `//?/C:/msys64/tmp/…`; `cliPath()` strips it at the operand). The kernel recognizes neither
    with forward slashes inside, and a lexical join collapses the second to `/?/`, which names nothing.
  * ⚠️ **The DEPENDENCY LINK is made with `FSCTL_SET_REPARSE_POINT`, not `cmd /c mklink /J`** — fixed
    `0.9.303`, and the one place the reasoning above was applied and turned out not to hold. `kama pkg
    install` materializes `.kama/deps/<name>`, a junction on Windows, and this call had been reasoned safe
    on the grounds that `osp()` wraps it "like everything else". It does not: **`osp()` applies at the
    Win32 file-call edge and can do nothing for a command line handed to a shell**, and cmd.exe is
    MAX_PATH-bound however the path is spelled. A path dependency under a 265-character project failed
    with `The system cannot find the path specified.` / `kama pkg install: cannot link dependency`, while the
    byte-identical project at a short path linked fine. `kama_win_make_junction` (`kama.winpath.cpp`) now
    does it with `CreateDirectoryW` + `DeviceIoControl`, taking the verbatim spelling and spawning no
    process; replacement is `RemoveDirectoryW`, which on a junction removes the LINK and never the
    target's contents, and on a real non-empty directory fails, which is the outcome wanted.

    ⚠️ **Two alternatives rejected, so neither is re-proposed.** A directory **symlink** needs
    `SeCreateSymbolicLinkPrivilege` (Developer Mode or elevation), which an ordinary `pkg install` cannot
    require — that is why a junction was chosen originally, and "just use a symlink" is not the answer.
    The **8.3 alias** (`kama_win_shortpath`, the trick `toolPath()` uses for `ld`/`ar`) is wrong *here*
    specifically: a junction STORES its target, so the reparse point would permanently hold
    `C:\MSYS64~1\…` and every later "which package owns this path?" comparison would see the alias — and
    8dot3 creation can be disabled per volume, where that helper returns its input unchanged and the fix
    would silently not apply. `DeviceIoControl` has neither problem.

  What is deliberately NOT covered, each a settled verdict rather than pending work: starting an
  executable past MAX_PATH (`CreateProcessW`, below — the guard runs its deep cases from a second build
  into a short directory); and a non-ASCII `%TEMP%`, which breaks clang's own single-invocation link with no kama path
  involved at all (below). Two more are **genuinely optional** rather than non-goals, and each is a small
  known edit if it is ever reported: `selfExePath` and `relativizeToCwd` keep 260-byte buffers
  (`_get_pgmptr` / `getcwd` into `PATH_MAX`) — a process cannot *have* a cwd past 260 without the registry
  opt-in kama does not ask for, and the second is cosmetic (`kama: built .`); the first would be one
  `GetModuleFileNameW` sizing loop in `src/kama.winpath.cpp`. And `longPathAware` in the manifest is a
  **non-goal**: it does nothing unless the machine's `LongPathsEnabled` registry flag is set, which the
  `\\?\` prefix makes unnecessary, and a behaviour that switches on a setting nobody is asked to change is
  exactly the implicit path [GOALS.md](../GOALS.md) rejects.

  **`args()`, `env()` and `programPath()` followed in `0.9.218`** (`include/kama_runtime.h`): the CRT's
  `main` argv, `getenv` and `_get_pgmptr` are the ANSI re-encodings of the process's UTF-16 command line,
  environment and image path, so the runtime re-reads the command line through `GetCommandLineW` and splits
  it itself (`kama__cmdline_split`), and the other two go through `GetEnvironmentVariableW` / `GetModuleFileNameW`
  (**since `0.9.385` the split runs on the FIRST `args()`/`programName()`, not at startup, and not through
  `CommandLineToArgvW`** — that one allocated before `main`, through the funnel AND through `LocalAlloc`, so a
  declared `@globalAllocator` lost two slots to it and a `--no-heap` program allocated at startup; KR-73.
  `tools/check-winargv.sh` diffs the splitter against `CommandLineToArgvW` on 31 cases, Windows only.)
  (⚠️ not `_wget_pgmptr`: it is declared in `<stdlib.h>` and absent from mingw-w64's UCRT import
  library, so it fails at LINK — after the whole program compiled). ⚠️ No
  bash guard can witness this half: msys2 converts a native child's arguments through the ANSI code page
  before kama sees them (the two path guards keep their names out of argv for that reason). It was
  verified by hand from PowerShell — a native launch passes UTF-16 argv — with a program that prints the
  bytes of `args().get(at: 0)`, `env(name: …)` and `programPath()` given `日本語`, `Привет😀` and a
  directory named `日本語`.

  ⚠️ **`<wchar.h>` is not includable from `kama_os.h`.** It pulls in `<stdio.h>`'s `stdout` macro, which
  breaks every emitted function with a parameter of that name (`std::process::Output.make` has one). `wcslen`
  is reachable through `<string.h>` on UCRT, and that is all the seam needs.

  The measurements the design rests on, probed here 2026-09-06 (msys2 UCRT64, clang 22.1.8,
  `LongPathsEnabled = 0`), with a negative control on every case — every unprefixed `_w*` call past 260
  failed, as it must for the rest to mean anything:

  * `CreateFileW` / `CreateDirectoryW` / `DeleteFileW` / `GetFileAttributesW` / `FindFirstFileW` all
    work past `MAX_PATH` with a `\\?\` prefix **while the registry flag is 0** — so the prefix is
    load-bearing and the registry setting is not something a user has to be told to change.
  * `GetFullPathNameW` does `/`→`\`, collapses `.`/`..` and doubled separators, tolerates a trailing
    `*`, passes an existing `\\?\` through untouched, leaves `\\host\share\x` unprefixed, and fails on
    `""`.
  * ⚠️ **Win32 already collapses `..` lexically**, even across a junction: with `j -> outer\real`,
    `CreateFileW("j\..\sib")` finds the sibling next to `j`, not next to `real`. So normalizing with
    `GetFullPathNameW` before prefixing makes existing behaviour visible rather than changing it —
    which is the claim the whole design rests on.
  * ⚠️ **The `_w*` CRT family *does* honour `\\?\` here** (`_wopen`, `_wstat64`, `_wmkdir` probed;
    `_wunlink`, `_wrmdir` and `MoveFileExW` proven by the long-path guard's rename and teardown steps).
    The seam once kept the CRT for every file call because it sets `errno` itself. The opens no longer
    use it: `_wopen` cannot share delete, so a `File` held open blocked a `rename` or `remove` of its
    path (KR-224). Every open is now `CreateFileW` with read, write and delete sharing, handed to the CRT
    by `_open_osfhandle`, and its failure is mapped by `kama__win_path_errno`.
  * ⚠️ **Delete sharing is not enough to replace an open file.** Measured on the CI runner (0.9.709,
    `fs_open_rename_remove`): with every handle sharing delete, renaming an open file and removing it
    both work, and the name is gone at once (a new file can be created there while the old handle
    lives). But `MoveFileExW(REPLACE_EXISTING)` onto a path another handle holds open fails with
    `ERROR_ACCESS_DENIED`. `kama_rename` retries that case with `FileRenameInfoEx` and POSIX semantics,
    as Rust's `fs::rename` does.
  * ⚠️ **A listener sets no `SO_REUSEADDR` here.** On POSIX the option only lets a new listener reuse a port
    whose old connections linger in TIME_WAIT. Windows documents it as something else: a socket that sets it may
    bind a port another socket is actively listening on. So every kama listener setting it could be doubled on one
    port. Windows already rebinds a TIME_WAIT port by default, so leaving it off loses nothing; Go and Rust set it
    on Unix only. `tests/net_listen_options` holds a second bind of a live port to `AddrInUse` on every OS.
  * ⚠️ **`\\?\NUL` resolves.** The common claim that verbatim prefixing kills reserved device names is
    **false** here — it reaches the NT object-manager entry. Do not use it as an argument.
  * ⚠️ **`CreateProcessW`'s `lpCurrentDirectory` fails past 260 either way** (`GLE=267`,
    `ERROR_DIRECTORY_INVALID`), prefixed *and* unprefixed. Going wide buys `std::process` full UTF-8
    correctness for the program, its arguments, its environment and its cwd; it does **not** buy
    long-path support for the cwd or the executable. That is a Win32 limit, not a seam limit.

## The suite's wall clock, and where the time actually goes

The suite is **~1356 s** here (2026-09-12, `0.9.309`) against ~75 s in the Linux container — read the
vintage note under [Running things](#running-things) before comparing those two. It was ~1819 s on
2026-09-06; the difference is a guard-side campaign that is now finished, and what remains is inherent.

**On a native x86-64 box (2026-09-27, `0.9.456`)** — no QEMU and no x64 translation, 20 threads, `KAMA_JOBS=10` —
the suite took **1171 s** for 2114 assertions (`KAMA_SKIP_CHECKS=1 ./dev test`), its four fixture phases 838 s of it
(single-file 283, xfail 412, analysis agreement 120, multi-file 23), and `./dev check` ran all 90 guards, the heavy
ones included, in **375 s**. Those four phases took the emulated box 842 s for a smaller corpus (below), so the
emulation was not the dominant cost; what is remains unmeasured, and the Defender exclusion below is still the
untried lever. One number is this MACHINE's, not the suite's: a process start costs **~32–41 ms** here whatever it
runs — a clang-built `return 0`, a kama program and `whoami.exe` alike, launched by `CreateProcessW` on an idle box.
`proc_detach_dtor` spawns 3000 children, so it takes ~120 s, which is the fixture cap (`KAMA_FIXTURE_TIMEOUT`): it
passed at 119 s and failed at 123 s. CI's runner spawns ~6× faster (18.7 s for the same fixture at `0.9.457`). On a
box like this one, run the suite with `KAMA_FIXTURE_TIMEOUT=300` — a local setting, not a repo default.

**The phase breakdown is the thing to read before optimizing anything**, because it has repeatedly been
guessed wrong:

| phase | wall | |
| --- | --- | --- |
| single-file fixtures | 437 s | one `kama` + one `clang` each |
| xfail fixtures | 338 s | same |
| `check-*.sh` guards | 322 s | 67 guards in parallel |
| analysis agreement | 51 s | |
| multi-file fixtures | 16 s | |

So **the fixture phase is ~62% and the guards ~24%.** `kama build -j` parallelizes, but `run_tests.sh`
deliberately pins `KAMA_BUILD_JOBS=1` and fans out per fixture instead, which is correct under a
saturating fan-out. **Any future suite-speed work has to target the fixture phase** — the guard side is
spent (below). A Defender exclusion on the runner's temp dir remains the cheapest untried lever, and it
is machine configuration rather than anything the repo can ship.

### The guard-spawn campaign — finished, with numbers worth keeping

msys2 has no real `fork` and emulates it, which makes a process spawn pathologically expensive here and
made three guards spend most of their time on string handling a shell builtin does for free. Measured
idle on this box, and these ratios are **structural — portable Windows facts, unlike the seconds**:

| operation (×100) | cost | per call |
| --- | --- | --- |
| `printf \| wc -c \| tr` | 15468 ms | 154.7 ms |
| `${#var}` | 46 ms | 0.46 ms — **~336×** |
| `$(dirname …)` | 4964 ms | 49.6 ms |
| `${p%/*}` | 48 ms | 0.48 ms — **~103×** |

`check-doc-claims` (495.8 s → out of the slowest-8), `check-query` (147 s → 89 s alone; 239 s → ~167 s
in phase) and `check-lsp` (46 s → 12 s alone; 161 s → out of the slowest-8) were rewritten fork-free,
each proven byte-identical on the happy *and* failure paths. ⚠️ **A guard costs far more inside the
parallel phase than alone** (`check-lsp` 46 s → 161.5 s), because process creation is what contends —
so removing spawns helps more than an isolated measurement predicts.

⚠️ **Three substitutions that look obvious and are wrong** — each cost real time, and each is now
commented at its call site:
- **`${#var}` is not a drop-in for `printf | wc -c`.** `Content-Length` is a BYTE count and `${#}` is
  locale-aware in bash; 6 of `check-lsp`'s 116 frames carry non-ASCII, where it reports short and
  desyncs the stream. Toggle `LC_ALL=C` around the expansion (bash re-runs `setlocale` on an `LC_*`
  assignment).
- **`${p%/*}` is not a drop-in for `dirname`.** A slash-free path comes back unchanged, so a
  walk-to-root loop never terminates; `/a` yields `""` rather than `/`.
- **`case "$out" in *"$want"*)` must keep the variable QUOTED**, or `[`, `*` and `?` become globs. In
  `check-query`'s `reject` that would report a prelude leak as clean.

### ⚠️ This box cannot resolve a small wall-clock effect

Measured 2026-09-12 with `./dev check`, 68 guards, 0 failed every run: 408 s before the sweep, 346 s
after — and a **repeat of the identical post-change configuration gave 268 s**. Run-to-run spread (78 s)
exceeds the effect being measured (62 s). A tell in the same data: `check-packages` "improved" ~20 s
across those runs *without being touched*.

So **per-guard numbers reproduce and phase totals do not** — `check-query` read 168.2 s and 166.7 s on
the two post-change runs, 1% apart. Quote per-guard figures; treat any phase-wall claim as needing
interleaved A/B/A/B over several runs, or a quieter machine. This is the same caveat as the QEMU/emulation
note above, sharpened into a number.

**What is deliberately NOT being pursued**, so it is not re-proposed as unexamined: `check-packages`
(~175 s) and `check-manifest` (~120 s) are now the top guards and are **not** spawn-bound — 103 real
`kama` invocations and 67 full build+link+run respectively, at ~2.8-2.9 s each, with six text-processing
spawns in 1,185 lines and ~67 in 789. Their only lever is *fewer compiler invocations per guard*
(sharing one published registry, `kama check` where no artifact is asserted), and the arithmetic caps
that at ~147 s summed ≈ 20-30 s of suite wall — about **2%**. Genuinely optional until the guard phase
is the bound again, which it is not.
