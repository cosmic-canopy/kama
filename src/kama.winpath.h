// kama.winpath.h — the driver's Win32 edge, kept in its own translation unit.
//
// `kama.driver.cpp` cannot include <windows.h>: it is compiled in the same TU as kama.parser.hpp, whose
// token enum (BOOL, CHAR, CONST, INT8, VOID, …) collides with the Win32 typedefs and macros. For years
// that was answered by hand-declaring the two or three Win32 entry points the driver needed. The things
// below cannot be hand-declared away — FindFirstFile wants WIN32_FIND_DATA, CreateProcess wants
// STARTUPINFO — so they live here, behind narrow std::string signatures, in a file that can include
// <windows.h>. Everything the driver stores or compares stays the `/`-joined UTF-8 spelling
// absolutePath mints; what crosses into here is handed to the OS and never comes back into a comparison.
//
// The two path facts these rest on are measured in docs/platforms/windows.md § "Things that are true on
// Windows and nowhere else": a `\\?\` prefix lifts MAX_PATH for the NARROW CRT with LongPathsEnabled=0,
// and mingw's opendir on such a path silently lists the WRONG directory (the cwd), which is why the
// driver's directory listing is here and not in <dirent.h>.
#pragma once
#ifdef _WIN32
#include <string>
#include <vector>
#include <cstdint>

// The spelling to hand the OS for `p`, which is a UTF-8 path in either separator. Same policy as
// kama__wpath in include/kama_os.h: absolute and under 248 characters, or relative and under 248 once made
// absolute, `p` comes back untouched, so the common case is exactly what it was. Otherwise it is made
// absolute and normalized by GetFullPathNameW (`/` → `\`, `.`/`..` collapsed — which Win32 already does
// lexically) and given the
// `\\?\` prefix (`\\?\UNC\` for a share). A verbatim prefix arriving in EITHER spelling — `\\?\` or the
// `//?/` msys2 produces when it converts a long POSIX argument for a native child (measured) — is
// stripped and re-derived, because the kernel does not recognize the forward-slash one and does no
// normalization inside the backslash one.
std::string kama_win_ospath(const std::string& p);

// GetFullPathNameW over `p`, back as UTF-8 with backslashes and NO prefix — absolutePath's fallback for
// a path that does not exist yet (a `-o` target), where `_fullpath`'s MAX_PATH buffer used to be. Empty
// on failure.
std::string kama_win_fullpath(const std::string& p);

// The entries of directory `dir` (any separator, any length), without `.` and `..`, in the order the
// filesystem hands them back. False iff the directory could not be opened. FindFirstFileW, never dirent.
// `kinds` gets one letter an entry: `f` a file, `d` a folder, `l` a reparse point (a link, or a file not downloaded yet).
bool kama_win_listdir(const std::string& dir, std::vector<std::string>& names, std::string* kinds = nullptr);

// When the file or folder last changed in any way (its content, its name, its attributes), on its file system's clock: the
// later of NTFS's change and write times. 0 if it cannot be asked.
uint64_t kama_win_changed(const std::string& path);

// A short, all-ASCII spelling of `p` — its 8.3 alias — for a tool that can read neither a Unicode nor a
// long one. GNU ld and ar (binutils, what mingw-w64 clang links with) ANSI-decode their argv, so any
// non-ASCII path they are given, input OR output, is `???` and "Invalid argument"; and cmd.exe, which
// carries the `-j` pool's `>out 2>err` redirections, stops at MAX_PATH (both measured: clang's own
// compile step, being LLVM, is fine in every direction and at any length — the linker, the archiver and
// the shell are the narrow programs). A path that is ASCII and under 248 characters once absolute comes back
// byte-for-byte. Otherwise the longest EXISTING prefix is shortened (an alias exists only for a name
// that does; a `-o` target's directory exists, its file does not yet) and the rest is appended
// unchanged, with `/` separators like the rest of the driver.
//
// ⚠️ THE ALIAS IS CHECKED, NOT ASSUMED, AND THERE IS A SECOND ROUTE BEHIND IT. 8dot3 creation is a
// per-volume setting that is OFF by default on every non-system volume of a Windows Server — the GitHub
// runner's `D:`, where CI's temp lives. GetShortPathNameW does not fail there: it returns the long name
// for any component that has no alias, so the answer came back still non-ASCII and ld was handed `???`.
// A result that is not ASCII-and-short is therefore rejected, and the longest existing DIRECTORY is
// stood in with a JUNCTION under TEMP instead (removed at exit; a junction, not a symlink, needs no
// privilege). `p` itself comes back only when even that cannot be done — a non-ASCII TEMP, or a
// non-ASCII FILENAME, which is the driver's `linkOut` stand-in to fix and not this function's.
std::string kama_win_shortpath(const std::string& p);

// Create (replacing any existing link) a directory JUNCTION at `linkPath` pointing at `target`, both
// absolute. False on failure, leaving nothing behind. Uses the filesystem call (FSCTL_SET_REPARSE_POINT),
// so it honours `\\?\` and works past MAX_PATH — unlike the `cmd /c mklink /J` it replaced, which could
// not link a dependency under a 265-character project at all. See the comment on the definition for why
// neither a directory symlink nor an 8.3 alias is the answer here.
bool kama_win_make_junction(const std::string& target, const std::string& linkPath);

// The target a directory JUNCTION at `linkPath` stores, whether or not it exists; "" when `linkPath` is no
// junction. The reading half of kama_win_make_junction: how a dangling `.kama/deps` link is named.
std::string kama_win_junction_target(const std::string& linkPath);

// Whether `p` is a reparse point (a symlink, a junction), asked without following it: Windows' answer to
// `lstat` + S_ISLNK, which mingw-w64 lacks. The store's tree walk refuses one (KR-260).
bool kama_win_is_reparse(const std::string& p);

// Start `line` as a child process via CreateProcessW with the command line passed VERBATIM — no argv
// re-quoting layer — and return its process handle (for kama_win_wait), or -1. This is what the `-j`
// pool uses in place of a generated .bat: cmd.exe parses a batch FILE in the console code page (437 by
// default, measured), so a non-ASCII path in one is mojibake whatever the process code page says, while
// the same text on cmd's COMMAND LINE arrives as UTF-16 and is read correctly.
intptr_t kama_win_spawn_shell(const std::string& line);

// Wait for a process started by kama_win_spawn_shell, close the handle, return its exit code (1 if the
// wait or the query fails).
int kama_win_wait(intptr_t h);

// Put this process in a job that ends every process it starts, and theirs, when it ends (KILL_ON_JOB_CLOSE): `kama
// run` of a wasm build starts node, which starts a browser, and a harness that ends kama with TerminateProcess would
// otherwise leave both running, since Windows ends no child with its parent. False if the job cannot be made or joined.
bool kama_win_end_children_with_me();

// `kama run`'s device runner (KR-397) keeps one `adb shell` open and talks to the app through the port `adb forward`
// opens on this machine. The shell: started with `line` VERBATIM (as kama_win_spawn_shell), its stdin and stdout pipes
// of ours and its stderr ours; false if it cannot start. A read answers the bytes read, 0 at the end or on an error.
bool kama_win_spawn_piped(const std::string& line, intptr_t& proc, intptr_t& toChild, intptr_t& fromChild);
long kama_win_pipe_read(intptr_t h, char* buf, size_t n);
bool kama_win_pipe_write(intptr_t h, const char* s, size_t n);
void kama_win_pipe_close(intptr_t h);
// The port: a TCP connection to 127.0.0.1, -1 if it cannot be made. A read answers the bytes read, 0 at the end, on an
// error, or when `ms` (0: no limit) pass with nothing.
intptr_t kama_win_tcp_local(int port);
void kama_win_sock_timeout(intptr_t s, int ms);
long kama_win_sock_read(intptr_t s, char* buf, size_t n);
bool kama_win_sock_write(intptr_t s, const char* p, size_t n);
void kama_win_sock_close(intptr_t s);

// The lock a build holds on its output directory (KR-433), so two kamas building one project take turns. `kama_win_lock_open`
// opens `path`, creating it, and answers -1 if it cannot. `kama_win_lock` takes the file's exclusive lock (LockFileEx),
// waiting for it only when `wait`, and answers whether it holds it. Closing the handle releases the lock, and so does the
// process's end, however it ends.
intptr_t kama_win_lock_open(const std::string& path);
bool kama_win_lock(intptr_t h, bool wait);
void kama_win_lock_close(intptr_t h);
#endif
