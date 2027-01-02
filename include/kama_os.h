#ifndef KAMA_OS_H
#define KAMA_OS_H

// kama OS/platform I/O bindings — the FFI boundary for `std::io` / `std::fs` / `std::net`.
//
// This header is the ONE place platform + C-preprocessor differences are absorbed, so the kama
// libraries above it stay 100% platform-agnostic. It is a *bindings layer* in the exact sense of Rust's
// `libc`, Zig's `@cImport`, or Go's `syscall`: it re-exposes the C macros (errno, htons, S_ISDIR, O_*,
// AF_INET, …) and the un-typedef'd POSIX/Winsock aggregates (`struct stat`, `sockaddr_in`, `dirent`) that
// a C-targeting language cannot name directly. Those aggregates stay OPAQUE to kama — the C compiler owns
// their platform-specific layout — and kama only ever holds `int32` file fds, `isize` socket handles, and
// scalars.
//
// Pay-for-what-you-use: this header is pulled in ONLY by a module that does `extern "kama_os.h";`, so
// non-I/O programs never `#include <sys/socket.h>`. It is included AFTER kama_runtime.h, whose
// `kama_string` / `kama_string_from_raw` it reuses.
//
// Handles: a POSIX fd is an `int`; a Windows `SOCKET` is a `UINT_PTR` (wider than int), and
// `INVALID_SOCKET` reinterpreted as `ptrdiff_t` is -1 — so a socket handle is carried as `isize`
// (ptrdiff_t) with a uniform `< 0 == error` convention on both platforms. A file fd stays `int32`.
//
// Every function is `static inline` (single-TU, unused ones are pruned) and returns the raw syscall
// result (`< 0` / a set errno = error); the kama layer maps `kama_last_error()` -> `IoError`.
//
// Windows branch: implemented — Winsock (`WSAStartup`/`SOCKET`/`WSAGetLastError`), the WIDE CRT + Win32
// (`CreateFileW` + `_open_osfhandle`/`_wstat64`/`FindFirstFileW`; a child's pipes are `CreateNamedPipeW`), and std::process (`CreateProcessW`/
// `WaitForSingleObject`/`TerminateProcess`). Every path and every string handed to the OS is converted UTF-8 -> UTF-16 at the call
// (kama__wide / kama__wpath below) and never through an `A` function. The POSIX branch below also serves
// iOS/Android/BSD and (via emscripten's POSIX shims) the wasm target's VFS.

// Restated here as well as in kama_runtime.h, for a TU that reaches this header FIRST: the macro only
// takes effect before glibc's <features.h> is read, and either header may be the one that gets there
// first. Setting it twice to the same value is free; setting it too late is silent, which is why the
// block in kama_runtime.h carries the argument and this one only points at it.
#if defined(__linux__) && !defined(_GNU_SOURCE) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif

#include "kama_runtime.h"

// A heap block that REMEMBERS its size, for this seam's own buffers whose size is not in hand where they are
// released — a wide path, a command line, an argv/envp vector and each string in it. One `size_t` header, and
// the block comes from and goes back to the allocation funnel with its exact layout, so a replacement allocator
// is never handed a guess. Private to this header: a buffer that becomes a `kama_string` is `kama_alloc(n, 1)`
// with `cap = n`, because the string releases it.
static inline void* kama__sized_alloc(size_t n) {
    size_t* h = (size_t*)kama_alloc(sizeof(size_t) + n, _Alignof(max_align_t));
    if (!h) return NULL;
    h[0] = sizeof(size_t) + n;
    return h + 1;
}
static inline void* kama__sized_zeroed(size_t n) {
    // The name is PARENTHESIZED, declaration and call: on macOS a TU that has already read <string.h> has
    // `memset` as a function-like fortify macro (`__builtin___memset_chk`), and a bare block-scope redeclaration
    // expands into a syntax error — every program including this header failed to compile there. A
    // parenthesized name is never macro-expanded and names the one real function either way.
    extern void* (memset)(void*, int, size_t);
    void* p = kama__sized_alloc(n); if (p) (memset)(p, 0, n); return p;
}
static inline void kama__sized_free(void* p) {
    if (!p) return;
    size_t* h = (size_t*)p - 1;
    kama_free(h, h[0], _Alignof(max_align_t));
}
static inline char* kama__sized_strdup(const char* s) {
    extern size_t strlen(const char*);
    size_t n = strlen(s) + 1;
    char* d = (char*)kama__sized_alloc(n); if (d) kama_copy(d, s, n); return d;
}

// A socket's mode bits, as std keeps them beside its descriptor (the socket-wait section at the end of this file).
#define KAMA_NET_PROGRAM_NB 1     // the program made it non-blocking
#define KAMA_NET_KAMA_NB    2     // kama did, to park on it or to wait out a deadline
#define KAMA_NET_DEADLINE   4     // a deadline is set
// ...and the bits a `File` keeps beside them (KR-7: kama_file_read, at the end of this file).
#define KAMA_FILE_OURS      8     // a pipe end kama made, which kama may make non-blocking to park on it
#define KAMA_FILE_SEEN      16    // what kind of descriptor it is has been looked up (fstat), and is the bit below
#define KAMA_FILE_STREAM    32    // a pipe, FIFO, socket or terminal: a fiber waits for it to be ready
#define KAMA_FILE_WRITES    64    // ...an end kama made that the program writes (a child's stdin): which way a relay copies

#if defined(_WIN32)

// ============================ Windows (Winsock + CRT) ============================
// Same function set and EXACT signatures as the POSIX branch below — the kama modules are identical on
// both platforms; only this header differs. Toolchain is mingw-w64 UCRT + clang (see release.yml). Winsock
// headers MUST precede <windows.h>; WIN32_LEAN_AND_MEAN keeps <windows.h> from pulling in the old winsock.h.
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
// ...and, in a program whose every header is kama's own or standard C (the compiler says so with
// KAMA_OWN_HEADERS_ONLY), GDI, USER and windef's `min`/`max` macros too: nothing kama calls lives there (KR-68).
// Never otherwise. <windows.h> is include-guarded, so a user's C header after this one could not get them back.
#if defined(KAMA_OWN_HEADERS_ONLY)
#  ifndef NOGDI
#    define NOGDI
#  endif
#  ifndef NOUSER
#    define NOUSER
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif
#include <winsock2.h>     // socket, bind, listen, accept, connect, send, recv, WSAStartup, SOCKET
#include <ws2tcpip.h>     // numeric-host helpers; getaddrinfo/freeaddrinfo (kama_resolve_host)
#include <afunix.h>       // sockaddr_un, SIO_AF_UNIX_GETPEERPID (Windows 10 1803+). Adds five macros, none lowercase.
// `if_nametoindex` (kama_interface_index) lives in iphlpapi.dll, linked for a Windows target, and is DECLARED here
// rather than through <iphlpapi.h>, whose chain (iprtrmib.h -> mprapi.h -> ... -> rpc.h/rpcndr.h) ignores
// WIN32_LEAN_AND_MEAN and defines 21 lowercase macros, `#define interface struct` and `hyper` among them. Any kama
// name spelled that way then breaks the C: `UdpSocket.joinMulticastV4(interface:)` failed to compile every program
// importing std::net on Windows (0.9.376). The prototype is netioapi.h's: NET_IFINDEX (ULONG) WINAPI (PCSTR).
unsigned long __stdcall if_nametoindex(const char* name);
#include <windows.h>      // FindFirstFileW / HANDLE / MultiByteToWideChar / GetFullPathNameW
#include <io.h>           // _wopen, _read, _write, _close, _wunlink
#include <direct.h>       // _wmkdir, _wrmdir
#include <fcntl.h>        // _O_*
#include <sys/stat.h>     // _wstat64, _S_IFDIR
#include <errno.h>        // ENOENT, ECONNREFUSED, ... (UCRT defines the POSIX supplemental codes)
#include <string.h>       // memcpy, strlen, wcslen (⚠️ NOT <wchar.h>: it defines a `stdout` macro that breaks a
                          //   kama parameter of that name in the emitted C)
#include <stdlib.h>       // malloc, free (dir cursor, wide-path buffers)
#include <winapifamily.h> // WINAPI_FAMILY_PARTITION, in the Windows SDK and mingw-w64 alike

// The console's Win32 (KR-463). A program built with `WINAPI_FAMILY=WINAPI_FAMILY_GAMES`, as Microsoft's Xbox toolchain
// builds one, sees the SDK's Games partition, which declares no access lists, security identifiers or tokens, no symbolic
// links, no registry and no job objects: measured 2026-12-08 against SDK 10.0.26100, those 30 functions are all this
// runtime calls that the partition lacks. Each helper that needs one is desktop's alone. On the console its call answers
// ENOSYS (`IoErrorKind::Unsupported`), as a wasm build's file lock does, and a stat reports what it reports on desktop for an
// access list this account may not read: no owner, and the nine bits from the read-only attribute.
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#  define KAMA__WIN_DESKTOP 1
#else
#  define KAMA__WIN_DESKTOP 0
#endif

// ---- errno / last-error ----------------------------------------------------
// Windows splits errors: CRT file ops set `errno`; Winsock ops set WSAGetLastError(). The socket wrappers
// below translate the WSA code into the matching UCRT `errno` value, so kama_last_error() (== errno) is the
// single uniform source on BOTH platforms and the kama_EXXX() accessors (UCRT <errno.h>) compare correctly.
static inline int32_t kama_last_error(void)   { return (int32_t)errno; }
// A failure the seam reports, in both halves: `posix` in errno, which is what kama CLASSIFIES (the kama_EXXX()
// accessors below), and `native` — the Winsock or Win32 code, 0 when the failure is the seam's own (no memory, an
// argument it refuses) — in `_doserrno`, which is where the CRT puts the Win32 code of its own failures. So after
// ANY failure, the CRT's or the seam's, `_doserrno` holds that failure's native code and never an older one's,
// and kama_last_os_error reads it back for `IoError.rawOsError()` and its text.
static inline void kama__os_fail(unsigned long native, int posix) { _set_doserrno(native); errno = posix; }
static inline int32_t kama_last_os_error(void) { unsigned long d = 0; _get_doserrno(&d); return (int32_t)d; }
// The system's text for a native code, as UTF-8 in into[0..cap): its length, or 0 when the system has none. The
// trailing period and line break FormatMessage ends with are dropped — the text is quoted inside a sentence.
static inline ptrdiff_t kama_os_error_text(int32_t code, uint8_t* into, size_t cap) {
    if (!into || cap < 2 || code == 0) return 0;
    wchar_t w[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)code, 0,
                             w, (DWORD)(sizeof w / sizeof w[0]), NULL);
    while (n > 0 && (w[n - 1] == L'\r' || w[n - 1] == L'\n' || w[n - 1] == L' ' || w[n - 1] == L'.')) --n;
    if (n == 0) return 0;
    const int m = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, (char*)into, (int)(cap - 1), NULL, NULL);
    return m > 0 ? (ptrdiff_t)m : 0;
}
static inline int32_t kama_ENOENT(void)       { return (int32_t)ENOENT; }
static inline int32_t kama_EISDIR(void)       { return (int32_t)EISDIR; }
static inline int32_t kama_EACCES(void)       { return (int32_t)EACCES; }
static inline int32_t kama_EPERM(void)        { return (int32_t)EPERM; }
static inline int32_t kama_EAGAIN(void)       { return (int32_t)EAGAIN; }
static inline int32_t kama_EINTR(void)        { return (int32_t)EINTR; }
static inline int32_t kama_ECONNREFUSED(void) { return (int32_t)ECONNREFUSED; }
static inline int32_t kama_ECONNRESET(void)   { return (int32_t)ECONNRESET; }
static inline int32_t kama_EADDRINUSE(void)   { return (int32_t)EADDRINUSE; }
static inline int32_t kama_EINPROGRESS(void)  { return (int32_t)EINPROGRESS; }
static inline int32_t kama_ETIMEDOUT(void)    { return (int32_t)ETIMEDOUT; }
static inline int32_t kama_EHOSTUNREACH(void) { return (int32_t)EHOSTUNREACH; }
static inline int32_t kama_ENETUNREACH(void)  { return (int32_t)ENETUNREACH; }
static inline int32_t kama_EMSGSIZE(void)     { return (int32_t)EMSGSIZE; }
static inline int32_t kama_EPIPE(void)        { return (int32_t)EPIPE; }
static inline int32_t kama_EINVAL(void)       { return (int32_t)EINVAL; }
static inline int32_t kama_ESPIPE(void)       { return (int32_t)ESPIPE; }   // a seek on a pipe (KR-168)
static inline int32_t kama_EEXIST(void)       { return (int32_t)EEXIST; }   // something is already there (KR-177)
static inline int32_t kama_ESRCH(void)        { return (int32_t)ESRCH; }    // no such process — a group long gone (KR-170)
static inline int32_t kama_EMFILE(void)       { return (int32_t)EMFILE; }   // this process is out of descriptors (KR-210)
static inline int32_t kama_ENFILE(void)       { return (int32_t)ENFILE; }   // the whole system is (KR-210)
static inline int32_t kama_ENOTCONN(void)     { return (int32_t)ENOTCONN; } // a send on a connection that is gone
static inline int32_t kama_ENOSYS(void)       { return (int32_t)ENOSYS; }   // no such call here: IoErrorKind::Unsupported
static inline int32_t kama_ENOTSUP(void)      { return (int32_t)ENOTSUP; }  // ...or not on this file or socket
static inline int32_t kama_EOPNOTSUPP(void)   { return (int32_t)EOPNOTSUPP; } // (Apple numbers the two apart)
// The two codes Rust's kinds read that the UCRT's <errno.h> has no number for (KR-593): kama's own, above every
// errno the UCRT sets and below Winsock's 10000s, which kama__wsa_errno carries through as they are. No Windows call
// answers ESTALE; a full quota is WSAEDQUOT or ERROR_DISK_QUOTA_EXCEEDED.
#ifdef EDQUOT
#define KAMA__EDQUOT EDQUOT
#else
#define KAMA__EDQUOT 9001
#endif
#ifdef ESTALE
#define KAMA__ESTALE ESTALE
#else
#define KAMA__ESTALE 9002
#endif
static inline int32_t kama_ENOTDIR(void)      { return (int32_t)ENOTDIR; }
static inline int32_t kama_ENOTEMPTY(void)    { return (int32_t)ENOTEMPTY; }
static inline int32_t kama_ELOOP(void)        { return (int32_t)ELOOP; }
static inline int32_t kama_ENAMETOOLONG(void) { return (int32_t)ENAMETOOLONG; }
static inline int32_t kama_EROFS(void)        { return (int32_t)EROFS; }
static inline int32_t kama_ENOSPC(void)       { return (int32_t)ENOSPC; }
static inline int32_t kama_EDQUOT(void)       { return (int32_t)KAMA__EDQUOT; }
static inline int32_t kama_EFBIG(void)        { return (int32_t)EFBIG; }
static inline int32_t kama_EMLINK(void)       { return (int32_t)EMLINK; }
static inline int32_t kama_EXDEV(void)        { return (int32_t)EXDEV; }
static inline int32_t kama_EBUSY(void)        { return (int32_t)EBUSY; }
static inline int32_t kama_ETXTBSY(void)      { return (int32_t)ETXTBSY; }
static inline int32_t kama_E2BIG(void)        { return (int32_t)E2BIG; }
static inline int32_t kama_ENETDOWN(void)     { return (int32_t)ENETDOWN; }
static inline int32_t kama_EDEADLK(void)      { return (int32_t)EDEADLK; }
static inline int32_t kama_ESTALE(void)       { return (int32_t)KAMA__ESTALE; }

// Winsock's code as the uniform errno set — one table, for the call that failed and for a connect's SO_ERROR.
static inline int kama__wsa_errno(int e) {
    switch (e) {
        case WSAEWOULDBLOCK:  return EAGAIN;
        case WSAECONNREFUSED: return ECONNREFUSED;
        case WSAECONNRESET:   return ECONNRESET;
        // Winsock reports a send after the peer's reset as WSAECONNRESET or WSAECONNABORTED ("aborted by the
        // software in your host machine": the local stack tore the connection down on the RST), where POSIX says
        // EPIPE or ECONNRESET — the same event, so the same IoError. A send after our own shutdown(SD_SEND) is
        // POSIX's EPIPE. Unmapped, both arrived as IoError::Other: the likeliest reading of the Windows leg's
        // failure of tests/net_write_closed_peer at 0.9.477, which that fixture now names by code if it recurs.
        case WSAECONNABORTED: return ECONNRESET;
        case WSAESHUTDOWN:    return EPIPE;
        case WSAEADDRINUSE:   return EADDRINUSE;
        case WSAEINTR:        return EINTR;
        case WSAEACCES:       return EACCES;
        case WSAEINPROGRESS:  return EINPROGRESS;
        case WSAEALREADY:     return EINPROGRESS;   // non-blocking connect already in flight
        case WSAETIMEDOUT:    return ETIMEDOUT;
        case WSAEHOSTUNREACH: return EHOSTUNREACH;
        case WSAENETUNREACH:  return ENETUNREACH;
        case WSAENETDOWN:     return ENETDOWN;
        case WSAEDQUOT:       return KAMA__EDQUOT;
        case WSAEMSGSIZE:     return EMSGSIZE;
        case WSAEINVAL:       return EINVAL;
        case WSAEMFILE:       return EMFILE;         // out of sockets: accept() and socket() at the limit (KR-210)
        case WSAENOTCONN:     return ENOTCONN;       // a send on a connection the reset has already torn down
        case WSAEOPNOTSUPP:   return EOPNOTSUPP;     // not on this kind of socket: IoErrorKind::Unsupported, as on POSIX
        default:              return e;              // carried through as IoErrorKind::Other, with its code
    }
}
static inline void kama__capture_wsa(void) { const int e = WSAGetLastError(); kama__os_fail((unsigned long)e, kama__wsa_errno(e)); }

// ---- UTF-8 <-> UTF-16, at the edge --------------------------------------------
// A kama string is UTF-8 by definition (lib/std/path/path.kama), and Windows' native string is UTF-16. This
// is utf8everywhere.org's prescription, and what Rust (`maybe_verbatim`), Go (`fixLongPath`), Zig, .NET and
// libuv all do: convert ONCE, immediately before the W call, and never touch an `A` function or the narrow
// CRT — those decode a path in the process ANSI code page (so `日本語` was mojibake before it reached the
// filesystem) and stop at MAX_PATH by construction. tools/check-path-unicode.sh and tools/check-long-path.sh
// hold both halves down.
//
// Invalid UTF-8 is refused (EINVAL) rather than silently substituted: a path that is not a kama string is a
// caller bug, and a name that quietly became `?` would be the ANSI defect wearing a new coat.
static inline wchar_t* kama__wide(const char* s, int len) {   // len -1: NUL-terminated (count INCLUDES the NUL)
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, len, NULL, 0);
    if (n <= 0) { kama__os_fail(GetLastError(), EINVAL); return NULL; }
    wchar_t* w = (wchar_t*)kama__sized_alloc((size_t)n * sizeof(wchar_t));   // released by kama__wfree
    if (!w) { kama__os_fail(0, ENOMEM); return NULL; }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, len, w, n);
    return w;
}
// The read direction, as a fresh UTF-8 string from `kama_alloc(n, 1)` — `n` is `*outLen + 1` — so it may become a
// kama_string's buffer directly (cap = n). ⚠️ NTFS permits a lone surrogate in a name; it comes back as
// U+FFFD and cannot be re-opened — the same limit Rust's `to_str()` has, and not worth an OsString.
static inline char* kama__utf8(const wchar_t* w, size_t* outLen) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);   // includes the NUL
    if (n <= 0) { kama__os_fail(GetLastError(), EINVAL); return NULL; }
    char* s = (char*)kama_alloc((size_t)n, 1);
    if (!s) { kama__os_fail(0, ENOMEM); return NULL; }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    if (outLen) *outLen = (size_t)n - 1;
    return s;
}
// Releasing may clobber errno; kama_proc_spawn frees its wide strings AFTER the call whose errno it returns.
// Every wide string from kama__wide is a sized block, so this is the one release for all of them.
static inline void kama__wfree(void* p) { int e = errno; kama__sized_free(p); errno = e; }

// ---- a PATH, on the CALLER'S STACK -------------------------------------------
// A path conversion ALLOCATES NOTHING. It used to mint a heap UTF-16 string per call (and a second block
// past 248 characters), which made every `std::fs` call on Windows a heap fact — and therefore on EVERY
// target, since the no-heap walk reads both arms of an `#if` so one verdict covers them all. A path call
// that allocates on no platform now allocates on none, so `--no-heap` admits `std::fs::exists`, `stat`,
// `rename`, `remove`, `createDir`, `removeDir` and `File.open` (the directory and whole-file calls stay
// heap for reasons of their own: a DIR* cursor, an owning buffer). This is Zig's `PathSpace` shape.
// Rust, Go and .NET all keep a heap fallback for a long path, which kama cannot: a reachable allocation
// is a heap fact whether or not it is taken, so a fallback would forfeit the whole point.
//
// Measured on this seam before it was written (Windows, `0.9.408`): main and every worker thread
// (`pthread_create(&t, NULL, …)` in kama_isolate.h then — winpthreads inherits SizeOfStackReserve) get 2 MB,
// so one buffer is 3% of a stack and kama_rename's two are 6%. And it is not merely affordable, it is
// CHEAPER than what it replaces: 22 ns/op against 61 ns for the malloc/free pair, same run, `___chkstk_ms`
// present in the disassembly — 2.7x. Every Windows fs call gets that, not only a `--no-heap` build.
#define KAMA__WPATH_CAP 32776      /* NT limit 32767 + `\\?\UNC\` (8) + NUL */
typedef struct kama__wpathbuf { wchar_t w[KAMA__WPATH_CAP]; } kama__wpathbuf;   /* 65552 bytes */

// Past 248 characters (MAX_PATH minus the 12 CreateDirectoryW reserves for an 8.3 name — the threshold
// Rust and Go use) the path is made absolute and normalized by GetFullPathNameW (`/` -> `\`, `..`
// collapsed — which Win32 already does lexically, so nothing changes meaning) and given the `\\?\` prefix
// (`\\?\UNC\` for a share). Every W call here honours that prefix with LongPathsEnabled=0 (probed:
// docs/platforms/windows.md), so no registry setting is asked of the user.
//
// ⚠️ THE 248 IS THE ABSOLUTE FORM'S LENGTH. Win32 makes a relative path absolute against the working directory,
// and MAX_PATH applies to the result. A seam that judged the written length sent `s/<70 chars>` from a 195-character
// directory unprefixed, and `writeText` answered NotFound (measured `0.9.1178`). So only a path that is already
// absolute (`X:\`, `X:/`, `\\`, `//`) is judged as written. Every other path comes here, and goes to Win32 as written
// only when its full form is short too: Rust's `get_long_path`. 247 characters, absolute and unprefixed, still
// makes a directory (measured, LongPathsEnabled=0), so the line is Rust's and Go's 248 and not one lower.
//
// ⚠️ THE SCRATCH IS A SEPARATE FRAME ON PURPOSE. GetFullPathNameW does not document whether `lpBuffer`
// may overlap `lpFileName`, so converting in place would be a guess about undocumented behaviour. It
// writes into this helper's own buffer and the result is copied back, which also keeps the second 64 KB
// off the frame of every short ABSOLUTE path — the case that is ~always taken.
KAMA_NOINLINE static wchar_t* kama__wpath_long(kama__wpathbuf* b, size_t written) {
    kama__wpathbuf t;
    DWORD got = GetFullPathNameW(b->w, KAMA__WPATH_CAP - 8, t.w + 8, NULL);  // excludes the NUL on success
    if (got == 0) { kama__os_fail(GetLastError(), ENOENT); return NULL; }
    if (got >= KAMA__WPATH_CAP - 8) { kama__os_fail(0, ENAMETOOLONG); return NULL; }   // as kama__wpath says, below
    if (written < 248 && got < 248) return b->w;      // a relative path that is short once absolute goes as written
    wchar_t* start; size_t len;
    if (t.w[8] == L'\\' && t.w[9] == L'\\') {          // \\srv\share\x -> \\?\UNC\srv\share\x
        memcpy(t.w + 2, L"\\\\?\\UNC\\", 8 * sizeof(wchar_t));   // lands just before the path past its `\\`
        start = t.w + 2; len = 8 + ((size_t)got - 2);
    } else {                                           // C:\x -> \\?\C:\x
        memcpy(t.w + 4, L"\\\\?\\", 4 * sizeof(wchar_t));
        start = t.w + 4; len = 4 + (size_t)got;
    }
    memcpy(b->w, start, (len + 1) * sizeof(wchar_t));   // distinct buffers, so a copy and not a move
    return b->w;
}

// UTF-8 -> UTF-16 into `b`, returning `b->w` (never a fresh block) or NULL with errno set. Invalid UTF-8
// is EINVAL, as it was; a path too long for the NT namespace is ENAMETOOLONG — here, or once GetFullPathNameW has
// made it absolute — which Win32 would refuse anyway. Both surface as `IoErrorKind::Other` with the code in
// `rawOsError()`, which is what POSIX already does for ENAMETOOLONG.
static inline wchar_t* kama__wpath(const char* utf8, kama__wpathbuf* b) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, b->w, KAMA__WPATH_CAP);
    if (n <= 0) { { const DWORD kama_w_ = GetLastError(); kama__os_fail(kama_w_, kama_w_ == ERROR_INSUFFICIENT_BUFFER ? ENAMETOOLONG : EINVAL); } return NULL; }
    const wchar_t* w = b->w;
    const int drive = ((w[0] | 0x20) >= L'a' && (w[0] | 0x20) <= L'z' && w[1] == L':' && (w[2] == L'\\' || w[2] == L'/'));
    const int twoSep = ((w[0] == L'\\' || w[0] == L'/') && (w[1] == L'\\' || w[1] == L'/'));   // a share, a device
    if (((size_t)(n - 1) < 248 && (drive || twoSep)) || (w[0] == L'\\' && w[1] == L'\\' && w[2] == L'?' && w[3] == L'\\'))
        return b->w;                                   // the common case: no second pass, no branch taken
    return kama__wpath_long(b, (size_t)(n - 1));
}

// A Win32 failure on a path, as the uniform errno set. The rows are the file-related part of the CRT's own table
// (`__acrt_errno_map_os_error`, which `_wopen` applied), so an open answers what it did through the CRT, and every
// code Rust's `decode_error_kind` (library/std/src/sys/io/error/windows.rs) reads as a kind of its own answers that
// kind here (KR-593): a name Windows cannot hold is ENAMETOOLONG, `InvalidFilename`, where the CRT says EINVAL, and
// ERROR_WRITE_PROTECT is EROFS, where it says EACCES. Anything else is EINVAL, as the CRT's default is.
#ifndef ERROR_DIRECTORY_NOT_SUPPORTED
#define ERROR_DIRECTORY_NOT_SUPPORTED 336L
#endif
#ifndef ERROR_CANT_RESOLVE_FILENAME
#define ERROR_CANT_RESOLVE_FILENAME 1921L
#endif
static inline int kama__win_path_errno(DWORD e) {
    switch (e) {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE:
        case ERROR_BAD_NETPATH: case ERROR_BAD_NET_NAME:
            return ENOENT;
        case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: case ERROR_FILENAME_EXCED_RANGE:
            return ENAMETOOLONG;
        case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION:
        case ERROR_NETWORK_ACCESS_DENIED: case ERROR_CANNOT_MAKE:
            return EACCES;
        case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return EEXIST;
        case ERROR_TOO_MANY_OPEN_FILES:                    return EMFILE;
        case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return ENOSPC;
        case ERROR_DISK_QUOTA_EXCEEDED:                    return KAMA__EDQUOT;
        case ERROR_WRITE_PROTECT:                          return EROFS;
        case ERROR_DIRECTORY:                              return ENOTDIR;
        case ERROR_DIRECTORY_NOT_SUPPORTED:                return EISDIR;
        case ERROR_DIR_NOT_EMPTY:                          return ENOTEMPTY;
        case ERROR_CANT_RESOLVE_FILENAME:                  return ELOOP;
        case ERROR_NOT_SAME_DEVICE:                        return EXDEV;
        case ERROR_TOO_MANY_LINKS:                         return EMLINK;
        case ERROR_FILE_TOO_LARGE:                         return EFBIG;
        case ERROR_BUSY:                                   return EBUSY;
        case ERROR_SEEK_ON_DEVICE:                         return ESPIPE;
        case ERROR_POSSIBLE_DEADLOCK:                      return EDEADLK;
        case ERROR_HOST_UNREACHABLE:                       return EHOSTUNREACH;
        case ERROR_NETWORK_UNREACHABLE:                    return ENETUNREACH;
        case ERROR_CALL_NOT_IMPLEMENTED:                   return ENOSYS;   // IoErrorKind::Unsupported, as Rust reads it
        default:                                           return EINVAL;
    }
}
// ...and a CREATE_NEW's failure, which is EEXIST for anything already there, as O_CREAT | O_EXCL's is: Windows answers
// ERROR_ACCESS_DENIED when what is there is a directory, so a tar entry `d` after `d/` read as a permission error.
static inline int kama__new_errno(const wchar_t* w, DWORD e) {
    if (e == ERROR_ACCESS_DENIED) {
        const DWORD a = GetFileAttributesW(w);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return EEXIST;
    }
    return kama__win_path_errno(e);
}

// ---- files (a Win32 handle, read and written through the CRT) --------------------
// _O_BINARY is essential: Windows text mode would translate CRLF/^Z and corrupt binary data.
//
// Every open shares read, write AND delete (KR-224), as Rust's std opens every File: a path some File holds open
// can still be renamed, removed or replaced, which POSIX has always allowed. The CRT's `_wopen` shares read and
// write only, so it is not used: the file is opened by CreateFileW and handed to the CRT by _open_osfhandle, with
// the disposition `_wopen` derived from the `_O_*` flags each wrapper used to pass — the share mode is the one
// thing that changed. A NULL SECURITY_ATTRIBUTES makes the handle non-inheritable: no child inherits a file kama
// opened (KR-174, the POSIX `O_CLOEXEC` twin). A failure keeps its Win32 code for `rawOsError()`.
//
// ⚠️ Every wrapper that holds a kama__wpathbuf is KAMA_NOINLINE — see the macro's note in kama_runtime.h.
// It is a stack-overflow guard, not a tuning knob: `removeDirAll` recurses per directory level, and a
// 64 KB buffer folded into that frame would blow a 2 MB stack at depth ~32, inside `rm -rf`, at runtime.
KAMA_NOINLINE static int32_t kama__open(const char* path, DWORD access, DWORD disposition, int append) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    HANDLE h = CreateFileW(w, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, disposition,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        kama__os_fail(e, disposition == CREATE_NEW ? kama__new_errno(w, e) : kama__win_path_errno(e));
        return -1;
    }
    const int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT | append);   // _O_APPEND: the CRT seeks to the end before each write
    if (fd < 0) { const int e = errno; CloseHandle(h); errno = e; return -1; }
    return (int32_t)fd;
}
static inline int32_t   kama_open_read(const char* path)   { return kama__open(path, GENERIC_READ, OPEN_EXISTING, 0); }
static inline int32_t   kama_open_create(const char* path) { return kama__open(path, GENERIC_WRITE, CREATE_ALWAYS, 0); }
static inline int32_t   kama_open_append(const char* path) { return kama__open(path, GENERIC_WRITE, OPEN_ALWAYS, _O_APPEND); }
static inline int32_t   kama_open_rw(const char* path)     { return kama__open(path, GENERIC_READ | GENERIC_WRITE, OPEN_ALWAYS, 0); }
// Create, and fail with EEXIST if anything is there already — a dangling link included (KR-177).
static inline int32_t   kama_open_new(const char* path)    { return kama__open(path, GENERIC_WRITE, CREATE_NEW, 0); }
// ---- random access (KR-168) -----------------------------------------------------------------------------------
// Only a disk file seeks: a pipe or a console answers ESPIPE, as POSIX's lseek does, rather than whatever the
// file pointer of a pipe means to Win32. `whence` 0/1/2 = from the start / the cursor / the end.
static inline HANDLE kama__seekable(int32_t fd) {
    HANDLE h = (HANDLE)_get_osfhandle((int)fd);
    if (h == INVALID_HANDLE_VALUE) return NULL;                    // errno already EBADF
    if (GetFileType(h) != FILE_TYPE_DISK) { kama__os_fail(0, ESPIPE); return NULL; }
    return h;
}
static inline int64_t kama_seek(int32_t fd, int64_t off, int32_t whence) {
    if (!kama__seekable(fd)) return -1;
    return (int64_t)_lseeki64((int)fd, (__int64)off, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END);
}
// A positioned ReadFile/WriteFile on a synchronous handle MOVES the file pointer, which POSIX's pread/pwrite never
// do. kama promises the POSIX meaning on every OS (the maintainer, 2026-10-15): the cursor is saved and put back,
// as Go's ReadAt does, so a program that mixes `read` and `readAt` behaves the same here as on Linux. What is left:
// two `File`s over ONE open file (duplicateDescriptor) used from two isolates at once can see each other's cursor
// move for the instant between — documented on `readAt`.
static inline ptrdiff_t kama__positioned(int32_t fd, void* buf, size_t n, uint64_t off, int write) {
    HANDLE h = kama__seekable(fd);
    if (!h) return -1;
    LARGE_INTEGER zero, cur; zero.QuadPart = 0;
    if (!SetFilePointerEx(h, zero, &cur, FILE_CURRENT)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    OVERLAPPED o; ZeroMemory(&o, sizeof o);
    o.Offset = (DWORD)(off & 0xffffffffu); o.OffsetHigh = (DWORD)(off >> 32);
    DWORD done = 0;
    const DWORD cnt = n > 0x7fffffffu ? 0x7fffffffu : (DWORD)n;
    const BOOL ok = write ? WriteFile(h, buf, cnt, &done, &o) : ReadFile(h, buf, cnt, &done, &o);
    const DWORD e = ok ? 0 : GetLastError();
    SetFilePointerEx(h, cur, NULL, FILE_BEGIN);
    if (!ok) {
        if (!write && e == ERROR_HANDLE_EOF) return 0;               // at or past the end: end of file, as pread says
        kama__os_fail(e, e == ERROR_ACCESS_DENIED ? EBADF : e == ERROR_DISK_FULL ? ENOSPC : EIO);
        return -1;
    }
    return (ptrdiff_t)done;
}
static inline ptrdiff_t kama_pread(int32_t fd, uint8_t* buf, size_t n, uint64_t off)        { return kama__positioned(fd, buf, n, off, 0); }
static inline ptrdiff_t kama_pwrite(int32_t fd, const uint8_t* buf, size_t n, uint64_t off) { return kama__positioned(fd, (void*)buf, n, off, 1); }
static inline int32_t kama_set_length(int32_t fd, uint64_t len) {
    if (!kama__seekable(fd)) return -1;
    const errno_t e = _chsize_s((int)fd, (__int64)len);
    if (e != 0) { errno = e; return -1; }
    return 0;
}
// A lock on the whole file (KR-221): `op` is 1 exclusive, 2 shared, 3 unlock, plus 4 for "do not wait". LockFileEx over
// every byte — MANDATORY here, so another handle's read or write of the file fails while it is held, where POSIX's
// flock is advisory. Busy is EAGAIN, which std reads as `WouldBlock`.
static inline int32_t kama_flock(int32_t fd, int32_t op) {
    HANDLE h = (HANDLE)_get_osfhandle((int)fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    OVERLAPPED ov; memset(&ov, 0, sizeof ov);
    if ((op & 3) == 3) {
        if (UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov)) return 0;
        kama__os_fail(GetLastError(), EINVAL); return -1;
    }
    const DWORD flags = ((op & 3) == 1 ? LOCKFILE_EXCLUSIVE_LOCK : 0) | ((op & 4) ? LOCKFILE_FAIL_IMMEDIATELY : 0);
    if (LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &ov)) return 0;
    const DWORD e = GetLastError();
    kama__os_fail(e, (e == ERROR_LOCK_VIOLATION || e == ERROR_IO_PENDING) ? EAGAIN : EIO);
    return -1;
}
// `_read`/`_write` take an `unsigned int` count and return an `int`, so a `size_t` cast straight down wrapped:
// 4 GiB + k asked for k bytes. One call moves at most INT_MAX; the callers loop for the rest, as for any
// short transfer.
static inline unsigned int kama__io_count(size_t n) { return n > 0x7fffffffu ? 0x7fffffffu : (unsigned int)n; }
static inline ptrdiff_t kama_read(int32_t fd, uint8_t* buf, size_t n)        { return (ptrdiff_t)_read((int)fd, buf, kama__io_count(n)); }
static inline ptrdiff_t kama_write(int32_t fd, const uint8_t* buf, size_t n) { return (ptrdiff_t)_write((int)fd, buf, kama__io_count(n)); }
static inline int32_t   kama_close_fd(int32_t fd) { return (int32_t)_close((int)fd); }
// A link to a directory (or a junction) is a directory to DeleteFileW, so `_wunlink` refuses it where POSIX's `unlink` takes any
// link. RemoveDirectoryW removes the link and not what it names, as CPython's os.unlink does; a plain directory is still refused.
KAMA_NOINLINE static int32_t kama_unlink(const char* path) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    if (_wunlink(w) == 0) return 0;
    const DWORD a = GetFileAttributesW(w), link = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY;
    return errno == EACCES && a != INVALID_FILE_ATTRIBUTES && (a & link) == link && RemoveDirectoryW(w) ? 0 : -1;
}

// ---- the current directory and a canonical path (KR-167) ----------------------------------------------------
// GetFinalPathNameByHandleW answers in the VERBATIM form, `\\?\C:\…`, which std::path cannot parse (the parent of
// `\\?\C:\` would be `\\?`) and much of Windows misreads. kama strips it — `\\?\C:\x` to `C:\x`, `\\?\UNC\srv\s\x`
// to `\\srv\s\x` — as Python's realpath, libuv, Go and .NET answer, and keeps it only where the plain path would
// name a DIFFERENT file: a component ending in `.` or a space, or a device name (`CON`, `nul.txt`), which the
// Win32 layer rewrites. Nothing is lost by it: kama__wpath re-adds the prefix itself past 248 characters, so a
// long path still opens. (Rust keeps the prefix, and the `dunce` crate exists to undo that.)
static inline int kama__win_device_stem(const char* c, size_t n) {
    size_t stem = 0;
    while (stem < n && c[stem] != '.') ++stem;
    char u[5] = { 0 };
    if (stem != 3 && stem != 4) return 0;
    for (size_t i = 0; i < stem; ++i) u[i] = (char)(c[i] >= 'a' && c[i] <= 'z' ? c[i] - 32 : c[i]);
    if (stem == 3) return !strcmp(u, "CON") || !strcmp(u, "PRN") || !strcmp(u, "AUX") || !strcmp(u, "NUL");
    return (!strncmp(u, "COM", 3) || !strncmp(u, "LPT", 3)) && u[3] >= '1' && u[3] <= '9';
}
// Strips in place; answers the new length (the old one when the prefix stays).
static inline size_t kama__strip_verbatim(char* s, size_t n) {
    size_t skip = 0; int unc = 0;
    if (n >= 8 && memcmp(s, "\\\\?\\UNC\\", 8) == 0) { skip = 8; unc = 1; }
    else if (n >= 7 && memcmp(s, "\\\\?\\", 4) == 0 && ((s[4] | 0x20) >= 'a' && (s[4] | 0x20) <= 'z')
             && s[5] == ':' && s[6] == '\\') skip = 4;
    else return n;
    for (size_t i = skip; i < n; ) {
        size_t j = i;
        while (j < n && s[j] != '\\') ++j;
        if (j > i && (s[j - 1] == '.' || s[j - 1] == ' ')) return n;
        if (j > i && kama__win_device_stem(s + i, j - i)) return n;
        i = j + 1;
    }
    const size_t lead = unc ? 2 : 0;   // `\\?\UNC\srv` -> `\\srv`
    memmove(s + lead, s + skip, n - skip);
    if (unc) { s[0] = '\\'; s[1] = '\\'; }
    s[lead + n - skip] = 0;
    return lead + n - skip;
}
// A UTF-16 answer, stripped and copied out with the grow-and-retry protocol: the full length, min(len, cap) bytes.
static inline ptrdiff_t kama__wide_out(const wchar_t* w, uint8_t* out, size_t cap) {
    size_t len = 0;
    char* u = kama__utf8(w, &len);
    if (!u) return -1;
    const size_t alloc = len + 1;
    len = kama__strip_verbatim(u, len);
    memcpy(out, u, len < cap ? len : cap);
    kama_free(u, alloc, 1);
    return (ptrdiff_t)len;
}
static inline ptrdiff_t kama_getcwd(uint8_t* out, size_t cap) {
    const DWORD n = GetCurrentDirectoryW(0, NULL);   // counts the NUL
    if (!n) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    wchar_t* w = (wchar_t*)kama__sized_alloc((size_t)n * sizeof(wchar_t));
    if (!w) { kama__os_fail(0, ENOMEM); return -1; }
    const DWORD got = GetCurrentDirectoryW(n, w);
    if (!got || got >= n) { const DWORD e = GetLastError(); kama__wfree(w); kama__os_fail(e, EINVAL); return -1; }
    const ptrdiff_t r = kama__wide_out(w, out, cap);
    kama__wfree(w);
    return r;
}
KAMA_NOINLINE static int32_t kama_chdir(const char* path) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    if (!SetCurrentDirectoryW(w)) { const DWORD e = GetLastError(); kama__os_fail(e, kama__win_path_errno(e)); return -1; }
    return 0;
}
// ---- the per-user directories (std::process, KR-266) ---------------------------------------------------------------
// The temporary directory: GetTempPath2W where it is exported (Windows 11, Server 2022, and Windows 10 with the 2025
// updates), else GetTempPathW, as Go, Rust and .NET read it. Both read %TMP%, %TEMP%, then %USERPROFILE%; they differ
// only for a SYSTEM process, which the 2 gives C:\Windows\SystemTemp. Looked up once, by name, since kama's floor is
// 1803. The answer ends in `\`, which std drops. MAX_PATH+1 characters is the most either writes.
typedef DWORD (WINAPI *kama__temppath_t)(DWORD, LPWSTR);
static inline ptrdiff_t kama_temp_dir(uint8_t* out, size_t cap) {
    static kama__temppath_t temppath;
    kama__temppath_t f = __atomic_load_n(&temppath, __ATOMIC_ACQUIRE);
    if (!f) {
        f = (kama__temppath_t)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTempPath2W");
        if (!f) f = GetTempPathW;
        __atomic_store_n(&temppath, f, __ATOMIC_RELEASE);
    }
    wchar_t w[MAX_PATH + 1];
    const DWORD n = f(MAX_PATH + 1, w);
    if (!n || n > MAX_PATH) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    return kama__wide_out(w, out, cap);
}
// A per-user folder the shell knows, for when its variable is unset: Roaming AppData (`which` 0, %APPDATA%) or Local
// AppData (1, %LOCALAPPDATA%). SHGetFolderPathW, the form that writes into the caller's buffer, since
// SHGetKnownFolderPath hands back a block of its own (see the no-heap list in kama.cemit.cpp); it is that one's
// wrapper. DONT_VERIFY names the folder without creating it or checking it exists, as a variable would. Declared
// here: <shlobj.h> pulls rpc.h's lowercase macros (`interface`), which the note above <windows.h> rules out.
__declspec(dllimport) HRESULT __stdcall SHGetFolderPathW(HWND, int, HANDLE, DWORD, LPWSTR);
static inline ptrdiff_t kama_known_folder(int32_t which, uint8_t* out, size_t cap) {
    wchar_t w[MAX_PATH];
    const HRESULT hr = SHGetFolderPathW(NULL, (which ? 0x001c : 0x001a) | 0x4000, NULL, 0, w);   // CSIDL_(LOCAL_)APPDATA | CSIDL_FLAG_DONT_VERIFY
    if (hr != S_OK) { kama__os_fail((DWORD)hr, ENOENT); return -1; }
    return kama__wide_out(w, out, cap);
}
KAMA_NOINLINE static ptrdiff_t kama_realpath(const char* path, uint8_t* out, size_t cap) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    // Opened for nothing — no read or write access — so a file anyone may see resolves; BACKUP_SEMANTICS opens a
    // directory, and a link is followed, which is what "canonical" asks for.
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) { const DWORD e = GetLastError(); kama__os_fail(e, kama__win_path_errno(e)); return -1; }
    const DWORD n = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);   // counts the NUL
    wchar_t* fw = n ? (wchar_t*)kama__sized_alloc((size_t)n * sizeof(wchar_t)) : NULL;
    const DWORD got = fw ? GetFinalPathNameByHandleW(h, fw, n, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS) : 0;
    const DWORD e = GetLastError();
    CloseHandle(h);
    if (!got || got >= n) { if (fw) kama__wfree(fw); kama__os_fail(e, fw ? EINVAL : ENOMEM); return -1; }
    const ptrdiff_t r = kama__wide_out(fw, out, cap);
    kama__wfree(fw);
    return r;
}

// ---- permissions as an access list (KR-92) --------------------------------------------------------------------
// kama's `Permissions` are the nine Unix bits on every platform; Windows keeps an access list, so the bits are
// written as one and read back from one. The mapping is Cygwin's, cut to what kama promises:
//   owner bits -> an ALLOW entry for the file's OWNER: the mapped rights, plus the rights an owner always keeps
//                 (its attributes, its access list, ownership, delete) — so an owner can always change or remove
//                 its own file, `0o000` included, as on Unix;
//   group bits -> an ALLOW entry for the file's GROUP, only when a group bit is set and the group is not the
//                 owner. ⚠️ Weak by nature: a file's group is usually the machine's "None", which every local
//                 user belongs to — documented, not pretended away;
//   other bits -> an ALLOW entry for Everyone, only when an other bit is set: an absent bit is an absent entry,
//                 and a DACL denies whatever it does not grant;
//   SYSTEM     -> full access, always. The maintainer's ruling: private is owner + SYSTEM, the smallest set that
//                 both Windows' own profile ACL and Win32-OpenSSH's key check treat as private. Administrators
//                 get no entry — they can take ownership of any file, as root reads any file;
//   DENY       -> first (canonical order), and only where a class has LESS than a broader class it is a member
//                 of: under `0o077` Everyone's grant would otherwise reach the owner. A deny names data rights
//                 only, never the control rights an owner keeps;
//   PROTECTED  -> the list inherits nothing, so a parent's inheritable entries cannot widen `0o600`.
// A plain create is untouched — it inherits its directory's list, as in every language. Only `permissions:`
// promises anything, and it is EXACT, as on POSIX: set on a new file, rewritten on an existing one, read back
// and compared. A volume that keeps no lists (FAT) fails the comparison and the call fails, rather than
// leaving a "private" file anyone can read.
//
// Everything lives in the caller's frame. `--no-heap` reads this text on every target (the no-heap scan sees
// both arms of the `#if`), so a LocalAlloc'd descriptor here would make `File.openWith` a heap fact on Linux
// too — which is why the MARTA calls (`SetNamedSecurityInfoW`, `GetNamedSecurityInfoW`, `SetEntriesInAclW`)
// are not used: they allocate, and <aclapi.h> defines `interface`. Every call below fills a caller buffer.
// The owner and group a file's security descriptor names, for std::fs::Metadata: a SID each, copied
// into the caller's buffers of SECURITY_MAX_SID_SIZE (68) bytes, UserId's own size. A length of 0 is "unknown",
// which kama reads as `None`. A stat that reads the descriptor anyway (for the nine bits) fills them for free.
typedef struct kama__fileids { uint8_t* owner; int32_t* ownerLen; uint8_t* group; int32_t* groupLen; } kama__fileids;
#if KAMA__WIN_DESKTOP
// The well-known SIDs the mapping names, in caller storage.
typedef struct kama__wk { BYTE world[SECURITY_MAX_SID_SIZE], auth[SECURITY_MAX_SID_SIZE],
                               users[SECURITY_MAX_SID_SIZE], system[SECURITY_MAX_SID_SIZE]; } kama__wk;
static inline int kama__wk_init(kama__wk* k)
{
    DWORD n;
    n = sizeof k->world;  if (!CreateWellKnownSid(WinWorldSid, NULL, k->world, &n)) return -1;
    n = sizeof k->auth;   if (!CreateWellKnownSid(WinAuthenticatedUserSid, NULL, k->auth, &n)) return -1;
    n = sizeof k->users;  if (!CreateWellKnownSid(WinBuiltinUsersSid, NULL, k->users, &n)) return -1;
    n = sizeof k->system; if (!CreateWellKnownSid(WinLocalSystemSid, NULL, k->system, &n)) return -1;
    return 0;
}
// A class's three bits, read back: the effective rights of the SIDs it answers for, in list order — the
// first entry to decide a right wins, allow or deny, as Windows' own access check decides.
static inline uint32_t kama__acl_class(PACL acl, PSID* sids, int nsids)
{
    DWORD allowed = 0, denied = 0;
    if (!acl) return 7u;   // no list at all: everyone may do everything
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* ace; if (!GetAce(acl, i, &ace)) continue;
        ACE_HEADER* h = (ACE_HEADER*)ace;
        if (h->AceFlags & INHERIT_ONLY_ACE) continue;
        if (h->AceType != ACCESS_ALLOWED_ACE_TYPE && h->AceType != ACCESS_DENIED_ACE_TYPE) continue;
        PSID sid = (PSID)&((ACCESS_ALLOWED_ACE*)ace)->SidStart;
        int hit = 0;
        for (int s = 0; s < nsids; ++s) if (sids[s] && EqualSid(sid, sids[s])) { hit = 1; break; }
        if (!hit) continue;
        DWORD m = ((ACCESS_ALLOWED_ACE*)ace)->Mask;
        if (m & GENERIC_ALL)     m |= FILE_ALL_ACCESS;
        if (m & GENERIC_READ)    m |= FILE_GENERIC_READ;
        if (m & GENERIC_WRITE)   m |= FILE_GENERIC_WRITE;
        if (m & GENERIC_EXECUTE) m |= FILE_GENERIC_EXECUTE;
        if (h->AceType == ACCESS_DENIED_ACE_TYPE) denied |= m & ~allowed;
        else                                      allowed |= m & ~denied;
    }
    return ((allowed & FILE_READ_DATA) ? 4u : 0u) | ((allowed & FILE_WRITE_DATA) ? 2u : 0u)
         | ((allowed & FILE_EXECUTE) ? 1u : 0u);
}
static inline void kama__sid_out(PSID s, uint8_t* out, int32_t* len)
{
    if (!out || !len) return;
    *len = 0;
    if (!s || !IsValidSid(s)) return;
    const DWORD n = GetLengthSid(s);
    if (n <= SECURITY_MAX_SID_SIZE && CopySid(n, out, s)) *len = (int32_t)n;
}
static inline void kama__sd_ids(PSECURITY_DESCRIPTOR sd, const kama__fileids* ids)
{
    if (!ids) return;
    PSID owner = NULL, group = NULL; BOOL def;
    GetSecurityDescriptorOwner(sd, &owner, &def);
    GetSecurityDescriptorGroup(sd, &group, &def);
    kama__sid_out(owner, ids->owner, ids->ownerLen);
    kama__sid_out(group, ids->group, ids->groupLen);
}
// Owner and group alone, for an object whose nine bits do not come from its list (a pipe, a console, a link
// itself). Silent on failure: a descriptor this process may not read leaves both unknown, and the stat stands.
static inline void kama__sd_read_ids(HANDLE h, const kama__fileids* ids)
{
    BYTE sd[512]; DWORD need = 0;   /* a descriptor holding two SIDs and no list: < 160 bytes */
    if (GetKernelObjectSecurity(h, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION, sd, sizeof sd, &need))
        kama__sd_ids(sd, ids);
}
// The nine bits a security descriptor grants: the owner answers through its own entries and every-user
// groups it belongs to, the group through its entry and those, and other through the every-user groups
// (Everyone, Authenticated Users, Users) alone. SYSTEM and Administrators are no class, as root is none.
// `groupIsOwner` reports the one case the bits cannot say apart (a service running as SYSTEM).
static inline uint32_t kama__sd_mode(PSECURITY_DESCRIPTOR sd, int* groupIsOwner, const kama__fileids* ids)
{
    PSID owner = NULL, group = NULL; PACL dacl = NULL; BOOL def, present = FALSE;
    kama__sd_ids(sd, ids);
    GetSecurityDescriptorOwner(sd, &owner, &def);
    GetSecurityDescriptorGroup(sd, &group, &def);
    GetSecurityDescriptorDacl(sd, &present, &dacl, &def);
    if (!present) dacl = NULL;
    kama__wk k; if (kama__wk_init(&k) != 0) return 0u;
    const int same = owner && group && EqualSid(owner, group);
    if (groupIsOwner) *groupIsOwner = same;
    PSID os[4] = { owner, (PSID)k.world, (PSID)k.auth, (PSID)k.users };
    PSID gs[4] = { same ? NULL : group, (PSID)k.world, (PSID)k.auth, (PSID)k.users };
    PSID ws[3] = { (PSID)k.world, (PSID)k.auth, (PSID)k.users };
    return (kama__acl_class(dacl, os, 4) << 6) | (kama__acl_class(dacl, same ? os : gs, 4) << 3)
         | kama__acl_class(dacl, ws, 3);
}
// A self-relative descriptor read into the caller's buffer: 4 KB holds every list kama writes and nearly
// every other; a larger one is read again in a separate frame of its own, so the common case never pays for
// the 64 KB an ACL can reach (the `kama__wpath_long` shape). -1 with errno set on failure.
#define KAMA__SD_CAP 4096
#define KAMA__SD_INFO (OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION)
typedef struct kama__sdbig { BYTE b[65536 + 1024]; } kama__sdbig;
KAMA_NOINLINE static int32_t kama__sd_mode_big(HANDLE h, const wchar_t* w, uint32_t* mode, int* groupIsOwner,
                                               const kama__fileids* ids)
{
    kama__sdbig big; DWORD need = 0;
    BOOL ok = h ? GetKernelObjectSecurity(h, KAMA__SD_INFO, big.b, sizeof big.b, &need)
                : GetFileSecurityW(w, KAMA__SD_INFO, big.b, sizeof big.b, &need);
    if (!ok) { { const DWORD kama_w_ = GetLastError(); kama__os_fail(kama_w_, kama_w_ == ERROR_ACCESS_DENIED ? EACCES : EINVAL); } return -1; }
    *mode = kama__sd_mode(big.b, groupIsOwner, ids);
    return 0;
}
static inline int32_t kama__sd_read_mode(HANDLE h, const wchar_t* w, uint32_t* mode, int* groupIsOwner,
                                         const kama__fileids* ids)
{
    BYTE sd[KAMA__SD_CAP]; DWORD need = 0;
    BOOL ok = h ? GetKernelObjectSecurity(h, KAMA__SD_INFO, sd, sizeof sd, &need)
                : GetFileSecurityW(w, KAMA__SD_INFO, sd, sizeof sd, &need);
    if (!ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER) return kama__sd_mode_big(h, w, mode, groupIsOwner, ids);
    if (!ok) { { const DWORD kama_w_ = GetLastError(); kama__os_fail(kama_w_, kama_w_ == ERROR_ACCESS_DENIED ? EACCES : EINVAL); } return -1; }
    *mode = kama__sd_mode(sd, groupIsOwner, ids);
    return 0;
}
#else
// The console keeps no descriptor a program may read: the owner and group stay unknown, and the nine bits fall back.
static inline void kama__sd_read_ids(HANDLE h, const kama__fileids* ids) { (void)h; (void)ids; }
static inline int32_t kama__sd_read_mode(HANDLE h, const wchar_t* w, uint32_t* mode, int* groupIsOwner,
                                         const kama__fileids* ids)
{
    (void)h; (void)w; (void)mode; (void)groupIsOwner; (void)ids;
    kama__os_fail(0, ENOSYS); return -1;
}
#endif
// The nine bits of a path: its access list, read back, with a file's DOS read-only attribute clearing every
// write bit (as the CRT's own `st_mode` does, and Cygwin) — a FILE's: Windows does not honor the attribute on
// a directory (Explorer sets it there to mark a customized folder), so it clears nothing there. A list this
// process may not read — another user's private file — falls back to what the CRT reports (read/write from
// the attribute, execute from the extension): an approximation, and documented as one.
static inline uint32_t kama__path_mode(HANDLE h, const wchar_t* w, unsigned short crtMode, const kama__fileids* ids)
{
    const int dir = (crtMode & _S_IFDIR) != 0, readOnly = !dir && !(crtMode & _S_IWRITE);
    uint32_t mode = 0; int same = 0;
    const int e = errno;
    if (kama__sd_read_mode(h, w, &mode, &same, ids) != 0)
        mode = ((crtMode & _S_IREAD) ? 0444u : 0u) | (readOnly ? 0u : 0222u) | ((crtMode & _S_IEXEC) ? 0111u : 0u);
    errno = e;   // the stat succeeded; an unreadable list is not its error
    if (readOnly) mode &= ~0222u;
    return mode;
}

// The kind of file a CRT `st_mode` describes, in std::fs::FileKind's order: 0 file, 1 directory, 2 symlink, 3 FIFO
// (a pipe), 4 character device (`NUL`, a console), 5 block device, 6 socket, 7 anything else. The CRT reports no
// symlink, block device or socket: a link is seen by asking for the link (kama_path_meta, follow 0).
static inline int32_t kama__file_kind(unsigned short m) {
    if (m & _S_IFDIR) return 1;
    if ((m & _S_IFMT) == _S_IFREG) return 0;
    if ((m & _S_IFMT) == _S_IFCHR) return 4;
    if ((m & _S_IFMT) == _S_IFIFO) return 3;
    return 7;
}
// A file's change time and identity, from an open handle (KR-220): `FILE_BASIC_INFO.ChangeTime` (the CRT's `st_ctime`
// is the CREATION time here), and the 128-bit id with its volume serial (`FILE_ID_INFO`, which ReFS needs), else — a
// filesystem without one, FAT — the 64-bit file index, which is the id there. FILE_ID_INFO and its class number are
// declared here rather than taken from the SDK, which hides them below `_WIN32_WINNT` 0x0602.
typedef struct kama__file_id_info { ULONGLONG kama_vol; BYTE kama_id[16]; } kama__file_id_info;
static inline int32_t kama__file_ident(HANDLE h, int64_t* outCtimeNs, uint64_t* outVol, uint64_t* outIdLo, uint64_t* outIdHi) {
    FILE_BASIC_INFO bi;
    if (!GetFileInformationByHandleEx(h, FileBasicInfo, &bi, sizeof bi)) { kama__os_fail(GetLastError(), EACCES); return -1; }
    *outCtimeNs = ((int64_t)bi.ChangeTime.QuadPart - 116444736000000000ll) * 100ll;
    kama__file_id_info ii;
    if (GetFileInformationByHandleEx(h, (FILE_INFO_BY_HANDLE_CLASS)18 /* FileIdInfo */, &ii, sizeof ii)) {
        *outVol = (uint64_t)ii.kama_vol;
        memcpy(outIdLo, ii.kama_id, 8); memcpy(outIdHi, ii.kama_id + 8, 8);
        return 0;
    }
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) { kama__os_fail(GetLastError(), EACCES); return -1; }
    *outVol = (uint64_t)fi.dwVolumeSerialNumber;
    *outIdLo = ((uint64_t)fi.nFileIndexHigh << 32) | fi.nFileIndexLow; *outIdHi = 0;
    return 0;
}
// ...and from a path: the file opened for its attributes alone (any sharing), the link itself when not following.
static inline int32_t kama__path_ident(const wchar_t* w, int32_t follow, int64_t* outCtimeNs, uint64_t* outVol,
                                       uint64_t* outIdLo, uint64_t* outIdHi) {
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), NULL);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        kama__os_fail(e, (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT : EACCES);
        return -1;
    }
    const int32_t r = kama__file_ident(h, outCtimeNs, outVol, outIdLo, outIdHi);
    CloseHandle(h);
    return r;
}

// `struct stat` stays opaque: one call folds every fact kama's `Metadata` carries into scalar out-params.
// mtime is NANOSECONDS from the UNIX epoch, so it is a `std::time::Timestamp` with no conversion at the
// kama end — `_stat64` carries whole seconds, which is the resolution Windows reports here. `outMode` is the
// nine permission bits the file's access list grants (kama__path_mode), not an access check for this process.
// `follow` 0 asks about a symbolic link (or a junction) ITSELF — its kind is Symlink, its time its own — where 1
// asks about what it points at, as `_wstat64` does. The owner and group are the SIDs the object's descriptor
// names (kama__fileids), a length of 0 where it cannot be read.
KAMA_NOINLINE static int32_t kama_path_meta(const char* path, int32_t follow, uint64_t* outSize, int32_t* outKind,
                                            int64_t* outMtimeNs, uint32_t* outMode, uint8_t* outOwner,
                                            int32_t* outOwnerLen, uint8_t* outGroup, int32_t* outGroupLen,
                                            int64_t* outCtimeNs, uint64_t* outVol, uint64_t* outIdLo, uint64_t* outIdHi) {
    const kama__fileids ids = { outOwner, outOwnerLen, outGroup, outGroupLen };
    *outOwnerLen = 0; *outGroupLen = 0;
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    if (!follow) {
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW(w, &fd);
        if (f == INVALID_HANDLE_VALUE) {
            const DWORD e = GetLastError();
            kama__os_fail(e, (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT : EACCES);
            return -1;
        }
        FindClose(f);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            && (fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK || fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT)) {
            ULARGE_INTEGER t; t.LowPart = fd.ftLastWriteTime.dwLowDateTime; t.HighPart = fd.ftLastWriteTime.dwHighDateTime;
            *outSize = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            *outKind = 2;
            *outMtimeNs = ((int64_t)t.QuadPart - 116444736000000000ll) * 100ll;   // 100 ns ticks since 1601
            *outMode = 0777u;   // a link's own bits, as POSIX shows them: access is decided at its target
            // The link's OWN owner: opened as the reparse point itself, for READ_CONTROL only.
            HANDLE lh = CreateFileW(w, READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (lh != INVALID_HANDLE_VALUE) { kama__sd_read_ids(lh, &ids); CloseHandle(lh); }
            return kama__path_ident(w, 0, outCtimeNs, outVol, outIdLo, outIdHi);
        }
    }
    struct _stat64 st; int r = _wstat64(w, &st);
    if (r != 0) return -1;
    *outSize = (uint64_t)st.st_size; *outKind = kama__file_kind((unsigned short)st.st_mode);
    *outMtimeNs = (int64_t)st.st_mtime * 1000000000ll;
    *outMode = kama__path_mode(NULL, w, (unsigned short)st.st_mode, &ids);
    return kama__path_ident(w, 1, outCtimeNs, outVol, outIdLo, outIdHi);
}
// The same facts for an OPEN file, through its descriptor — so a check and the read that follows it are about
// one file, with no time between them in which the path can be pointed elsewhere.
static inline int32_t kama_fd_meta(int32_t fd, uint64_t* outSize, int32_t* outKind, int64_t* outMtimeNs,
                                   uint32_t* outMode, uint8_t* outOwner, int32_t* outOwnerLen, uint8_t* outGroup,
                                   int32_t* outGroupLen, int64_t* outCtimeNs, uint64_t* outVol, uint64_t* outIdLo,
                                   uint64_t* outIdHi) {
    const kama__fileids ids = { outOwner, outOwnerLen, outGroup, outGroupLen };
    *outOwnerLen = 0; *outGroupLen = 0;
    struct _stat64 st;
    if (_fstat64(fd, &st) != 0) return -1;
    *outSize = (uint64_t)st.st_size; *outKind = kama__file_kind((unsigned short)st.st_mode);
    *outMtimeNs = (int64_t)st.st_mtime * 1000000000ll;
    const intptr_t h = _get_osfhandle(fd);
    *outMode = (*outKind == 0 || *outKind == 1) && h != -1 ? kama__path_mode((HANDLE)h, NULL, (unsigned short)st.st_mode, &ids)
                                                           : ((st.st_mode & _S_IREAD) ? 0444u : 0u) | ((st.st_mode & _S_IWRITE) ? 0222u : 0u);
    if (*outKind != 0 && *outKind != 1 && h != -1) kama__sd_read_ids((HANDLE)h, &ids);   // a pipe's or a console's
    if (h == -1) { errno = EBADF; return -1; }
    return kama__file_ident((HANDLE)h, outCtimeNs, outVol, outIdLo, outIdHi);
}

// The write side of the mapping above (KR-92): the bits become an access list.
#if KAMA__WIN_DESKTOP
#define KAMA__OWNER_KEEPS (READ_CONTROL | WRITE_DAC | WRITE_OWNER | DELETE | FILE_READ_ATTRIBUTES \
                           | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE)
static inline DWORD kama__acl_allow(uint32_t rwx, int isDir)
{
    DWORD m = 0;
    if (rwx & 4) m |= FILE_GENERIC_READ;
    if (rwx & 2) m |= FILE_GENERIC_WRITE | (isDir ? FILE_DELETE_CHILD : 0);
    if (rwx & 1) m |= FILE_GENERIC_EXECUTE;
    return m;
}
static inline DWORD kama__acl_deny(uint32_t rwx, int isDir)
{
    DWORD m = 0;
    if (rwx & 4) m |= FILE_READ_DATA | FILE_READ_EA;
    if (rwx & 2) m |= FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | (isDir ? FILE_DELETE_CHILD : 0);
    if (rwx & 1) m |= FILE_EXECUTE;
    return m;
}
#define KAMA__ACL_CAP 1024   /* at most six entries of < 100 bytes each */
static inline int kama__acl_build(PACL acl, uint32_t mode, int isDir, PSID owner, PSID group, kama__wk* k)
{
    if (!InitializeAcl(acl, KAMA__ACL_CAP, ACL_REVISION)) return -1;
    const uint32_t u = (mode >> 6) & 7u, g = (mode >> 3) & 7u, o = mode & 7u;
    const int groupOwn = group && !EqualSid(owner, group);
    const uint32_t ownerDeny = (g | o) & ~u & 7u, groupDeny = o & ~g & 7u;
    if (ownerDeny && !AddAccessDeniedAceEx(acl, ACL_REVISION, 0, kama__acl_deny(ownerDeny, isDir), owner)) return -1;
    if (groupOwn && groupDeny && !AddAccessDeniedAceEx(acl, ACL_REVISION, 0, kama__acl_deny(groupDeny, isDir), group)) return -1;
    if (!AddAccessAllowedAceEx(acl, ACL_REVISION, 0, kama__acl_allow(u, isDir) | KAMA__OWNER_KEEPS, owner)) return -1;
    if (groupOwn && g && !AddAccessAllowedAceEx(acl, ACL_REVISION, 0, kama__acl_allow(g, isDir), group)) return -1;
    if (o && !AddAccessAllowedAceEx(acl, ACL_REVISION, 0, kama__acl_allow(o, isDir), (PSID)k->world)) return -1;
    if (!AddAccessAllowedAceEx(acl, ACL_REVISION, 0, FILE_ALL_ACCESS, (PSID)k->system)) return -1;
    return 0;
}
// Does the handle's list already grant exactly `mode`? With one SID for owner and group, the group bits echo
// the owner's, so only the bits the list can say apart are compared. 1 yes, 0 no, -1 with errno set.
static inline int kama__mode_is(HANDLE h, const wchar_t* w, uint32_t mode)
{
    uint32_t got = 0; int same = 0;
    if (kama__sd_read_mode(h, w, &got, &same, NULL) != 0) return -1;
    const uint32_t cmp = same ? 0707u : 0777u;
    return (got & cmp) == (mode & cmp);
}
// Write `mode` onto an open handle, for the file's OWN owner and group (a file this process did not create
// may belong to someone else), then read it back and compare. -1 with errno set: EACCES when the caller may
// not change the list, EPERM when the volume kept something else.
static inline int32_t kama__apply_mode(HANDLE h, uint32_t mode, int isDir)
{
    BYTE cur[512]; DWORD need = 0;
    if (!GetKernelObjectSecurity(h, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION, cur, sizeof cur, &need)) {
        { const DWORD kama_w_ = GetLastError(); kama__os_fail(kama_w_, kama_w_ == ERROR_ACCESS_DENIED ? EACCES : EINVAL); } return -1;
    }
    PSID owner = NULL, group = NULL; BOOL def;
    GetSecurityDescriptorOwner(cur, &owner, &def);
    GetSecurityDescriptorGroup(cur, &group, &def);
    if (!owner) { kama__os_fail(0, EPERM); return -1; }   // a volume with no owners keeps no lists either
    kama__wk k; if (kama__wk_init(&k) != 0) { kama__os_fail(0, EINVAL); return -1; }
    BYTE aclbuf[KAMA__ACL_CAP];
    if (kama__acl_build((PACL)aclbuf, mode, isDir, owner, group, &k) != 0) { kama__os_fail(0, EINVAL); return -1; }
    SECURITY_DESCRIPTOR sd;
    if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION)
        || !SetSecurityDescriptorDacl(&sd, TRUE, (PACL)aclbuf, FALSE)
        || !SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    // The control bit is what protects the list. SetKernelObjectSecurity accepts PROTECTED_DACL_SECURITY_INFORMATION
    // and IGNORES it — measured (KR-99, Windows 11): on a file that had inherited BA/SY/BU/AU, the flag alone
    // returned TRUE and left the list unprotected, and the bit alone protected it. So no flag is passed.
    if (!SetKernelObjectSecurity(h, DACL_SECURITY_INFORMATION, &sd)) {
        { const DWORD kama_w_ = GetLastError(); kama__os_fail(kama_w_, kama_w_ == ERROR_ACCESS_DENIED ? EACCES : EPERM); } return -1;
    }
    const int is = kama__mode_is(h, NULL, mode);
    if (is < 0) return -1;
    if (!is) { kama__os_fail(0, EPERM); return -1; }
    return 0;
}
// The process's own user and primary group, for a NEW file's owner and group entries — named in the
// descriptor, so the owner entry matches the file's owner even for an elevated administrator, whose new
// objects would otherwise belong to Administrators.
typedef struct kama__tokid { BYTE user[256]; BYTE group[256]; } kama__tokid;
static inline int kama__token_ids(kama__tokid* t, PSID* user, PSID* group)
{
    HANDLE tok; DWORD n;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return -1;
    int ok = GetTokenInformation(tok, TokenUser, t->user, sizeof t->user, &n)
          && GetTokenInformation(tok, TokenPrimaryGroup, t->group, sizeof t->group, &n);
    CloseHandle(tok);
    if (!ok) return -1;
    *user = ((TOKEN_USER*)t->user)->User.Sid;
    *group = ((TOKEN_PRIMARY_GROUP*)t->group)->PrimaryGroup;
    return 0;
}
// Create or open a file for writing with exactly `mode`. A new file is born with its list (`CREATE_NEW` +
// the descriptor — never a create followed by a separate write, the race `chmod` has); an existing one is
// opened without truncating, given its list, checked, and only then emptied. A new file that fails the check
// is deleted. An existing file this process may write but not re-list (a shared file someone else owns) is
// accepted only when it already holds exactly `mode` — POSIX's answer too, where `fchmod` is skipped when
// nothing would change and refused to a non-owner otherwise. Hands back a CRT descriptor, as every other open
// here does.
// `how`: 0 write (an existing file is emptied), 1 append, 2 read and write (KR-168 — never emptied), 3 a NEW file
// (KR-177 — anything already there is EEXIST, never opened).
KAMA_NOINLINE static int32_t kama_open_create_mode(const char* path, uint32_t mode, int32_t how)
{
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    const DWORD access = GENERIC_WRITE | READ_CONTROL | WRITE_DAC | (how == 2 ? GENERIC_READ : 0);
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    kama__tokid t; PSID user, group; kama__wk k; BYTE aclbuf[KAMA__ACL_CAP]; SECURITY_DESCRIPTOR sd;
    if (kama__token_ids(&t, &user, &group) != 0 || kama__wk_init(&k) != 0
        || kama__acl_build((PACL)aclbuf, mode, 0, user, group, &k) != 0
        || !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION)
        || !SetSecurityDescriptorOwner(&sd, user, FALSE) || !SetSecurityDescriptorGroup(&sd, group, FALSE)
        || !SetSecurityDescriptorDacl(&sd, TRUE, (PACL)aclbuf, FALSE)
        || !SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    SECURITY_ATTRIBUTES sa = { sizeof sa, &sd, FALSE };
    int made = 1, relist = 1;
    HANDLE h = CreateFileW(w, access, share, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE && how == 3) { const DWORD e = GetLastError(); kama__os_fail(e, kama__new_errno(w, e)); return -1; }
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_EXISTS) {
        made = 0;
        h = CreateFileW(w, access, share, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED) {
            relist = 0;
            h = CreateFileW(w, access & ~(DWORD)WRITE_DAC, share, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        }
    }
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        kama__os_fail(e, kama__win_path_errno(e));
        return -1;
    }
    int bad = 0;
    if (made || !relist) {   // a new file: check what the volume actually kept; a shared one: that it already holds `mode`
        const int is = kama__mode_is(h, NULL, mode);
        if (is <= 0) { if (is == 0) kama__os_fail(0, made ? EPERM : EACCES); bad = -1; }
    } else {
        bad = kama__apply_mode(h, mode, 0);
    }
    if (!bad && !made && how == 0) {
        LARGE_INTEGER zero; zero.QuadPart = 0;
        if (!SetFilePointerEx(h, zero, NULL, FILE_BEGIN) || !SetEndOfFile(h)) { kama__os_fail(GetLastError(), EACCES); bad = -1; }
    }
    if (bad) {
        int e = errno;
        CloseHandle(h);
        if (made) DeleteFileW(w);
        errno = e;
        return -1;
    }
    int fd = _open_osfhandle((intptr_t)h, _O_BINARY | (how == 2 ? _O_RDWR : _O_WRONLY) | (how == 1 ? _O_APPEND : 0));
    if (fd < 0) { int e = errno; CloseHandle(h); if (made) DeleteFileW(w); errno = e; return -1; }
    return (int32_t)fd;
}
// A directory born with its list, checked by path; one that fails the check is removed again.
KAMA_NOINLINE static int32_t kama_mkdir_mode(const char* path, uint32_t mode)
{
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    kama__tokid t; PSID user, group; kama__wk k; BYTE aclbuf[KAMA__ACL_CAP]; SECURITY_DESCRIPTOR sd;
    if (kama__token_ids(&t, &user, &group) != 0 || kama__wk_init(&k) != 0
        || kama__acl_build((PACL)aclbuf, mode, 1, user, group, &k) != 0
        || !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION)
        || !SetSecurityDescriptorOwner(&sd, user, FALSE) || !SetSecurityDescriptorGroup(&sd, group, FALSE)
        || !SetSecurityDescriptorDacl(&sd, TRUE, (PACL)aclbuf, FALSE)
        || !SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    SECURITY_ATTRIBUTES sa = { sizeof sa, &sd, FALSE };
    if (!CreateDirectoryW(w, &sa)) {
        DWORD e = GetLastError();
        kama__os_fail(e, e == ERROR_ALREADY_EXISTS ? EEXIST : e == ERROR_PATH_NOT_FOUND ? ENOENT
              : e == ERROR_ACCESS_DENIED ? EACCES : EINVAL);
        return -1;
    }
    const int is = kama__mode_is(NULL, w, mode);
    if (is <= 0) {
        const int e = is == 0 ? EPERM : errno;
        RemoveDirectoryW(w);
        errno = e;
        return -1;
    }
    return 0;
}
// `setPermissions`: the list, on a handle opened for exactly that, and — when any class gets write — a
// file's old DOS read-only attribute cleared, since it would still refuse every write the new bits grant. A
// directory keeps its attribute: Windows does not honor it there. The attribute is cleared by path, after the
// new list has granted the owner FILE_WRITE_ATTRIBUTES, so the handle asks for no more than it needs.
KAMA_NOINLINE static int32_t kama_set_permissions(const char* path, uint32_t mode)
{
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    HANDLE h = CreateFileW(w, READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        kama__os_fail(e, (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT
              : e == ERROR_ACCESS_DENIED ? EACCES : EINVAL);
        return -1;
    }
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) { const DWORD kama_w_ = GetLastError(); CloseHandle(h); kama__os_fail(kama_w_, EACCES); return -1; }
    const DWORD attrs = fi.dwFileAttributes;
    const int isDir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const int32_t rc = kama__apply_mode(h, mode, isDir);
    const int e = errno;
    CloseHandle(h);
    if (rc != 0) { errno = e; return -1; }
    if (!isDir && (mode & 0222u) && (attrs & FILE_ATTRIBUTE_READONLY)
        && !SetFileAttributesW(w, attrs & ~(DWORD)FILE_ATTRIBUTE_READONLY)) { kama__os_fail(GetLastError(), EACCES); return -1; }
    return 0;
}
#else
// The console keeps no access list to write, so `permissions:` and `setPermissions` answer ENOSYS: `permissions:` promises
// the bits exactly, and is refused rather than kept loosely, as on a volume that keeps no lists (FAT).
static inline int32_t kama_open_create_mode(const char* path, uint32_t mode, int32_t how)
    { (void)path; (void)mode; (void)how; kama__os_fail(0, ENOSYS); return -1; }
static inline int32_t kama_mkdir_mode(const char* path, uint32_t mode)
    { (void)path; (void)mode; kama__os_fail(0, ENOSYS); return -1; }
static inline int32_t kama_set_permissions(const char* path, uint32_t mode)
    { (void)path; (void)mode; kama__os_fail(0, ENOSYS); return -1; }
#endif

// Directory creation, rename and existence. `_wmkdir` takes no mode on Windows; `MoveFileExW` with
// REPLACE_EXISTING is what makes rename overwrite as POSIX's does (plain MoveFileW fails on an existing
// destination, which would have made the same kama call behave differently per platform).
KAMA_NOINLINE static int32_t kama_mkdir(const char* path) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    return (int32_t)_wmkdir(w);
}
KAMA_NOINLINE static int32_t kama_rmdir(const char* path) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    return (int32_t)_wrmdir(w);
}
// `rename` replaces its target, as POSIX's does, even while some handle holds the target open (KR-224).
// MoveFileExW refuses that with ERROR_ACCESS_DENIED even when every handle shares delete (measured on CI by
// tests/fs_open_rename_remove), so on that error the rename is retried with POSIX semantics, `FileRenameInfoEx`
// (NTFS, Windows 10 1607+): the name moves to the new file at once and the open handles keep the old one. This is
// what Rust's std::fs::rename does. A volume without POSIX semantics refuses the retry, and the first error
// stands. FILE_RENAME_INFO and its class number are declared here, as FILE_ID_INFO is above.
//
// The one wrapper holding TWO buffers (128 KB — 6% of the 2 MB every thread gets, measured). The target converts
// straight into the rename record's name, a whole kama__wpathbuf at FILE_RENAME_INFO's `FileName` offset (20 on a
// 64-bit target, 12 on a 32-bit one), so the retry costs no third buffer. The unwind that freed the first
// conversion when the second failed is gone with the allocations.
typedef struct kama__rename_info { DWORD kama_flags; HANDLE kama_root; DWORD kama_len; kama__wpathbuf kama_name; } kama__rename_info;
KAMA_NOINLINE static int32_t kama_rename(const char* from, const char* to) {
    kama__wpathbuf bf; kama__rename_info ri;
    wchar_t* wf = kama__wpath(from, &bf); if (!wf) return -1;
    wchar_t* wt = kama__wpath(to, &ri.kama_name); if (!wt) return -1;
    if (MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) return 0;
    DWORD e = GetLastError();
    if (e == ERROR_ACCESS_DENIED) {
        HANDLE h = CreateFileW(wf, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);   // a link renames itself
        if (h != INVALID_HANDLE_VALUE) {
            ri.kama_flags = 0x1u | 0x2u;   // FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS
            ri.kama_root = NULL;
            ri.kama_len = (DWORD)(wcslen(wt) * sizeof(wchar_t));   // bytes, without the NUL
            const BOOL ok = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)22 /* FileRenameInfoEx */, &ri,
                (DWORD)(offsetof(kama__rename_info, kama_name) + ri.kama_len + sizeof(wchar_t)));
            const DWORD retry = ok ? 0 : GetLastError();
            CloseHandle(h);
            if (ok) return 0;
            if (retry == ERROR_DIR_NOT_EMPTY) e = retry;   // a directory over a non-empty one: POSIX's ENOTEMPTY, as Rust reports
        }
    }
    kama__os_fail(e, (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT
                     : e == ERROR_DIR_NOT_EMPTY ? ENOTEMPTY : EACCES);
    return -1;
}
// A symbolic link at `at` holding `original`, and a second name for an existing file (std::fs::symlink, std::fs::hardLink).
// A link to a directory must say so here, decided from what `original` names now, relative to the link's own directory (Go's
// `os.Symlink`); one to nothing yet is a file's. `original` is stored as written, so it takes no `\\?\` prefix, and its separators
// are the ones a link is read with. Developer Mode lets an unprivileged process make one (0x2, which a Windows before 1703 refuses
// as an invalid parameter, so it is retried without). Past that it is ERROR_PRIVILEGE_NOT_HELD, which is EACCES and quotes the OS's text.
#if KAMA__WIN_DESKTOP
KAMA_NOINLINE static int kama__link_target_is_dir(const char* original, const char* at) {
    kama__wpathbuf b;   // this helper's own frame, so kama_symlink's two buffers do not stack a third on it
    const int absolute = original[0] == '/' || original[0] == '\\' || (original[0] != 0 && original[1] == ':');
    int dirLen = 0;
    if (!absolute) for (const char* p = at; *p; ++p) if (*p == '/' || *p == '\\') dirLen = (int)(p - at) + 1;
    int n = 0;
    if (dirLen > 0 && (n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, at, dirLen, b.w, KAMA__WPATH_CAP)) <= 0) return 0;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, original, -1, b.w + n, KAMA__WPATH_CAP - n) <= 0) return 0;
    const DWORD a = GetFileAttributesW(b.w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
KAMA_NOINLINE static int32_t kama_symlink(const char* original, const char* at) {
    const DWORD kind = kama__link_target_is_dir(original, at) ? 0x1u : 0u;   // SYMBOLIC_LINK_FLAG_DIRECTORY
    kama__wpathbuf bo, bl;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, original, -1, bo.w, KAMA__WPATH_CAP) <= 0) {
        kama__os_fail(GetLastError(), EINVAL);
        return -1;
    }
    for (wchar_t* p = bo.w; *p; ++p) if (*p == L'/') *p = L'\\';
    wchar_t* wl = kama__wpath(at, &bl); if (!wl) return -1;
    if (CreateSymbolicLinkW(wl, bo.w, kind | 0x2u /* SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE */)) return 0;
    DWORD e = GetLastError();
    if (e == ERROR_INVALID_PARAMETER) {
        if (CreateSymbolicLinkW(wl, bo.w, kind)) return 0;
        e = GetLastError();
    }
    kama__os_fail(e, e == ERROR_PRIVILEGE_NOT_HELD ? EACCES : kama__win_path_errno(e));
    return -1;
}
#else
// The console's Win32 makes no symbolic link (no CreateSymbolicLinkW); reading one, and a hard link, are as on desktop.
static inline int32_t kama_symlink(const char* original, const char* at)
    { (void)original; (void)at; kama__os_fail(0, ENOSYS); return -1; }
#endif
KAMA_NOINLINE static int32_t kama_hard_link(const char* original, const char* at) {
    kama__wpathbuf bo, bl;
    wchar_t* wo = kama__wpath(original, &bo); if (!wo) return -1;
    wchar_t* wl = kama__wpath(at, &bl); if (!wl) return -1;
    if (CreateHardLinkW(wl, wo, NULL)) return 0;
    const DWORD e = GetLastError();
    kama__os_fail(e, kama__win_path_errno(e));
    return -1;
}
// What the path names, as POSIX's `stat` answers: GetFileAttributesW reads a link itself, so a link is opened through to what it
// names, and one that dangles is not there. A reparse point nothing can follow (an app execution alias: ERROR_CANT_ACCESS_FILE) is still something
// there, as Rust's `metadata` reads it.
KAMA_NOINLINE static int32_t kama_exists(const char* path) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return 0;
    const DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) return 1;
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_CANT_ACCESS_FILE;
    CloseHandle(h);
    return 1;
}

// ---- directory iteration (Win32 FindFirstFileW) ----------------------------
// DIR* analogue: a heap cursor holding the search handle + the pending entry (FindFirstFile already
// returns the first match). Empty string = end-of-directory; kama filters "." / ".." itself.
typedef struct kama__dir { HANDLE h; WIN32_FIND_DATAW kama_data; int pending; } kama__dir;
// The `<path>\*` search pattern is appended to the CONVERTED path, not built as a narrow string first —
// which deletes the block that form needed (and its ENOMEM bail). The buffer already reserves room: the
// prefix and NUL it is sized for are what the two extra code units come out of. `\*` after the long-path
// pass rather than before is equivalent — it used to rely on GetFullPathNameW preserving a trailing `*`,
// and now nothing has to. tools/check-long-path.sh exercises readDir at 359 characters, which proves it.
//
// This still ALLOCATES — the cursor below is a heap block, and POSIX `opendir` owns its DIR* — so
// `readDir` and `removeDirAll` remain heap facts on every target. That is honest and is asserted by
// tests/xfail/noheap_flag_fs_readdir.d.
KAMA_NOINLINE static void* kama_diropen(const char* path) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return NULL;
    size_t n = wcslen(w);
    if (n + 3 > KAMA__WPATH_CAP) { kama__os_fail(0, ENAMETOOLONG); return NULL; }
    w[n] = L'\\'; w[n + 1] = L'*'; w[n + 2] = L'\0';
    kama__dir* d = (kama__dir*)kama_alloc(sizeof *d, _Alignof(kama__dir));
    if (!d) { kama__os_fail(0, ENOMEM); return NULL; }
    d->h = FindFirstFileW(w, &d->kama_data);
    if (d->h == INVALID_HANDLE_VALUE) { const DWORD kama_w_ = GetLastError(); kama_free(d, sizeof *d, _Alignof(kama__dir)); kama__os_fail(kama_w_, ENOENT); return NULL; }
    d->pending = 1;
    return d;
}
static inline int32_t kama_dirclose(void* dirp) {
    kama__dir* d = (kama__dir*)dirp;
    BOOL ok = FindClose(d->h); kama_free(d, sizeof *d, _Alignof(kama__dir)); return ok ? 0 : -1;
}
static inline kama_string kama_dirnext(void* dirp) {
    kama__dir* d = (kama__dir*)dirp;
    kama_string r; r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0;                     // "" = end of directory
    if (!d->pending && !FindNextFileW(d->h, &d->kama_data)) return r;
    d->pending = 0;
    size_t len = 0;
    char* s = kama__utf8(d->kama_data.cFileName, &len);                          // kama_alloc(len + 1, 1), NUL-terminated
    if (!s) return r;
    r.kama_data = s; r.kama_len = len; r.kama_cap = len + 1;                                // same shape kama_string_from_raw builds
    return r;
}

// ---- a directory as a root (std::fs::Root, KR-311) ---------------------------------------------------------
// A path resolved beneath a directory HANDLE, so that no name in it can lead outside: Linux's `RESOLVE_BENEATH`
// rule, held here by the kernel's own refusal to cross a link. The name is cleaned the way Win32 cleans every
// path (so `a\..\b` is `b`, as it is to CreateFileW), then opened by ONE NtCreateFile relative to the root with
// `OBJ_DONT_REPARSE`: the kernel fails the whole open at the first symbolic link or junction
// (STATUS_REPARSE_POINT_ENCOUNTERED) instead of following it. Only then is the name walked a component at a
// time to find the link; a relative symbolic link is read, spliced into the name in its place, and the open
// tried again, and a junction or an absolute target is the escape it names. This is Go's `os.Root`, with the
// walk kept for the case that needs it: 20 µs for the one open against 94 µs walking four levels (measured,
// Windows 11). `OBJ_DONT_REPARSE` is Windows 10 1607's.
//
// ntdll is mapped into every process, so its entry points are looked up by name and no import library is needed;
// the declarations are kama's own so that none can collide with a program's <winternl.h>.
typedef LONG kama__ntstatus;
typedef struct kama__iosb { union { kama__ntstatus kama_status; PVOID kama_ptr; } kama_u; ULONG_PTR kama_info; } kama__iosb;
typedef struct kama__ustr { USHORT kama_len; USHORT kama_max; PWSTR kama_buf; } kama__ustr;
typedef struct kama__objattr {
    ULONG kama_len; HANDLE kama_root; kama__ustr* kama_name; ULONG kama_attrs; PVOID kama_sd; PVOID kama_qos;
} kama__objattr;
typedef kama__ntstatus (NTAPI *kama__NtCreateFile)(PHANDLE, ACCESS_MASK, kama__objattr*, kama__iosb*, PLARGE_INTEGER,
                                                   ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
typedef ULONG (NTAPI *kama__RtlNtStatusToDosError)(kama__ntstatus);
typedef ULONG (NTAPI *kama__RtlIsDosDeviceName_U)(PCWSTR);
typedef kama__ntstatus (NTAPI *kama__NtSetInformationFile)(HANDLE, kama__iosb*, PVOID, ULONG, ULONG);
#define KAMA__STATUS_REPARSE_ENCOUNTERED ((kama__ntstatus)0xC000050BL)
#define KAMA__STATUS_IS_A_DIRECTORY      ((kama__ntstatus)0xC00000BAL)
#define KAMA__FSCTL_GET_REPARSE_POINT    0x000900A8UL
#define KAMA__FSCTL_SET_REPARSE_POINT    0x000900A4UL
#define KAMA__ROOT_ESCAPE (-2)          /* the path leaves the root: std::io::IoErrorKind::OutsideRoot */
#define KAMA__ROOT_NOT_FILE (-4)        /* a root's open met no regular file: std::io::IoErrorKind::NotAFile (KR-592) */
#define KAMA__ROOT_LINKS 40             /* links followed in one resolution, Linux's own limit */
#define KAMA__ROOT_PREFIX 6             /* `\\?\?\`, the stand-in root a name is cleaned under */

// 0 NtCreateFile, 1 RtlNtStatusToDosError, 2 RtlIsDosDeviceName_U, 3 NtSetInformationFile. NULL with ENOSYS where
// ntdll has none.
static inline void* kama__ntdll(int which) {
    static void* fns[4];
    static const char* const names[4] = { "NtCreateFile", "RtlNtStatusToDosError", "RtlIsDosDeviceName_U", "NtSetInformationFile" };
    void* f = __atomic_load_n(&fns[which], __ATOMIC_ACQUIRE);
    if (!f) {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        f = nt ? (void*)GetProcAddress(nt, names[which]) : NULL;
        if (!f) { kama__os_fail(ERROR_PROC_NOT_FOUND, ENOSYS); return NULL; }
        __atomic_store_n(&fns[which], f, __ATOMIC_RELEASE);
    }
    return f;
}
static inline void kama__nt_fail(kama__ntstatus st) {
    const kama__RtlNtStatusToDosError f = (kama__RtlNtStatusToDosError)kama__ntdll(1);
    if (!f) return;                                    // ENOSYS, set by the lookup
    const DWORD e = f(st);
    // A file's open of a directory (FILE_NON_DIRECTORY_FILE) is STATUS_FILE_IS_A_DIRECTORY, whose Win32 code is
    // ERROR_ACCESS_DENIED: EISDIR, as POSIX answers (KR-592).
    kama__os_fail(e, st == KAMA__STATUS_IS_A_DIRECTORY ? EISDIR : kama__win_path_errno(e));
}
// A create's failure (FILE_CREATE): anything already at the name is EEXIST, as O_CREAT | O_EXCL answers, which is
// kama__new_errno's ruling. NT answers by the KIND of what is there when the create asked for the other kind: a
// file's create over a directory or a junction is STATUS_FILE_IS_A_DIRECTORY (measured), and a directory's over a
// file STATUS_NOT_A_DIRECTORY.
static inline void kama__root_create_fail(kama__ntstatus st) {
    if (st == KAMA__STATUS_IS_A_DIRECTORY || st == (kama__ntstatus)0xC0000103L /* STATUS_NOT_A_DIRECTORY */)
        kama__os_fail(ERROR_FILE_EXISTS, EEXIST);
    else kama__nt_fail(st);
}

// Clean `in` — `\\?\?\` and then a relative name — as Win32 cleans a path, and leave the name alone in `out`
// (`*n` units, a trailing separator kept: it asks for a directory). GetFullPathNameW does the cleaning, so every
// rule is the OS's own: `/` is a separator, `.` and `..` fold, a trailing dot or space is dropped. `..` cannot
// climb past a root, so a name that climbed out of the stand-in root has eaten its `?` — and no name may hold a
// `?` of its own to put back. A `:` (a drive, an alternate stream) and a DOS device name (`NUL`, `COM1`; with an
// extension where this Windows still says so) are not names under this directory at all: both are the escape.
// `in` and `out->w` must be different buffers (GetFullPathNameW does not say that they may overlap).
// A `?` is answered as Windows answers a name it cannot hold, ERROR_INVALID_NAME through kama__win_path_errno
// (`InvalidFilename`, KR-593): it said ENOENT here after that table moved, so `root.openFile(path: "a?b")` was `NotFound`
// while `a/x*y`, which the OS refuses, and `File.open(path: "a?b")` were `InvalidFilename` (0.9.1246 to 0.9.1255).
static inline int kama__root_clean(wchar_t* in, kama__wpathbuf* out, size_t* n) {
    for (const wchar_t* q = in + KAMA__ROOT_PREFIX; *q; q++)
        if (*q == L'?') { kama__os_fail(ERROR_INVALID_NAME, kama__win_path_errno(ERROR_INVALID_NAME)); return -1; }
    const DWORD got = GetFullPathNameW(in, KAMA__WPATH_CAP, out->w, NULL);
    if (got == 0) { kama__os_fail(GetLastError(), ENOENT); return -1; }
    if (got >= KAMA__WPATH_CAP) { kama__os_fail(ERROR_FILENAME_EXCED_RANGE, ENAMETOOLONG); return -1; }
    wchar_t* w = out->w;
    if (got < 5 || w[0] != L'\\' || w[1] != L'\\' || w[2] != L'?' || w[3] != L'\\' || w[4] != L'?'
        || (w[5] != L'\\' && w[5] != L'\0')) return KAMA__ROOT_ESCAPE;
    size_t len = (size_t)got - 5;
    const size_t skip = (len && w[5] == L'\\') ? 6 : 5;
    len = (size_t)got - skip;
    memmove(w, w + skip, (len + 1) * sizeof(wchar_t));
    const kama__RtlIsDosDeviceName_U isDevice = (kama__RtlIsDosDeviceName_U)kama__ntdll(2);
    if (!isDevice) return -1;
    for (size_t i = 0; i < len; ) {
        size_t j = i;
        while (j < len && w[j] != L'\\') { if (w[j] == L':') return KAMA__ROOT_ESCAPE; j++; }
        const wchar_t keep = w[j]; w[j] = L'\0';
        const ULONG device = isDevice(w + i);
        w[j] = keep;
        if (device) return KAMA__ROOT_ESCAPE;
        i = j + 1;
    }
    if (len > 32767) { kama__os_fail(ERROR_FILENAME_EXCED_RANGE, ENAMETOOLONG); return -1; }   // a UNICODE_STRING counts bytes in 16 bits
    *n = len;
    return 0;
}
// The UTF-8 `path` a caller gave, cleaned into `out`. An empty path names nothing; a leading separator is a path
// from some other root. KAMA_NOINLINE, and its scratch its own frame, for the reason kama__wpath_long says.
KAMA_NOINLINE static int kama__root_name(const char* path, kama__wpathbuf* out, size_t* n) {
    kama__wpathbuf x;
    const int got = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, x.w + KAMA__ROOT_PREFIX,
                                        KAMA__WPATH_CAP - KAMA__ROOT_PREFIX);
    if (got <= 0) { const DWORD e = GetLastError(); kama__os_fail(e, e == ERROR_INSUFFICIENT_BUFFER ? ENAMETOOLONG : EINVAL); return -1; }
    if (got == 1) { kama__os_fail(ERROR_FILE_NOT_FOUND, ENOENT); return -1; }
    if (x.w[KAMA__ROOT_PREFIX] == L'\\' || x.w[KAMA__ROOT_PREFIX] == L'/') return KAMA__ROOT_ESCAPE;
    memcpy(x.w, L"\\\\?\\?\\", KAMA__ROOT_PREFIX * sizeof(wchar_t));
    return kama__root_clean(x.w, out, n);
}
// The name in `b` with its component [i, j) replaced by the link target found there, cleaned again: a target is
// read from the directory its link is in, and `..` in it folds as it does in any Win32 path.
KAMA_NOINLINE static int kama__root_splice(kama__wpathbuf* b, size_t* n, size_t i, size_t j, const wchar_t* target, size_t tn) {
    kama__wpathbuf x;
    if (tn == 0) { kama__os_fail(ERROR_FILE_NOT_FOUND, ENOENT); return -1; }
    if (target[0] == L'\\' || target[0] == L'/') return KAMA__ROOT_ESCAPE;       // rooted on the link's drive
    if (KAMA__ROOT_PREFIX + i + tn + (*n - j) + 1 > KAMA__WPATH_CAP) { kama__os_fail(ERROR_FILENAME_EXCED_RANGE, ENAMETOOLONG); return -1; }
    size_t k = KAMA__ROOT_PREFIX;
    memcpy(x.w, L"\\\\?\\?\\", KAMA__ROOT_PREFIX * sizeof(wchar_t));
    memcpy(x.w + k, b->w, i * sizeof(wchar_t)); k += i;
    memcpy(x.w + k, target, tn * sizeof(wchar_t)); k += tn;
    memcpy(x.w + k, b->w + j, (*n - j) * sizeof(wchar_t)); k += *n - j;
    x.w[k] = L'\0';
    return kama__root_clean(x.w, b, n);
}

// One NtCreateFile for `len` units of `name` beneath `dir`, refusing to cross a link (OBJ_DONT_REPARSE, 0x1000),
// names compared as Win32 compares them (OBJ_CASE_INSENSITIVE, 0x40), shared as every kama open is (KR-224).
// An empty name opens `dir` itself again. `sd` is the security descriptor a file this call makes is born with.
static inline kama__ntstatus kama__root_nt(HANDLE dir, const wchar_t* name, size_t len, ACCESS_MASK access,
                                           ULONG disposition, ULONG options, PVOID sd, HANDLE* out) {
    const kama__NtCreateFile create = (kama__NtCreateFile)kama__ntdll(0);
    *out = NULL;
    if (!create) return (kama__ntstatus)0xC0000002L;   // STATUS_NOT_IMPLEMENTED
    kama__ustr us; us.kama_len = (USHORT)(len * sizeof(wchar_t)); us.kama_max = us.kama_len; us.kama_buf = (PWSTR)name;
    kama__objattr oa; oa.kama_len = (ULONG)sizeof oa; oa.kama_root = dir; oa.kama_name = &us; oa.kama_attrs = 0x40UL | 0x1000UL;
    oa.kama_sd = sd; oa.kama_qos = NULL;
    kama__iosb io;
    return create(out, access | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, disposition,
                  options | 0x20UL /* FILE_SYNCHRONOUS_IO_NONALERT */, NULL, 0);
}
// Where the link open as `lh` points: a relative symbolic link's target, `*tn` units inside `rb` (16 KB, the
// largest reparse buffer). A junction and an absolute symbolic link name a place by its full path, which is
// outside every root. Any other reparse point that redirected the name is one kama cannot resolve beneath a
// root, and says so (ENOTSUP).
static inline int kama__root_target(HANDLE lh, ULONG* rb, const wchar_t** target, size_t* tn) {
    DWORD got = 0;
    if (!DeviceIoControl(lh, KAMA__FSCTL_GET_REPARSE_POINT, NULL, 0, rb, 16384, &got, NULL)) {
        const DWORD e = GetLastError(); kama__os_fail(e, kama__win_path_errno(e)); return -1;
    }
    if (rb[0] == IO_REPARSE_TAG_MOUNT_POINT) return KAMA__ROOT_ESCAPE;
    if (rb[0] != IO_REPARSE_TAG_SYMLINK || got < 20) { kama__os_fail(ERROR_REPARSE_TAG_MISMATCH, ENOTSUP); return -1; }
    // REPARSE_DATA_BUFFER's symbolic-link form: tag, length, reserved (8 bytes), then the substitute name's offset
    // and length, the print name's, the flags, and the names themselves from byte 20.
    const BYTE* p = (const BYTE*)rb;
    USHORT off, len; ULONG flags;
    memcpy(&off, p + 8, 2); memcpy(&len, p + 10, 2); memcpy(&flags, p + 16, 4);
    if (!(flags & 1UL)) return KAMA__ROOT_ESCAPE;      // SYMLINK_FLAG_RELATIVE unset: a full path
    if ((off & 1) || 20u + off + len > got) { kama__os_fail(ERROR_INVALID_REPARSE_DATA, EINVAL); return -1; }
    *target = (const wchar_t*)(p + 20 + off); *tn = (size_t)len / sizeof(wchar_t);
    return 0;
}
static inline int kama__root_is_link(HANDLE h) {     // a symbolic link or a junction, itself
    FILE_ATTRIBUTE_TAG_INFO ti;
    return GetFileInformationByHandleEx(h, FileAttributeTagInfo, &ti, sizeof ti)
        && (ti.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        && (ti.ReparseTag == IO_REPARSE_TAG_SYMLINK || ti.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT);
}

// What a resolution opens at its end: NtCreateFile's access, disposition and options, and the security
// descriptor of a file it makes. FILE_OPEN_REPARSE_POINT (0x00200000) in the options opens a link at the end
// itself; without it the link is met like one in the middle, and followed. `follow` 1 follows one that was
// opened itself all the same (the facts of what a path names), and 2 only where a separator ended the name, as
// `lstat("link/")` does.
typedef struct kama__root_op { ACCESS_MASK access; ULONG disposition; ULONG options; int follow; PVOID sd; } kama__root_op;
// std::fs::OpenMode's order for a file (0 read, 1 write, 2 append, 3 read and write, 4 a new file), 5 a directory,
// 6 the facts of what the path names, 7 the facts of a link itself. A file open matches kama__open's CreateFileW
// disposition for the same mode. A create-new opens a link itself, so anything already there, a dangling link
// included, is EEXIST (KR-177).
static const kama__root_op kama__root_ops[8] = {
    { GENERIC_READ,                 1 /* FILE_OPEN */,         0x40UL /* FILE_NON_DIRECTORY_FILE */, 0, NULL },
    { GENERIC_WRITE,                5 /* FILE_OVERWRITE_IF */, 0x40UL, 0, NULL },
    { GENERIC_WRITE,                3 /* FILE_OPEN_IF */,      0x40UL, 0, NULL },
    { GENERIC_READ | GENERIC_WRITE, 3,                         0x40UL, 0, NULL },
    { GENERIC_WRITE,                2 /* FILE_CREATE */,       0x40UL | 0x00200000UL, 0, NULL },
    { FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES, 1, 0x01UL /* FILE_DIRECTORY_FILE */, 0, NULL },
    { FILE_READ_ATTRIBUTES | READ_CONTROL, 1, 0x00200000UL, 1, NULL },
    { FILE_READ_ATTRIBUTES | READ_CONTROL, 1, 0x00200000UL, 2, NULL },
};

// Resolve the cleaned name in `b` (`n` units) beneath `root` and open what it names, as `op` says. 0 with the
// handle in `*out`, -1 with errno set, KAMA__ROOT_ESCAPE where the name leaves the root. `b` is rewritten as
// links are followed. KAMA_NOINLINE: 16 KB of reparse data.
KAMA_NOINLINE static int kama__root_resolve_w(HANDLE root, kama__wpathbuf* b, size_t n, const kama__root_op* op, HANDLE* out) {
    ULONG rb[4096];                                    // 16 KB, aligned for the names inside it
    for (int links = 0;;) {
        const int follow = op->follow == 1 || (op->follow == 2 && n && b->w[n - 1] == L'\\');
        size_t end = n; if (end && b->w[end - 1] == L'\\') end--;
        size_t i = end; while (i && b->w[i - 1] != L'\\') i--;                 // [i, end): the last component
        size_t j = end;
        HANDLE lh = NULL;
        kama__ntstatus st = kama__root_nt(root, b->w, n, op->access, op->disposition, op->options, op->sd, out);
        if (st == KAMA__STATUS_REPARSE_ENCOUNTERED) {
            // Somewhere in the name is a link. Find it: each component opened beneath the one before.
            HANDLE cur = root;
            for (i = 0;;) {
                j = i; while (j < end && b->w[j] != L'\\') j++;
                HANDLE h;
                st = j >= end ? kama__root_nt(cur, b->w + i, n - i, op->access, op->disposition, op->options, op->sd, &h)
                              : kama__root_nt(cur, b->w + i, j - i, FILE_TRAVERSE, 1, 0x01UL, NULL, &h);
                if (st == KAMA__STATUS_REPARSE_ENCOUNTERED)
                    st = kama__root_nt(cur, b->w + i, j - i, FILE_READ_ATTRIBUTES, 1, 0x00200000UL, NULL, &lh);
                if (cur != root) CloseHandle(cur);
                if (st < 0 || lh) break;
                if (j >= end) { *out = h; break; }     // no link after all: one was there, and is gone
                cur = h; i = j + 1;
            }
        }
        if (st < 0) {
            if (op->disposition == 2) kama__root_create_fail(st);
            else kama__nt_fail(st);
            return -1;
        }
        if (!lh) {
            if (!follow || !kama__root_is_link(*out)) return 0;
            lh = *out; *out = NULL;                    // the facts of what a link names: follow it
        }
        const wchar_t* target = NULL; size_t tn = 0;
        int r = kama__root_target(lh, rb, &target, &tn);
        { const int e = errno; CloseHandle(lh); errno = e; }
        if (r != 0) return r;
        if (++links > KAMA__ROOT_LINKS) { kama__os_fail(ERROR_CANT_RESOLVE_FILENAME, ELOOP); return -1; }
        r = kama__root_splice(b, &n, i, j, target, tn);
        if (r != 0) return r;
    }
}
// The same for the UTF-8 `path` a caller gave. KAMA_NOINLINE: the name's buffer.
KAMA_NOINLINE static int kama__root_resolve(HANDLE root, const char* path, const kama__root_op* op, HANDLE* out) {
    kama__wpathbuf b; size_t n = 0;
    const int r = kama__root_name(path, &b, &n);
    return r != 0 ? r : kama__root_resolve_w(root, &b, n, op, out);
}

// A directory to resolve beneath: its own path is followed like any other (the caller chose it).
KAMA_NOINLINE static intptr_t kama_root_open(const char* path) {
    kama__wpathbuf b; wchar_t* w = kama__wpath(path, &b); if (!w) return -1;
    HANDLE h = CreateFileW(w, FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) { const DWORD e = GetLastError(); kama__os_fail(e, kama__win_path_errno(e)); return -1; }
    BY_HANDLE_FILE_INFORMATION fi;
    if (GetFileInformationByHandle(h, &fi) && !(fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        CloseHandle(h); kama__os_fail(ERROR_DIRECTORY, ENOTDIR); return -1;
    }
    return (intptr_t)h;
}
static inline void kama_root_close(intptr_t root) { CloseHandle((HANDLE)root); }
// A file beneath the root, as a CRT descriptor like every other open here. `how` is std::fs::OpenMode's order.
static inline int32_t kama_root_open_file(intptr_t root, const char* path, int32_t how) {
    HANDLE h;
    const int r = kama__root_resolve((HANDLE)root, path, &kama__root_ops[how], &h);
    if (r != 0) return (int32_t)r;
    // A regular file only, as on POSIX (KR-592): a directory is refused by the open itself (FILE_NON_DIRECTORY_FILE,
    // EISDIR above), and a handle that is not a disk file (a device a link beneath the root reached) is refused here.
    if (GetFileType(h) != FILE_TYPE_DISK) { CloseHandle(h); return KAMA__ROOT_NOT_FILE; }
    const int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT | (how == 2 ? _O_APPEND : 0));
    if (fd < 0) { const int e = errno; CloseHandle(h); errno = e; return -1; }
    return (int32_t)fd;
}
// The cleaned name of an ENTRY, one to make, remove or rename: `*sep` says a separator ended it, which is dropped
// (the caller decides what it asked for). 1 where the name is the root itself, which is no entry beneath it.
static inline int kama__root_entry_name(const char* path, kama__wpathbuf* b, size_t* n, int* sep) {
    const int r = kama__root_name(path, b, n);
    if (r != 0) return r;
    *sep = *n && b->w[*n - 1] == L'\\';
    if (*sep) b->w[--*n] = L'\0';
    return *n == 0;
}
// The directory a path names itself: a link there is ENOTDIR, since a tree is removed through this handle and
// never through a link.
KAMA_NOINLINE static intptr_t kama__root_dir_itself(HANDLE root, const char* path) {
    static const kama__root_op op = { FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES, 1, 0x01UL | 0x00200000UL, 0, NULL };
    kama__wpathbuf b; size_t n = 0; int sep = 0;
    int r = kama__root_entry_name(path, &b, &n, &sep);
    if (r < 0) return (intptr_t)r;
    HANDLE h;
    r = kama__root_resolve_w(root, &b, n, &op, &h);
    if (r != 0) return (intptr_t)r;
    if (kama__root_is_link(h)) { CloseHandle(h); kama__os_fail(ERROR_DIRECTORY, ENOTDIR); return -1; }
    return (intptr_t)h;
}
// A directory beneath the root, as a handle: a root of its own, or one to list. -1, or KAMA__ROOT_ESCAPE.
// `follow` 0 asks for the directory the path names itself.
static inline intptr_t kama_root_open_dir(intptr_t root, const char* path, int32_t follow) {
    if (!follow) return kama__root_dir_itself((HANDLE)root, path);
    HANDLE h;
    const int r = kama__root_resolve((HANDLE)root, path, &kama__root_ops[5], &h);
    return r != 0 ? (intptr_t)r : (intptr_t)h;
}
// kama_path_meta's facts, read from an open handle so they describe the one file the resolution reached. The
// time is cut to whole seconds for a file or a directory, to agree with kama_path_meta's `_wstat64`.
static inline int32_t kama__handle_meta(HANDLE h, uint64_t* outSize, int32_t* outKind, int64_t* outMtimeNs, uint32_t* outMode,
                                        const kama__fileids* ids, int64_t* outCtimeNs, uint64_t* outVol,
                                        uint64_t* outIdLo, uint64_t* outIdHi) {
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) { const DWORD e = GetLastError(); kama__os_fail(e, kama__win_path_errno(e)); return -1; }
    ULARGE_INTEGER t; t.LowPart = fi.ftLastWriteTime.dwLowDateTime; t.HighPart = fi.ftLastWriteTime.dwHighDateTime;
    const int64_t ns = ((int64_t)t.QuadPart - 116444736000000000ll) * 100ll;
    *outSize = ((uint64_t)fi.nFileSizeHigh << 32) | fi.nFileSizeLow;
    if (kama__root_is_link(h)) {
        *outKind = 2; *outMtimeNs = ns; *outMode = 0777u;
        kama__sd_read_ids(h, ids);
    } else {
        const int dir = (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const unsigned short crt = dir ? (unsigned short)(_S_IFDIR | _S_IREAD | _S_IWRITE | _S_IEXEC)
            : (unsigned short)(_S_IFREG | _S_IREAD | ((fi.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0 : _S_IWRITE));
        *outKind = dir ? 1 : 0;
        *outMtimeNs = ns - (ns % 1000000000ll + 1000000000ll) % 1000000000ll;
        *outMode = kama__path_mode(h, NULL, crt, ids);
    }
    return kama__file_ident(h, outCtimeNs, outVol, outIdLo, outIdHi);
}
// A handle that may not read the access list (another account's private file) is opened again without asking
// to, and the nine bits fall back as kama_path_meta's do.
static inline int32_t kama_root_meta(intptr_t root, const char* path, int32_t follow, uint64_t* outSize, int32_t* outKind,
                                     int64_t* outMtimeNs, uint32_t* outMode, uint8_t* outOwner, int32_t* outOwnerLen,
                                     uint8_t* outGroup, int32_t* outGroupLen, int64_t* outCtimeNs, uint64_t* outVol,
                                     uint64_t* outIdLo, uint64_t* outIdHi) {
    const kama__fileids ids = { outOwner, outOwnerLen, outGroup, outGroupLen };
    *outOwnerLen = 0; *outGroupLen = 0;
    HANDLE h;
    kama__root_op op = kama__root_ops[follow ? 6 : 7];
    int r = kama__root_resolve((HANDLE)root, path, &op, &h);
    if (r == -1 && errno == EACCES) { op.access &= ~(ACCESS_MASK)READ_CONTROL; r = kama__root_resolve((HANDLE)root, path, &op, &h); }
    if (r != 0) return (int32_t)r;
    const int32_t m = kama__handle_meta(h, outSize, outKind, outMtimeNs, outMode, &ids, outCtimeNs, outVol, outIdLo, outIdHi);
    { const int e = errno; CloseHandle(h); errno = e; }
    return m;
}
// A directory's entries, read through its handle (FileFullDirectoryInfo: 15 starts the listing, 14 continues
// it), so the directory listed is the one the resolution reached. The cursor owns the handle. An empty string
// ends the listing, as kama_dirnext's does.
typedef struct kama__full_dir {
    ULONG kama_next; ULONG kama_index; LARGE_INTEGER kama_times[4]; LARGE_INTEGER kama_eof; LARGE_INTEGER kama_alloc;
    ULONG kama_attrs; ULONG kama_nameLen; ULONG kama_ea; WCHAR kama_name[1];
} kama__full_dir;
typedef struct kama__rdir { HANDLE h; kama__full_dir* next; int started; int done; ULONGLONG buf[1025]; } kama__rdir;
static inline void* kama_root_dirlist(intptr_t dir) {
    kama__rdir* d = (kama__rdir*)kama_alloc(sizeof *d, _Alignof(kama__rdir));
    if (!d) { CloseHandle((HANDLE)dir); kama__os_fail(ERROR_NOT_ENOUGH_MEMORY, ENOMEM); return NULL; }
    d->h = (HANDLE)dir; d->next = NULL; d->started = 0; d->done = 0;
    return d;
}
static inline int32_t kama_root_dirclose(void* dirp) {
    kama__rdir* d = (kama__rdir*)dirp;
    const BOOL ok = CloseHandle(d->h); kama_free(d, sizeof *d, _Alignof(kama__rdir)); return ok ? 0 : -1;
}
static inline kama_string kama_root_dirnext(void* dirp) {
    kama__rdir* d = (kama__rdir*)dirp;
    kama_string r; r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0;
    if (!d->next) {
        // The last 8 bytes stay out of the kernel's reach: a name is NUL-terminated in place below.
        if (d->done || !GetFileInformationByHandleEx(d->h, (FILE_INFO_BY_HANDLE_CLASS)(d->started ? 14 : 15), d->buf,
                                                     (DWORD)(sizeof d->buf - sizeof d->buf[0]))) { d->done = 1; return r; }
        d->started = 1; d->next = (kama__full_dir*)d->buf;
    }
    kama__full_dir* e = d->next;
    d->next = e->kama_next ? (kama__full_dir*)((BYTE*)e + e->kama_next) : NULL;
    wchar_t* end = e->kama_name + e->kama_nameLen / sizeof(wchar_t);
    const wchar_t keep = *end; *end = L'\0';           // the next entry's first bytes, put back below
    size_t len = 0;
    char* s = kama__utf8(e->kama_name, &len);
    *end = keep;
    if (!s) { d->done = 1; d->next = NULL; return r; }
    r.kama_data = s; r.kama_len = len; r.kama_cap = len + 1;
    return r;
}

// The calls that name an ENTRY (make it, remove it, rename it). Each opens the entry itself beneath the root
// (FILE_OPEN_REPARSE_POINT: a link at the end is the entry, never what it points at) and acts through that handle,
// so nothing is done by a path a second walk could read differently. These are Go's `os.Root` calls.

// Remove what `h` (opened with DELETE) names, as DeleteFileW does: with POSIX semantics, where the name is gone
// at once whoever holds the file open (NTFS, Windows 10 1607), and the older way where the volume has none (FAT).
static inline int kama__root_dispose(HANDLE h) {
    ULONG flags = 0x1UL | 0x2UL;                       // FILE_DISPOSITION_DELETE | FILE_DISPOSITION_POSIX_SEMANTICS
    if (SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)21 /* FileDispositionInfoEx */, &flags, sizeof flags)) return 0;
    DWORD e = GetLastError();
    if (e == ERROR_INVALID_PARAMETER || e == ERROR_NOT_SUPPORTED || e == ERROR_INVALID_FUNCTION) {
        BOOLEAN gone = TRUE;                           // FILE_DISPOSITION_INFO, whose one member windows.h renames by macro
        if (SetFileInformationByHandle(h, FileDispositionInfo, &gone, sizeof gone)) return 0;
        e = GetLastError();
    }
    kama__os_fail(e, e == ERROR_DIR_NOT_EMPTY ? ENOTEMPTY : kama__win_path_errno(e));
    return -1;
}
static inline int32_t kama__root_closed(HANDLE h, int r) { const int e = errno; CloseHandle(h); errno = e; return (int32_t)r; }
// kama_unlink beneath a root: a file or a link, a link to a directory and a junction included; a directory is
// refused as kama_unlink refuses it. `dir` 1 is kama_rmdir: a directory, which must be empty.
KAMA_NOINLINE static int32_t kama__root_remove(intptr_t root, const char* path, int dir) {
    static const kama__root_op ops[2] = { { DELETE | FILE_READ_ATTRIBUTES, 1, 0x00200000UL, 0, NULL },
                                          { DELETE | FILE_READ_ATTRIBUTES, 1, 0x01UL | 0x00200000UL, 0, NULL } };
    kama__wpathbuf b; size_t n = 0; int sep = 0;
    int r = kama__root_entry_name(path, &b, &n, &sep);
    if (r > 0) { kama__os_fail(ERROR_INVALID_PARAMETER, EINVAL); return -1; }
    if (r != 0) return (int32_t)r;
    if (sep && !dir) { kama__os_fail(ERROR_DIRECTORY, ENOTDIR); return -1; }
    HANDLE h;
    r = kama__root_resolve_w((HANDLE)root, &b, n, &ops[dir], &h);
    if (r != 0) return (int32_t)r;
    BY_HANDLE_FILE_INFORMATION fi;
    const DWORD link = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY;
    if (!GetFileInformationByHandle(h, &fi)) { const DWORD e = GetLastError(); kama__os_fail(e, kama__win_path_errno(e)); r = -1; }
    else if (!dir && (fi.dwFileAttributes & link) == FILE_ATTRIBUTE_DIRECTORY) { kama__os_fail(ERROR_ACCESS_DENIED, EACCES); r = -1; }
    else r = kama__root_dispose(h);
    return kama__root_closed(h, r);
}
static inline int32_t kama_root_unlink(intptr_t root, const char* path) { return kama__root_remove(root, path, 0); }
static inline int32_t kama_root_rmdir(intptr_t root, const char* path)  { return kama__root_remove(root, path, 1); }
// A directory made beneath a root; with `sd`, born with that access list, which must then read back as `mode`
// (a volume that keeps none loses the directory again, as kama_mkdir_mode's does).
KAMA_NOINLINE static int32_t kama__root_mkdir(intptr_t root, const char* path, PVOID sd, uint32_t mode) {
    kama__wpathbuf b; size_t n = 0; int sep = 0;
    int r = kama__root_entry_name(path, &b, &n, &sep);
    if (r > 0) { kama__os_fail(ERROR_ALREADY_EXISTS, EEXIST); return -1; }
    if (r != 0) return (int32_t)r;
    const kama__root_op op = { FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | READ_CONTROL | DELETE, 2 /* FILE_CREATE */,
                               0x01UL | 0x00200000UL, 0, sd };
    HANDLE h;
    r = kama__root_resolve_w((HANDLE)root, &b, n, &op, &h);
    if (r != 0) return (int32_t)r;
#if KAMA__WIN_DESKTOP
    if (sd) {
        const int is = kama__mode_is(h, NULL, mode);
        if (is <= 0) { const int e = is == 0 ? EPERM : errno; (void)kama__root_dispose(h); errno = e; r = -1; }
    }
#else
    (void)mode;
#endif
    return kama__root_closed(h, r);
}
static inline int32_t kama_root_mkdir(intptr_t root, const char* path) { return kama__root_mkdir(root, path, NULL, 0); }

// FILE_RENAME_INFORMATION and FILE_LINK_INFORMATION, which are one shape: the new name, relative to a directory
// handle. The flags' low byte is the older classes' `ReplaceIfExists`.
typedef struct kama__root_link { ULONG kama_flags; HANDLE kama_dir; ULONG kama_len; WCHAR kama_name[256]; } kama__root_link;
// The directory the entry named in `b` is in, opened beneath `root` into `li` (the root itself for an entry
// directly beneath it), and the entry's own name beside it. The new name is handed to the kernel as ONE
// component under that handle: a longer relative name would be walked by the kernel, links and all.
static inline int kama__root_entry_dir(HANDLE root, kama__wpathbuf* b, size_t n, kama__root_link* li) {
    size_t i = n; while (i && b->w[i - 1] != L'\\') i--;
    if (n - i > 255) { kama__os_fail(ERROR_FILENAME_EXCED_RANGE, ENAMETOOLONG); return -1; }
    memcpy(li->kama_name, b->w + i, (n - i) * sizeof(wchar_t));
    li->kama_name[n - i] = L'\0';
    li->kama_len = (ULONG)((n - i) * sizeof(wchar_t));
    li->kama_dir = root;
    if (i == 0) return 0;
    b->w[i - 1] = L'\0';
    return kama__root_resolve_w(root, b, i - 1, &kama__root_ops[5], &li->kama_dir);
}
static inline kama__ntstatus kama__root_set_name(HANDLE h, kama__root_link* li, ULONG infoClass) {
    const kama__NtSetInformationFile set = (kama__NtSetInformationFile)kama__ntdll(3);
    if (!set) return (kama__ntstatus)0xC0000002L;      // STATUS_NOT_IMPLEMENTED
    kama__iosb io;
    return set(h, &io, li, (ULONG)sizeof *li, infoClass);
}
// kama_rename (`link` 0) and kama_hard_link (`link` 1) beneath a root: the entry `from` names is opened itself, and
// given `to`'s name in `to`'s directory. A rename replaces what is there, with POSIX semantics where the volume
// has them (FileRenameInformationEx, 65) and without where it does not (FileRenameInformation, 10); a hard link
// (FileLinkInformation, 11) replaces nothing. A separator at the end of a name means a directory is renamed.
KAMA_NOINLINE static int32_t kama__root_move(intptr_t root, const char* from, const char* to, int link) {
    static const kama__root_op ops[2] = { { DELETE | FILE_READ_ATTRIBUTES, 1, 0x00200000UL, 0, NULL },
                                          { FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES, 1, 0x00200000UL, 0, NULL } };
    // ONE name buffer, each name cleaned into it again when it is used: a second 64 KB buffer would put this call's
    // deepest frame (a link in the destination's directory, spliced) past 200 KB, most of a fiber's 256.
    kama__wpathbuf b; size_t n = 0; int sf = 0, st = 0;
    int r = kama__root_entry_name(to, &b, &n, &st);
    if (r == 0) r = kama__root_entry_name(from, &b, &n, &sf);
    if (r > 0) { kama__os_fail(ERROR_INVALID_PARAMETER, EINVAL); return -1; }
    if (r != 0) return (int32_t)r;
    if (link && (sf || st)) { kama__os_fail(ERROR_DIRECTORY, ENOTDIR); return -1; }
    HANDLE h;
    r = kama__root_resolve_w((HANDLE)root, &b, n, &ops[link], &h);
    if (r != 0) return (int32_t)r;
    BY_HANDLE_FILE_INFORMATION fi;
    if ((sf || st) && GetFileInformationByHandle(h, &fi) && !(fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        kama__os_fail(ERROR_DIRECTORY, ENOTDIR);
        return kama__root_closed(h, -1);
    }
    kama__root_link li;
    r = kama__root_entry_name(to, &b, &n, &st);
    if (r > 0) { kama__os_fail(ERROR_INVALID_PARAMETER, EINVAL); r = -1; }
    if (r == 0) r = kama__root_entry_dir((HANDLE)root, &b, n, &li);
    if (r == 0) {
        kama__ntstatus s;
        if (link) { li.kama_flags = 0; s = kama__root_set_name(h, &li, 11); }
        else {
            li.kama_flags = 0x1UL | 0x2UL;             // FILE_RENAME_REPLACE_IF_EXISTS | FILE_RENAME_POSIX_SEMANTICS
            s = kama__root_set_name(h, &li, 65);
            if (s < 0) { li.kama_flags = 0x1UL; s = kama__root_set_name(h, &li, 10); }
        }
        if (s < 0) { kama__nt_fail(s); r = -1; }
        if (li.kama_dir != (HANDLE)root) { const int e = errno; CloseHandle(li.kama_dir); errno = e; }
    }
    return kama__root_closed(h, r);
}
static inline int32_t kama_root_rename(intptr_t root, const char* from, const char* to)        { return kama__root_move(root, from, to, 0); }
static inline int32_t kama_root_hard_link(intptr_t root, const char* original, const char* at) { return kama__root_move(root, original, at, 1); }
// A symbolic link beneath a root. CreateSymbolicLinkW takes a path, so the link is made as Go's `os.Root` makes it:
// the file created beneath the directory's handle (NtCreateFile, FILE_CREATE), then given its reparse data
// (FSCTL_SET_REPARSE_POINT). Developer Mode lets an unelevated process do both (measured, Windows 11 26H2, with a
// token that does not hold the privilege). Without it the write is ERROR_PRIVILEGE_NOT_HELD, and the whole make is
// tried again with SeCreateSymbolicLinkPrivilege enabled, which an elevated administrator holds disabled: Go's
// `withPrivilege`, and what CreateSymbolicLinkW does for itself. Past that it is EACCES, as kama_symlink's is.
#if KAMA__WIN_DESKTOP
// The reparse data CreateSymbolicLinkW writes for `original`, so a link made beneath a root is byte for byte the link
// `std::fs::symlink` makes (measured, Windows 11 26H2): `/` becomes `\`; a relative target, and one rooted on no
// drive (`\x`), is kept as written and flagged SYMLINK_FLAG_RELATIVE; one with a drive or a share is made full, its
// print name the Win32 path and its substitute the NT one (`\??\C:\x`, `\??\UNC\srv\share\x`). The print name comes
// first. KAMA_NOINLINE: two 16 KB names, in a frame that is gone before the root is walked.
#define KAMA__LINK_CAP ((16384 - 20) / 2)
KAMA_NOINLINE static int kama__symlink_data(const char* original, BYTE* rb, DWORD* len) {
    wchar_t t[KAMA__LINK_CAP], f[KAMA__LINK_CAP];
    const int got = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, original, -1, t, KAMA__LINK_CAP);
    if (got <= 0) { const DWORD e = GetLastError(); kama__os_fail(e, e == ERROR_INSUFFICIENT_BUFFER ? ENAMETOOLONG : EINVAL); return -1; }
    const size_t tn = (size_t)got - 1;
    if (tn == 0) { kama__os_fail(ERROR_INVALID_PARAMETER, EINVAL); return -1; }
    for (size_t k = 0; k < tn; k++) if (t[k] == L'/') t[k] = L'\\';
    const wchar_t* print = t; size_t pn = tn;
    const wchar_t* pre = L""; const wchar_t* rest = t; size_t rn = tn;
    ULONG flags = 1UL;                                 // SYMLINK_FLAG_RELATIVE
    if (tn >= 4 && t[0] == L'\\' && (t[1] == L'\\' || t[1] == L'?') && t[2] == L'?' && t[3] == L'\\') {
        pre = L"\\??\\"; rest = t + 4; rn = tn - 4; flags = 0;                  // `\\?\…` and `\??\…`: already full
    } else if ((tn >= 2 && t[1] == L':') || (tn >= 2 && t[0] == L'\\' && t[1] == L'\\')) {
        const DWORD fn = GetFullPathNameW(t, KAMA__LINK_CAP, f, NULL);           // `C:x` is made full against C:'s directory
        if (fn == 0) { kama__os_fail(GetLastError(), EINVAL); return -1; }
        if (fn >= KAMA__LINK_CAP) { kama__os_fail(ERROR_FILENAME_EXCED_RANGE, ENAMETOOLONG); return -1; }
        print = f; pn = fn; flags = 0;
        if (f[0] == L'\\' && f[1] == L'\\') { pre = L"\\??\\UNC\\"; rest = f + 2; rn = fn - 2; }
        else { pre = L"\\??\\"; rest = f; rn = fn; }
    }
    const size_t prn = wcslen(pre), sn = prn + rn;
    if (pn + sn > KAMA__LINK_CAP) { kama__os_fail(ERROR_FILENAME_EXCED_RANGE, ENAMETOOLONG); return -1; }
    wchar_t* names = (wchar_t*)(rb + 20);
    memcpy(names, print, pn * sizeof(wchar_t));
    memcpy(names + pn, pre, prn * sizeof(wchar_t));
    memcpy(names + pn + prn, rest, rn * sizeof(wchar_t));
    // REPARSE_DATA_BUFFER's symbolic-link form: tag, data length, reserved, substitute offset and length, print offset
    // and length, flags, then the names (kama__root_target reads the same layout).
    const ULONG tag = IO_REPARSE_TAG_SYMLINK;
    const USHORT dl = (USHORT)(12 + (pn + sn) * sizeof(wchar_t)), zero = 0;
    const USHORT so = (USHORT)(pn * sizeof(wchar_t)), sl = (USHORT)(sn * sizeof(wchar_t)), pl = (USHORT)(pn * sizeof(wchar_t));
    memcpy(rb, &tag, 4); memcpy(rb + 4, &dl, 2); memcpy(rb + 6, &zero, 2);
    memcpy(rb + 8, &so, 2); memcpy(rb + 10, &sl, 2); memcpy(rb + 12, &zero, 2); memcpy(rb + 14, &pl, 2); memcpy(rb + 16, &flags, 4);
    *len = (DWORD)(20 + (pn + sn) * sizeof(wchar_t));
    return 0;
}
// A link to a directory must say so when it is made (Go's `os.Root` asks the same): does the target `t`, read from the
// directory of the entry [i, n) in `b`, name a directory beneath the root now? A target the root cannot follow is a
// file's link. The asking splices over `b`; the caller cleans its name again.
static inline int kama__root_link_is_dir(HANDLE root, kama__wpathbuf* b, size_t n, size_t i, const wchar_t* t, size_t tn) {
    static const kama__root_op op = { FILE_READ_ATTRIBUTES, 1, 0x00200000UL, 1, NULL };
    size_t m = n;
    if (kama__root_splice(b, &m, i, n, t, tn) != 0) return 0;
    HANDLE h;
    if (kama__root_resolve_w(root, b, m, &op, &h) != 0) return 0;
    BY_HANDLE_FILE_INFORMATION fi;
    const int dir = GetFileInformationByHandle(h, &fi) && (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    CloseHandle(h);
    return dir;
}
// The link made in `li`'s directory under `li`'s name: 0, or -1 with errno set and the file it made removed again.
static inline int kama__root_make_link(const kama__root_link* li, int isDir, const ULONG* rb, DWORD rlen) {
    HANDLE h;
    const kama__ntstatus st = kama__root_nt(li->kama_dir, li->kama_name, li->kama_len / sizeof(wchar_t), FILE_WRITE_ATTRIBUTES | DELETE,
                                            2 /* FILE_CREATE */, 0x00200000UL | (isDir ? 0x01UL : 0x40UL), NULL, &h);
    if (st < 0) { kama__root_create_fail(st); return -1; }
    DWORD got = 0;
    if (DeviceIoControl(h, KAMA__FSCTL_SET_REPARSE_POINT, (LPVOID)rb, rlen, NULL, 0, &got, NULL)) { CloseHandle(h); return 0; }
    const DWORD e = GetLastError();
    (void)kama__root_dispose(h);                       // a file that never became a link
    CloseHandle(h);
    kama__os_fail(e, e == ERROR_PRIVILEGE_NOT_HELD ? EACCES : kama__win_path_errno(e));
    return -1;
}
// The privilege enabled on the copy of the process's token this thread wears after ImpersonateSelf, so the process's
// own token never changes; the caller reverts. A failure is ignored: the call it was for then says why.
static inline void kama__privilege_on(const wchar_t* name) {
    HANDLE tok; TOKEN_PRIVILEGES tp;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, FALSE, &tok)) return;
    tp.PrivilegeCount = 1; tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(NULL, name, &tp.Privileges[0].Luid)) (void)AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL);
    CloseHandle(tok);
}
KAMA_NOINLINE static int32_t kama_root_symlink(intptr_t root, const char* original, const char* at) {
    ULONG rb[4096];                                    // the reparse data: 16 KB at most
    DWORD len = 0;
    if (kama__symlink_data(original, (BYTE*)rb, &len) != 0) return -1;
    kama__wpathbuf b; size_t n = 0; int sep = 0;
    int r = kama__root_entry_name(at, &b, &n, &sep);
    if (r > 0) { kama__os_fail(ERROR_ALREADY_EXISTS, EEXIST); return -1; }
    if (r != 0) return (int32_t)r;
    if (sep) { kama__os_fail(ERROR_DIRECTORY, ENOTDIR); return -1; }
    ULONG flags; USHORT pl;
    memcpy(&flags, (BYTE*)rb + 16, 4); memcpy(&pl, (BYTE*)rb + 14, 2);
    int isDir = 0;
    if (flags & 1UL) {
        size_t i = n; while (i && b.w[i - 1] != L'\\') i--;
        isDir = kama__root_link_is_dir((HANDLE)root, &b, n, i, (const wchar_t*)((BYTE*)rb + 20), pl / sizeof(wchar_t));
        r = kama__root_entry_name(at, &b, &n, &sep);
        if (r != 0) return r > 0 ? -1 : (int32_t)r;
    }
    kama__root_link li;
    r = kama__root_entry_dir((HANDLE)root, &b, n, &li);
    if (r != 0) return (int32_t)r;
    r = kama__root_make_link(&li, isDir, rb, len);
    if (r != 0 && kama_last_os_error() == ERROR_PRIVILEGE_NOT_HELD && ImpersonateSelf(SecurityImpersonation)) {
        kama__privilege_on(L"SeCreateSymbolicLinkPrivilege");
        r = kama__root_make_link(&li, isDir, rb, len);
        const int e = errno; RevertToSelf(); errno = e;
    }
    if (li.kama_dir != (HANDLE)root) { const int e = errno; CloseHandle(li.kama_dir); errno = e; }
    return (int32_t)r;
}
#else
// The console's Win32 makes no symbolic link (see kama_symlink).
static inline int32_t kama_root_symlink(intptr_t root, const char* original, const char* at)
    { (void)root; (void)original; (void)at; kama__os_fail(0, ENOSYS); return -1; }
#endif

#if KAMA__WIN_DESKTOP
// The descriptor a new file or directory is born with: the process's user and group, and `mode` as an access list.
typedef struct kama__newsd { kama__tokid t; BYTE acl[KAMA__ACL_CAP]; SECURITY_DESCRIPTOR sd; } kama__newsd;
static inline int kama__newsd_init(kama__newsd* s, uint32_t mode, int isDir) {
    PSID user, group; kama__wk k;
    if (kama__token_ids(&s->t, &user, &group) != 0 || kama__wk_init(&k) != 0
        || kama__acl_build((PACL)s->acl, mode, isDir, user, group, &k) != 0
        || !InitializeSecurityDescriptor(&s->sd, SECURITY_DESCRIPTOR_REVISION)
        || !SetSecurityDescriptorOwner(&s->sd, user, FALSE) || !SetSecurityDescriptorGroup(&s->sd, group, FALSE)
        || !SetSecurityDescriptorDacl(&s->sd, TRUE, (PACL)s->acl, FALSE)
        || !SetSecurityDescriptorControl(&s->sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    return 0;
}
static inline int32_t kama_root_mkdir_mode(intptr_t root, const char* path, uint32_t mode) {
    kama__newsd s;
    return kama__newsd_init(&s, mode, 1) != 0 ? -1 : kama__root_mkdir(root, path, &s.sd, mode);
}
// kama_open_create_mode beneath a root, in its order: born with the list, or opened without emptying, given the
// list and checked, and only then emptied. A new file that fails the check is removed through its own handle.
static inline int32_t kama_root_open_create_mode(intptr_t root, const char* path, uint32_t mode, int32_t how) {
    kama__newsd s;
    if (kama__newsd_init(&s, mode, 0) != 0) return -1;
    const ACCESS_MASK access = GENERIC_WRITE | READ_CONTROL | WRITE_DAC | (how == 2 ? GENERIC_READ : 0);
    kama__root_op op = { access | DELETE, 2 /* FILE_CREATE */, 0x40UL | 0x00200000UL, 0, &s.sd };
    int made = 1, relist = 1;
    HANDLE h;
    int r = kama__root_resolve((HANDLE)root, path, &op, &h);
    if (r == -1 && errno == EEXIST && how != 3) {
        made = 0;
        op.access = access; op.disposition = 1 /* FILE_OPEN */; op.options = 0x40UL; op.sd = NULL;
        r = kama__root_resolve((HANDLE)root, path, &op, &h);
        if (r == -1 && errno == EACCES) {
            relist = 0;
            op.access = access & ~(ACCESS_MASK)WRITE_DAC;
            r = kama__root_resolve((HANDLE)root, path, &op, &h);
        } else if (r == -1 && errno == ENOENT) {       // a link to nothing yet: its target is made, born with the list
            op.disposition = 3 /* FILE_OPEN_IF */; op.sd = &s.sd;
            r = kama__root_resolve((HANDLE)root, path, &op, &h);
        }
    }
    if (r != 0) return (int32_t)r;
    // A regular file only, as kama_root_open_file says, and before the list is written or the file emptied.
    if (!made && GetFileType(h) != FILE_TYPE_DISK) { CloseHandle(h); return KAMA__ROOT_NOT_FILE; }
    int bad = 0;
    if (made || !relist) {
        const int is = kama__mode_is(h, NULL, mode);
        if (is <= 0) { if (is == 0) kama__os_fail(0, made ? EPERM : EACCES); bad = -1; }
    } else {
        bad = kama__apply_mode(h, mode, 0);
    }
    if (!bad && !made && how == 0) {
        LARGE_INTEGER zero; zero.QuadPart = 0;
        if (!SetFilePointerEx(h, zero, NULL, FILE_BEGIN) || !SetEndOfFile(h)) { kama__os_fail(GetLastError(), EACCES); bad = -1; }
    }
    if (bad) {
        const int e = errno;
        if (made) (void)kama__root_dispose(h);
        CloseHandle(h);
        errno = e;
        return -1;
    }
    const int fd = _open_osfhandle((intptr_t)h, _O_BINARY | _O_NOINHERIT | (how == 1 ? _O_APPEND : 0));
    if (fd < 0) { const int e = errno; if (made) (void)kama__root_dispose(h); CloseHandle(h); errno = e; return -1; }
    return (int32_t)fd;
}
// kama_set_permissions beneath a root: a link at the end is followed by the resolution, and the list is written
// through the handle it reached. The old read-only attribute is cleared on that same file, reopened by its
// handle for the one more right that takes.
static inline int32_t kama_root_set_permissions(intptr_t root, const char* path, uint32_t mode) {
    static const kama__root_op op = { READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES, 1, 0, 0, NULL };
    HANDLE h;
    int r = kama__root_resolve((HANDLE)root, path, &op, &h);
    if (r != 0) return (int32_t)r;
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) { kama__os_fail(GetLastError(), EACCES); return kama__root_closed(h, -1); }
    const DWORD attrs = fi.dwFileAttributes;
    const int isDir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    r = (int)kama__apply_mode(h, mode, isDir);
    if (r == 0 && !isDir && (mode & 0222u) && (attrs & FILE_ATTRIBUTE_READONLY)) {
        const HANDLE wh = ReOpenFile(h, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     FILE_FLAG_BACKUP_SEMANTICS);
        FILE_BASIC_INFO bi; memset(&bi, 0, sizeof bi);   // a zero time is left as it is
        const DWORD cleared = attrs & ~(DWORD)FILE_ATTRIBUTE_READONLY;
        bi.FileAttributes = cleared ? cleared : FILE_ATTRIBUTE_NORMAL;
        if (wh == INVALID_HANDLE_VALUE || !SetFileInformationByHandle(wh, FileBasicInfo, &bi, sizeof bi)) {
            kama__os_fail(GetLastError(), EACCES); r = -1;
        }
        if (wh != INVALID_HANDLE_VALUE) { const int e = errno; CloseHandle(wh); errno = e; }
    }
    return kama__root_closed(h, r);
}
#else
// The console keeps no access list to write (see kama_open_create_mode).
static inline int32_t kama_root_mkdir_mode(intptr_t root, const char* path, uint32_t mode)
    { (void)root; (void)path; (void)mode; kama__os_fail(0, ENOSYS); return -1; }
static inline int32_t kama_root_open_create_mode(intptr_t root, const char* path, uint32_t mode, int32_t how)
    { (void)root; (void)path; (void)mode; (void)how; kama__os_fail(0, ENOSYS); return -1; }
static inline int32_t kama_root_set_permissions(intptr_t root, const char* path, uint32_t mode)
    { (void)root; (void)path; (void)mode; kama__os_fail(0, ENOSYS); return -1; }
#endif

// ---- TCP sockets (Winsock2) ------------------------------------------------
// A SOCKET is UINT_PTR; INVALID_SOCKET reinterpreted as ptrdiff_t is -1, preserving `< 0 == error`.
static inline int32_t kama_net_init(void) {
    static int done = 0;
    if (!done) { WSADATA w; if (WSAStartup(MAKEWORD(2, 2), &w) != 0) { kama__capture_wsa(); return -1; } done = 1; }
    return 0;
}
// Every socket kama opens: `socket()`'s own overlapped default, and never inheritable (KR-174) — a Winsock socket
// is inheritable by default, so a child kept a listening port open after its parent exited.
static inline ptrdiff_t kama__socket(int af, int type, int proto) {
    SOCKET s = WSASocketW(af, type, proto, NULL, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) { kama__capture_wsa(); return -1; }
    return (ptrdiff_t)s;
}
// `family` is kama's 4 or 6, never an AF_* value: those differ per OS (AF_INET6 is 23 here, 30 on macOS).
static inline ptrdiff_t kama_socket_tcp(int32_t family) {
    return kama__socket(family == 6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
}
static inline int32_t kama_set_reuseaddr(ptrdiff_t fd) {
    BOOL one = 1; return (int32_t)setsockopt((SOCKET)fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, (int)sizeof one);
}
// A UDP socket that shares its port with nobody (`UdpPortShare::Alone`, KR-228). Windows lets a LATER socket that sets
// SO_REUSEADDR bind a port another socket holds, unless the holder set this: measured on CI's windows-2025, where a
// `Group` socket took an `Alone` one's port. UDP has no TIME_WAIT, so it costs a restart nothing (a TCP listener's
// would; see kama_set_listen_reuseaddr). POSIX refuses the second bind without it, so the twin there sets nothing.
static inline int32_t kama_set_exclusiveaddr(ptrdiff_t fd) {
    BOOL one = 1; return (int32_t)setsockopt((SOCKET)fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, (int)sizeof one);
}
// A LISTENER sets nothing here (KR-206). POSIX's SO_REUSEADDR lets a new listener take a port whose old connections
// linger in TIME_WAIT, which is what `kama_set_listen_reuseaddr` is for there. Windows' option means something else: a
// socket that sets it may bind a port ANOTHER socket is actively listening on, so with it every kama listener could
// be doubled on one port. Windows already lets a port with TIME_WAIT connections be bound again, so leaving the
// option off loses nothing; Go and Rust set it on Unix only, for exactly this reason.
static inline int32_t kama_set_listen_reuseaddr(ptrdiff_t fd) { (void)fd; return 0; }
// Windows has no port sharing to ask for: its `ListenOptions` carries the backlog only, so nothing calls this.
static inline int32_t kama_set_reuseport(ptrdiff_t fd) { (void)fd; kama__os_fail(0, EINVAL); return -1; }
static inline int32_t kama_listen(ptrdiff_t fd, int32_t backlog) {
    if (listen((SOCKET)fd, (int)backlog) != 0) { kama__capture_wsa(); return -1; }
    return 0;
}
static inline ptrdiff_t kama_accept(ptrdiff_t fd) {
    SOCKET c = accept((SOCKET)fd, (struct sockaddr*)0, (int*)0);
    if (c == INVALID_SOCKET) { kama__capture_wsa(); return -1; }
    (void)SetHandleInformation((HANDLE)c, HANDLE_FLAG_INHERIT, 0);   // whatever it took from the listener (KR-174)
    return (ptrdiff_t)c;
}
// Winsock has no MSG_DONTWAIT: a socket's mode is its own (FIONBIO), which a duplicate does not share.
#define KAMA__NET_DONTWAIT(mode) ((void)(mode), 0)
static inline ptrdiff_t kama_recv(ptrdiff_t fd, uint8_t* buf, size_t n, int32_t mode) {
    (void)mode;
    int r = recv((SOCKET)fd, (char*)buf, (int)n, 0);
    if (r == SOCKET_ERROR) { kama__capture_wsa(); return -1; }
    return (ptrdiff_t)r;
}
static inline ptrdiff_t kama_send(ptrdiff_t fd, const uint8_t* buf, size_t n, int32_t mode) {
    (void)mode;
    int r = send((SOCKET)fd, (const char*)buf, (int)n, 0);
    if (r == SOCKET_ERROR) { kama__capture_wsa(); return -1; }
    return (ptrdiff_t)r;
}
// `TcpStream.sendFile` (KR-207): kama_send_file is at the end of this file, beside the fiber waits it parks on.
static inline int32_t kama_close_socket(ptrdiff_t fd) { return (int32_t)closesocket((SOCKET)fd); }

// ---- UDP datagrams (Winsock2) ----------------------------------------------
static inline ptrdiff_t kama_socket_udp(int32_t family) {
    return kama__socket(family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
}

// ---- Unix-domain sockets (Winsock2, Windows 10 1803+) and who is on the other end -------------------------
// AF_UNIX here is stream-only: `datagram` is refused by the OS, and `UnixDatagram` is not declared for Windows.
static inline ptrdiff_t kama_socket_unix(int32_t datagram) {
    return kama__socket(AF_UNIX, datagram ? SOCK_DGRAM : SOCK_STREAM, 0);
}
// A Windows AF_UNIX socket carries no credentials: the peer's process id is the one fact it knows. Who that
// process runs as is its token's (kama_token_open), read when asked — so unlike Linux's SO_PEERCRED, which
// the kernel recorded at connect, it describes the process that holds that id NOW.
static inline int32_t kama_unix_peer_pid(ptrdiff_t fd, int32_t* pid) {
    ULONG p = 0; DWORD got = 0;
    if (WSAIoctl((SOCKET)fd, SIO_AF_UNIX_GETPEERPID, NULL, 0, &p, (DWORD)sizeof p, &got, NULL, NULL) != 0) {
        kama__capture_wsa(); return -1;
    }
    *pid = (int32_t)p;
    return 0;
}
// A process's access token, to read who it runs as. `pid` 0 is this process. -1 with EACCES when the token
// may not be read (a more privileged process's), ESRCH when there is no such process.
static inline ptrdiff_t kama_token_open(int32_t pid) {
    HANDLE proc = pid == 0 ? GetCurrentProcess() : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!proc) { { const DWORD kama_w_ = GetLastError(); kama__os_fail(kama_w_, kama_w_ == ERROR_ACCESS_DENIED ? EACCES : ESRCH); } return -1; }
    HANDLE tok = NULL;
    BOOL ok = OpenProcessToken(proc, TOKEN_QUERY, &tok);
    const DWORD okErr = ok ? 0 : GetLastError();   // before CloseHandle may overwrite it
    if (pid != 0) CloseHandle(proc);
    if (!ok) { kama__os_fail(okErr, EACCES); return -1; }
    return (ptrdiff_t)tok;
}
static inline void kama_token_close(ptrdiff_t tok) { CloseHandle((HANDLE)tok); }
static inline int32_t kama_getpid(void) { return (int32_t)GetCurrentProcessId(); }

// ---- other processes: liveness and identity (std::process, KR-219) ----------------------------------------------
// 1 when a live process has this id, 0 when none does, -1 on error. A process that has exited is gone here, even while
// a handle to it is held — `WaitForSingleObject`, not `GetExitCodeProcess == STILL_ACTIVE`, which an exit code of 259
// fakes. ACCESS_DENIED is a process that exists and is another account's.
static inline int32_t kama_proc_exists(int32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) {
        const DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED) return 1;
        if (e == ERROR_INVALID_PARAMETER) return 0;
        kama__os_fail(e, EINVAL); return -1;
    }
    const DWORD w = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return w == WAIT_TIMEOUT ? 1 : 0;
}
// A live process's creation time, as the kernel recorded it at creation (100 ns ticks since 1601). 1, 0 gone, -1.
static inline int32_t kama__proc_created(int32_t pid, uint64_t* ft) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) {
        const DWORD e = GetLastError();
        if (e == ERROR_INVALID_PARAMETER) return 0;
        kama__os_fail(e, e == ERROR_ACCESS_DENIED ? EACCES : EINVAL); return -1;
    }
    if (WaitForSingleObject(h, 0) != WAIT_TIMEOUT) { CloseHandle(h); return 0; }
    FILETIME c, x, k, u;
    const BOOL ok = GetProcessTimes(h, &c, &x, &k, &u);
    const DWORD e = GetLastError();
    CloseHandle(h);
    if (!ok) { kama__os_fail(e, EACCES); return -1; }
    *ft = ((uint64_t)c.dwHighDateTime << 32) | c.dwLowDateTime;
    return 1;
}
// The stamp: the creation time alone — absolute and set once, so it tells two processes with one id apart across
// reboots too. 1 found, 0 gone, -1 on error.
static inline int32_t kama_proc_stamp(int32_t pid, uint8_t* boot16, uint64_t* start) {
    memset(boot16, 0, 16);
    return kama__proc_created(pid, start);
}
static inline int32_t kama_proc_started_ns(int32_t pid, int64_t* out) {
    uint64_t ft = 0; const int32_t r = kama__proc_created(pid, &ft);
    if (r == 1) *out = ((int64_t)ft - 116444736000000000ll) * 100ll;
    return r;
}
// The boot time, as now less the time since boot — moves with the clock; for display.
static inline int32_t kama_boot_time_ns(int64_t* out) {
    FILETIME now; GetSystemTimeAsFileTime(&now);
    const int64_t n = (int64_t)(((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime);
    *out = (n - 116444736000000000ll) * 100ll - (int64_t)GetTickCount64() * 1000000ll;
    return 0;
}

// ---- descriptors (std::io::Descriptor) and passing them to another process ------------------------------------
// A `Descriptor` here is either a C-runtime descriptor (kind 0 — what a `File` holds) or a SOCKET (kind 1), and
// the two are closed, duplicated and passed by different calls.
static inline int32_t kama_desc_close(ptrdiff_t h, int32_t kind) {
    return kind == 1 ? (int32_t)closesocket((SOCKET)h) : (int32_t)_close((int)h);
}
static inline int32_t kama_desc_is_socket(ptrdiff_t h, int32_t kind) { (void)h; return kind == 1; }
static inline int32_t kama_desc_kind_fits(int32_t kind, int32_t socket) { return (kind == 1) == (socket != 0); }
static inline ptrdiff_t kama_desc_dup(ptrdiff_t h, int32_t kind) {
    if (kind == 1) {
        WSAPROTOCOL_INFOW info;
        if (WSADuplicateSocketW((SOCKET)h, GetCurrentProcessId(), &info) != 0) { kama__capture_wsa(); return -1; }
        SOCKET s = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &info, 0, WSA_FLAG_NO_HANDLE_INHERIT);
        if (s == INVALID_SOCKET) { kama__capture_wsa(); return -1; }
        return (ptrdiff_t)s;
    }
    int d = _dup((int)h);   // errno set by the CRT on failure
    if (d >= 0) (void)SetHandleInformation((HANDLE)_get_osfhandle(d), HANDLE_FLAG_INHERIT, 0);   // KR-174
    return (ptrdiff_t)d;
}
// Windows has no SCM_RIGHTS. The equivalent is to put each handle INTO the peer process — the socket's
// `WSADuplicateSocketW`, a file's `DuplicateHandle` — using the peer's pid (SIO_AF_UNIX_GETPEERPID), then send
// the peer what it needs to find them, ahead of the bytes: a frame of "KFD1", a count, and per descriptor its
// kind, a size, and either the WSAPROTOCOL_INFOW or the handle value as the peer sees it. Both ends are kama —
// this is a convention between them, where POSIX's is the kernel's and reaches any program. Since each handle
// already exists in the peer when this returns, the sender may close its own at once.
#define KAMA__FD_MAX 253          // Linux's SCM_MAX_FD — the most one message carries on any OS here
#define KAMA__FD_MAGIC 0x3144464Bu   // "KFD1" little-endian
// A frame begun is finished, whatever the socket's mode: half of one cannot be taken back, so a would-block inside it
// waits (on a fiber, parked; on a thread, in select) until `by`. `io` is the socket's registration (KR-3 step 5).
static inline int32_t kama__net_await(ptrdiff_t fd, void* io, int32_t interest, uint64_t by);
static inline void    kama__net_leave(void);
static inline int32_t kama__sock_send_all(SOCKET s, const uint8_t* p, size_t n, void* io, uint64_t by) {
    while (n > 0) {
        int r = send(s, (const char*)p, (int)n, 0);
        if (r == SOCKET_ERROR) {
            kama__capture_wsa();
            if (errno == EAGAIN && kama__net_await((ptrdiff_t)s, io, 2, by)) continue;
            return -1;
        }
        p += r; n -= (size_t)r;
    }
    return 0;
}
static inline int32_t kama__sock_recv_all(SOCKET s, uint8_t* p, size_t n, void* io, uint64_t by) {
    while (n > 0) {
        int r = recv(s, (char*)p, (int)n, 0);
        if (r == SOCKET_ERROR) {
            kama__capture_wsa();
            if (errno == EAGAIN && kama__net_await((ptrdiff_t)s, io, 1, by)) continue;
            return -1;
        }
        if (r == 0) { kama__os_fail(0, ECONNRESET); return -1; }   // the frame was cut short
        p += r; n -= (size_t)r;
    }
    return 0;
}
static inline ptrdiff_t kama__send_fds(ptrdiff_t sock, const uint8_t* buf, size_t n, const ptrdiff_t* hs, const int32_t* kinds, size_t count,
                                       void* io, int32_t mode, uint64_t by) {
    if (count == 0 || count > KAMA__FD_MAX || n == 0) { kama__os_fail(0, EINVAL); return -1; }
    // Writable first: once a handle is in the peer the frame must go, so a socket the program made non-blocking may
    // answer WouldBlock only here, and a retry never puts a handle into the peer twice.
    if (mode & (KAMA_NET_PROGRAM_NB | KAMA_NET_KAMA_NB)) {
        fd_set w; FD_ZERO(&w); FD_SET((SOCKET)sock, &w);
        struct timeval now = { 0, 0 };
        const int ready = select(0, NULL, &w, NULL, &now);
        if (ready == SOCKET_ERROR) { kama__capture_wsa(); return -1; }
        if (ready == 0) {
            if (mode & KAMA_NET_PROGRAM_NB) { kama__os_fail(WSAEWOULDBLOCK, EAGAIN); return -1; }
            if (!kama__net_await(sock, io, 2, by)) return -1;
        }
    }
    int32_t pid = 0;
    if (kama_unix_peer_pid(sock, &pid) != 0) return -1;
    const size_t rec = 8 + sizeof(WSAPROTOCOL_INFOW), cap = 8 + count * rec;
    uint8_t* f = (uint8_t*)kama_alloc(cap, sizeof(void*));
    if (!f) { kama__os_fail(0, ENOMEM); return -1; }
    uint32_t hdr[2] = { KAMA__FD_MAGIC, (uint32_t)count };
    memcpy(f, hdr, 8);
    size_t at = 8;
    HANDLE target = NULL;
    for (size_t i = 0; i < count; ++i) {
        uint32_t kind = kinds[i] == 1 ? 1u : 0u, size;
        if (kind == 1) {
            WSAPROTOCOL_INFOW info;
            if (WSADuplicateSocketW((SOCKET)hs[i], (DWORD)pid, &info) != 0) { kama__capture_wsa(); goto fail; }
            size = (uint32_t)sizeof info;
            memcpy(f + at + 8, &info, sizeof info);
        } else {
            if (!target && !(target = OpenProcess(PROCESS_DUP_HANDLE, FALSE, (DWORD)pid))) { kama__os_fail(GetLastError(), EACCES); goto fail; }
            HANDLE mine = (HANDLE)_get_osfhandle((int)hs[i]), theirs = NULL;
            if (mine == INVALID_HANDLE_VALUE) { kama__os_fail(0, EBADF); goto fail; }
            if (!DuplicateHandle(GetCurrentProcess(), mine, target, &theirs, 0, FALSE, DUPLICATE_SAME_ACCESS)) { kama__os_fail(GetLastError(), EACCES); goto fail; }
            uint64_t v = (uint64_t)(uintptr_t)theirs;
            size = 8;
            memcpy(f + at + 8, &v, 8);
        }
        memcpy(f + at, &kind, 4);
        memcpy(f + at + 4, &size, 4);
        at += 8 + size;
    }
    if (target) CloseHandle(target);
    int32_t ok = kama__sock_send_all((SOCKET)sock, f, at, io, by) == 0 && kama__sock_send_all((SOCKET)sock, buf, n, io, by) == 0;
    kama_free(f, cap, sizeof(void*));
    return ok ? (ptrdiff_t)n : -1;
fail:
    if (target) CloseHandle(target);
    kama_free(f, cap, sizeof(void*));
    return -1;
}
// A frame's wait holds the frame's buffer and the handles it has made, so at the isolate's landing (KR-502) the wait
// answers as a deadline would, they are released, and only then does the fiber end, here.
static inline ptrdiff_t kama_send_fds(ptrdiff_t sock, const uint8_t* buf, size_t n, const ptrdiff_t* hs, const int32_t* kinds, size_t count,
                                      void* io, int32_t mode, uint64_t by) {
    const ptrdiff_t r = kama__send_fds(sock, buf, n, hs, kinds, count, io, mode, by);
    kama__net_leave();
    return r;
}
static inline ptrdiff_t kama__recv_fds(ptrdiff_t sock, uint8_t* buf, size_t n, ptrdiff_t* hs, int32_t* kinds, size_t cap, size_t* count,
                                       void* io, int32_t mode, uint64_t by) {
    (void)mode;                                                   // the peek below answers WouldBlock before a frame begins
    *count = 0;
    uint32_t hdr[2];
    int first = recv((SOCKET)sock, (char*)hdr, 8, MSG_PEEK);
    if (first == SOCKET_ERROR) { kama__capture_wsa(); return -1; }
    if (first == 0) return 0;                                     // end of stream: nothing was sent
    if (kama__sock_recv_all((SOCKET)sock, (uint8_t*)hdr, 8, io, by) != 0) return -1;
    if (hdr[0] != KAMA__FD_MAGIC || hdr[1] == 0 || hdr[1] > KAMA__FD_MAX) { kama__os_fail(0, EINVAL); return -1; }
    size_t got = 0; int bad = 0;
    for (uint32_t i = 0; i < hdr[1]; ++i) {
        uint32_t ks[2];
        if (kama__sock_recv_all((SOCKET)sock, (uint8_t*)ks, 8, io, by) != 0) { bad = 1; break; }
        if (ks[1] > sizeof(WSAPROTOCOL_INFOW)) { kama__os_fail(0, EINVAL); bad = 1; break; }
        union { WSAPROTOCOL_INFOW info; uint64_t v; } p;
        if (kama__sock_recv_all((SOCKET)sock, (uint8_t*)&p, ks[1], io, by) != 0) { bad = 1; break; }
        ptrdiff_t h = -1;
        if (ks[0] == 1) {
            SOCKET s = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &p.info, 0, WSA_FLAG_NO_HANDLE_INHERIT);
            if (s == INVALID_SOCKET) { kama__capture_wsa(); bad = 1; break; }
            h = (ptrdiff_t)s;
        } else {
            int fd = _open_osfhandle((intptr_t)p.v, 0);
            if (fd < 0) { CloseHandle((HANDLE)(uintptr_t)p.v); kama__os_fail(0, EBADF); bad = 1; break; }
            h = (ptrdiff_t)fd;
        }
        if (got < cap) { hs[got] = h; kinds[got] = (int32_t)ks[0]; ++got; }
        else { kama_desc_close(h, (int32_t)ks[0]); bad = 1; kama__os_fail(0, EMSGSIZE); }
    }
    if (bad) { for (size_t i = 0; i < got; ++i) kama_desc_close(hs[i], kinds[i]); return -1; }
    int r;
    for (;;) {                                                    // the bytes the frame carries: still inside it
        r = recv((SOCKET)sock, (char*)buf, (int)n, 0);
        if (r != SOCKET_ERROR) break;
        kama__capture_wsa();
        if (errno == EAGAIN && kama__net_await(sock, io, 1, by)) continue;
        for (size_t i = 0; i < got; ++i) kama_desc_close(hs[i], kinds[i]);
        return -1;
    }
    *count = got;
    return (ptrdiff_t)r;
}
static inline ptrdiff_t kama_recv_fds(ptrdiff_t sock, uint8_t* buf, size_t n, ptrdiff_t* hs, int32_t* kinds, size_t cap, size_t* count,
                                      void* io, int32_t mode, uint64_t by) {
    const ptrdiff_t r = kama__recv_fds(sock, buf, n, hs, kinds, cap, count, io, mode, by);
    kama__net_leave();                                            // after the handles it made are closed (above)
    return r;
}
#if KAMA__WIN_DESKTOP
// A SID of a token — `which` 0 its user, 1 its primary group, 2+i its i-th group — copied into out[cap].
// Returns the SID's length (at most SECURITY_MAX_SID_SIZE, 68), 0 past the last group, or -1.
static inline int32_t kama_token_sid(ptrdiff_t tok, int32_t which, uint8_t* out, size_t cap) {
    TOKEN_INFORMATION_CLASS cls = which == 0 ? TokenUser : which == 1 ? TokenPrimaryGroup : TokenGroups;
    DWORD n = 0;
    (void)GetTokenInformation((HANDLE)tok, cls, NULL, 0, &n);
    if (n == 0) { kama__os_fail(GetLastError(), EACCES); return -1; }
    // Through the allocation funnel (check-alloc-funnel.sh), with the size it was asked for: `n` is rewritten
    // by the second call, so the release names `sz`. Aligned for the pointers the TOKEN_* structs hold.
    const size_t sz = (size_t)n, al = sizeof(void*);
    BYTE* buf = (BYTE*)kama_alloc(sz, al);
    if (!buf) { kama__os_fail(0, ENOMEM); return -1; }
    if (!GetTokenInformation((HANDLE)tok, cls, buf, n, &n)) { const DWORD kama_w_ = GetLastError(); kama_free(buf, sz, al); kama__os_fail(kama_w_, EACCES); return -1; }
    PSID sid;
    if (which == 0)      sid = ((TOKEN_USER*)(void*)buf)->User.Sid;
    else if (which == 1) sid = ((TOKEN_PRIMARY_GROUP*)(void*)buf)->PrimaryGroup;
    else {
        TOKEN_GROUPS* g = (TOKEN_GROUPS*)(void*)buf;
        DWORD i = (DWORD)(which - 2);
        if (i >= g->GroupCount) { kama_free(buf, sz, al); return 0; }
        sid = g->Groups[i].Sid;
    }
    DWORD len = GetLengthSid(sid);
    memcpy(out, sid, len < cap ? len : cap);
    kama_free(buf, sz, al);
    return (int32_t)len;
}
// The account a SID names: its name and its domain, each as UTF-8 into its own buffer with its length.
// -1 with ENOENT when no account has that SID.
static inline int32_t kama_sid_name(const uint8_t* sid, uint8_t* name, size_t ncap, int32_t* nlen,
                                    uint8_t* dom, size_t dcap, int32_t* dlen) {
    WCHAR wn[257], wd[257]; DWORD cn = 257, cd = 257; SID_NAME_USE use;
    if (!LookupAccountSidW(NULL, (PSID)sid, wn, &cn, wd, &cd, &use)) {
        { const DWORD kama_w_ = GetLastError(); kama__os_fail(kama_w_, kama_w_ == ERROR_NONE_MAPPED ? ENOENT : EACCES); } return -1;
    }
    *nlen = cn ? WideCharToMultiByte(CP_UTF8, 0, wn, (int)cn, (char*)name, (int)ncap, NULL, NULL) : 0;
    *dlen = cd ? WideCharToMultiByte(CP_UTF8, 0, wd, (int)cd, (char*)dom, (int)dcap, NULL, NULL) : 0;
    return 0;
}

// The profile directory Windows records for the account a SID names — `ProfileList\<SID>\ProfileImagePath`,
// its `%SystemDrive%`-style variables expanded — as UTF-8: its length, with up to `cap` bytes of it copied into out
// (the caller asks again with room when it is longer), or -1 with ENOENT when that account has no profile here.
// The SID's text is written out (`S-1-5-21-…`, what ConvertSidToStringSid prints) rather than pulling in <sddl.h>,
// as the kama side does for `UserId.sid()`.
static inline size_t kama__dec(wchar_t* at, unsigned long long v) {
    wchar_t digits[24]; size_t n = 0;
    do { digits[n++] = (wchar_t)(L'0' + (int)(v % 10)); v /= 10; } while (v);
    for (size_t i = 0; i < n; ++i) at[i] = digits[n - 1 - i];
    return n;
}
static inline ptrdiff_t kama_sid_home(const uint8_t* sid, uint8_t* out, size_t cap) {
    static const wchar_t base[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList\\";
    wchar_t key[sizeof base / sizeof base[0] + 16 * 12];
    size_t k = 0;
    for (; base[k]; ++k) key[k] = base[k];
    unsigned long long auth = 0;
    for (int i = 2; i < 8; ++i) auth = auth * 256u + sid[i];
    key[k++] = L'S'; key[k++] = L'-'; k += kama__dec(key + k, sid[0]); key[k++] = L'-'; k += kama__dec(key + k, auth);
    for (int i = 0; i < sid[1] && i < 15; ++i) {
        const uint8_t* p = sid + 8 + 4 * i;
        key[k++] = L'-';
        k += kama__dec(key + k, (unsigned long long)p[0] | (unsigned long long)p[1] << 8
                                | (unsigned long long)p[2] << 16 | (unsigned long long)p[3] << 24);
    }
    key[k] = 0;
    wchar_t path[1024]; DWORD bytes = (DWORD)sizeof path;
    const LSTATUS st = RegGetValueW(HKEY_LOCAL_MACHINE, key, L"ProfileImagePath", RRF_RT_REG_SZ, NULL, path, &bytes);
    if (st != ERROR_SUCCESS) {
        kama__os_fail((unsigned long)st, st == ERROR_FILE_NOT_FOUND ? ENOENT : st == ERROR_ACCESS_DENIED ? EACCES : EINVAL);
        return -1;
    }
    size_t len = 0;
    char* u = kama__utf8(path, &len);
    if (!u) return -1;
    memcpy(out, u, len < cap ? len : cap);
    kama_free(u, len + 1, 1);
    return (ptrdiff_t)len;
}
#else
// The console's Win32 reads no token's SIDs, names no account and keeps no profile list: who a title runs as is the
// platform's own user model, not a Windows account.
static inline int32_t kama_token_sid(ptrdiff_t tok, int32_t which, uint8_t* out, size_t cap)
    { (void)tok; (void)which; (void)out; (void)cap; kama__os_fail(0, ENOSYS); return -1; }
static inline int32_t kama_sid_name(const uint8_t* sid, uint8_t* name, size_t ncap, int32_t* nlen,
                                    uint8_t* dom, size_t dcap, int32_t* dlen)
    { (void)sid; (void)name; (void)ncap; (void)nlen; (void)dom; (void)dcap; (void)dlen; kama__os_fail(0, ENOSYS); return -1; }
static inline ptrdiff_t kama_sid_home(const uint8_t* sid, uint8_t* out, size_t cap)
    { (void)sid; (void)out; (void)cap; kama__os_fail(0, ENOSYS); return -1; }
#endif

// The three pieces the shared address calls (below the platform split) need from each platform: the native
// handle type, turning a failed call's error into errno, and the same for a failed connect.
typedef SOCKET kama__sock;
static inline int32_t kama__sock_fail(void) { kama__capture_wsa(); return -1; }
// A connect's error differs from any other call's twice here. Winsock reports a non-blocking connect IN FLIGHT as
// WSAEWOULDBLOCK, where POSIX says EINPROGRESS — the one spelling every caller tests — so a connect's becomes
// EINPROGRESS (a recv's or an accept's WSAEWOULDBLOCK stays EAGAIN). And for a Unix path (`path` non-NULL),
// WSAECONNREFUSED is also Windows' answer when NOTHING is at the path, where POSIX says ENOENT: kama tells the two
// apart by looking, so a missing socket file is NotFound on every OS. Both measured on Windows 11 26200: a connect
// with room in the queue answers WSAEWOULDBLOCK, then polls writable with SO_ERROR 0; a path with no file answers
// WSAECONNREFUSED, blocking or not. A path is at most 107 bytes (kama_unix_path_max), so it fits w[] whole.
// A path whose DIRECTORY is not there answers WSAENETDOWN instead, and is NotFound too. Either way the code kept is
// Winsock's (10061, 10050): `rawOsError()` is what the OS answered, whatever kind kama reads it as, as Rust's
// `raw_os_error` stands apart from `kind`. The file probe's own ERROR_FILE_NOT_FOUND was reported once, a code no
// call returned.
static inline int32_t kama__connect_fail(const uint8_t* path, size_t n) {
    const int e = WSAGetLastError();
    if ((e == WSAECONNREFUSED || e == WSAENETDOWN) && path && n > 0 && n < 128) {
        wchar_t w[128];
        const int k = MultiByteToWideChar(CP_UTF8, 0, (const char*)path, (int)n, w, 127);
        if (k > 0) {
            w[k] = 0;
            if (GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES) {
                const DWORD g = GetLastError();
                if (g == ERROR_FILE_NOT_FOUND || g == ERROR_PATH_NOT_FOUND) { kama__os_fail((unsigned long)e, ENOENT); return -1; }
            }
        }
    }
    kama__os_fail((unsigned long)e, e == WSAEWOULDBLOCK ? EINPROGRESS : kama__wsa_errno(e));
    return -1;
}
// A bind's WSAEACCES is an address another socket holds, which POSIX reports as EADDRINUSE: Winsock answers ACCESS, not
// INUSE, when the two sockets' sharing options disagree (an `Alone` socket's SO_EXCLUSIVEADDRUSE against a `Group`
// socket's SO_REUSEADDR, measured on CI's windows-2025 as `net_udp_share` bit 2) or the holder runs as another user
// account (Microsoft's "Using SO_REUSEADDR and SO_EXCLUSIVEADDRUSE" tables), and for a port Windows has reserved
// (`netsh int ipv4 show excludedportrange`). The same event, so the same IoError; the code kept is Winsock's 10013. The
// one other WSAEACCES a bind returns, a datagram socket on a broadcast address without SO_BROADCAST, reads the same.
static inline int32_t kama__bind_fail(void) {
    const int e = WSAGetLastError();
    kama__os_fail((unsigned long)e, e == WSAEACCES ? EADDRINUSE : kama__wsa_errno(e));
    return -1;
}

// ---- socket options ----------------------------------------------------------
static inline int32_t kama_set_nonblocking(ptrdiff_t fd, int32_t on) {
    u_long mode = on ? 1u : 0u;
    if (ioctlsocket((SOCKET)fd, FIONBIO, &mode) != 0) { kama__capture_wsa(); return -1; }
    return 0;
}
static inline int32_t kama_set_broadcast(ptrdiff_t fd, int32_t on) {
    BOOL v = on ? 1 : 0;
    if (setsockopt((SOCKET)fd, SOL_SOCKET, SO_BROADCAST, (const char*)&v, (int)sizeof v) != 0) { kama__capture_wsa(); return -1; }
    return 0;
}
static inline int32_t kama_set_nodelay(ptrdiff_t fd, int32_t on) {
    BOOL v = on ? 1 : 0;
    if (setsockopt((SOCKET)fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&v, (int)sizeof v) != 0) { kama__capture_wsa(); return -1; }
    return 0;
}
// Resolve a non-blocking connect: 0 = connected; -1 with errno set to the pending/failed cause. SO_ERROR on
// Winsock is a WSA code, so translate it (mirror kama__capture_wsa) into the uniform errno set.
static inline int32_t kama_socket_error(ptrdiff_t fd) {
    int soerr = 0; int l = (int)sizeof soerr;
    if (getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char*)&soerr, &l) != 0) { kama__capture_wsa(); return -1; }
    if (soerr != 0) { kama__os_fail((unsigned long)soerr, kama__wsa_errno(soerr)); return -1; }
    return 0;
}

// ---- process (std::process; Win32 CreateProcessW) --------------------------
// Same seam + EXACT signatures as the POSIX branch — process.kama is byte-identical across platforms. The
// argv-vector helpers (kama_argv_*) are platform-agnostic; kama_envp_build returns the SAME char*[] shape as
// POSIX (so process.kama frees it with kama_argv_free), and kama_proc_spawn converts argv[]/envp[] into the
// Windows command-line string + double-NUL env block on the fly — in UTF-8, then to UTF-16 at the call.
static inline void* kama_argv_new(int32_t n) { return kama__sized_zeroed(((size_t)n + 1) * sizeof(char*)); }
static inline void  kama_argv_set(void* v, int32_t i, const char* s) { ((char**)v)[i] = kama__sized_strdup(s ? s : ""); }
static inline void  kama_argv_free(void* v) {
    if (!v) return;
    for (char** p = (char**)v; *p; ++p) kama__sized_free(*p);
    kama__sized_free(v);
}
// Merge the inherited env (unless `clear`) with each "KEY=VALUE" override (replace-by-KEY, else append) into
// a fresh char*[] of sized blocks — identical semantics to the POSIX kama_envp_build. The inherited half is read
// from GetEnvironmentStringsW, the process's own UTF-16 block, converted to UTF-8 — NOT `_environ`, which is
// that block re-encoded through the ANSI code page. The hidden `=C:=...` drive entries are dropped, as the
// CRT drops them.
static inline void* kama_envp_build(void* overridesV, int32_t clear) {
    char** ov = (char**)overridesV;
    int nov = 0; if (ov) while (ov[nov]) nov++;
    wchar_t* blk = clear ? NULL : GetEnvironmentStringsW();
    int nbase = 0; if (blk) for (wchar_t* p = blk; *p; p += wcslen(p) + 1) nbase++;
    char** out = (char**)kama__sized_zeroed(((size_t)nbase + (size_t)nov + 1) * sizeof(char*));
    int k = 0;
    if (blk) for (wchar_t* p = blk; *p; p += wcslen(p) + 1) {
        if (*p == L'=') continue;
        size_t elen = 0;
        char* e = kama__utf8(p, &elen);                                     // kama_alloc(elen + 1, 1)
        if (!e) continue;
        const char* eq = strchr(e, '=');
        size_t klen = eq ? (size_t)(eq - e) : strlen(e);
        int overridden = 0;
        for (int j = 0; j < nov; j++) {
            const char* o = ov[j]; const char* oeq = strchr(o, '=');
            size_t olen = oeq ? (size_t)(oeq - o) : strlen(o);
            if (olen == klen && _strnicmp(o, e, klen) == 0) { overridden = 1; break; }   // Windows env is case-insensitive
        }
        if (!overridden) out[k++] = kama__sized_strdup(e);                  // the vector's strings are sized blocks
        kama_free(e, elen + 1, 1);
    }
    if (blk) FreeEnvironmentStringsW(blk);
    for (int j = 0; j < nov; j++) out[k++] = kama__sized_strdup(ov[j]);
    out[k] = NULL;
    return out;
}
// argv[] -> a single Win32 command line with MSVCRT/CommandLineToArgvW quoting (quote args with space/tab/
// newline/vtab/quote/empty; double a run of backslashes that precedes a `"` or the closing quote, and escape
// each embedded `"`). Ref: Daniel Colascione, "Everyone quotes command line arguments the wrong way."
static inline char* kama__win_cmdline(char** argv) {
    size_t total = 1;
    for (char** a = argv; *a; a++) total += 2 * strlen(*a) + 3;   // worst case: full backslash doubling + 2 quotes + space
    char* buf = (char*)kama__sized_alloc(total);                  // worst case, so it is released by its header
    if (!buf) return NULL;
    char* w = buf;
    for (char** a = argv; *a; a++) {
        if (a != argv) *w++ = ' ';
        const char* s = *a;
        int needQuote = (*s == '\0');
        for (const char* p = s; *p; p++) if (*p==' '||*p=='\t'||*p=='\n'||*p=='\v'||*p=='"') { needQuote = 1; break; }
        if (!needQuote) { for (const char* p = s; *p; p++) *w++ = *p; continue; }
        *w++ = '"';
        for (size_t i = 0; s[i]; ) {
            size_t nbs = 0;
            while (s[i] == '\\') { nbs++; i++; }
            if (s[i] == '\0')      { for (size_t k=0;k<nbs*2;k++)   *w++='\\'; break; }
            else if (s[i] == '"')  { for (size_t k=0;k<nbs*2+1;k++) *w++='\\'; *w++='"'; i++; }
            else                   { for (size_t k=0;k<nbs;k++)     *w++='\\'; *w++=s[i]; i++; }
        }
        *w++ = '"';
    }
    *w = '\0';
    return buf;
}
// char*[] "KEY=VALUE" -> a Win32 environment block (each string NUL-terminated, the whole block ending in an
// extra NUL), with its byte length in *outLen so the embedded NULs survive the UTF-16 conversion. NULL envp
// means inherit (kama_proc_spawn passes NULL straight through to CreateProcessW).
static inline char* kama__win_envblock(char** envp, size_t* outLen) {
    size_t total = 2;                                  // final "\0\0" (also the empty-block case)
    for (char** e = envp; *e; e++) total += strlen(*e) + 1;
    char* buf = (char*)kama__sized_alloc(total);
    if (!buf) return NULL;
    char* w = buf;
    for (char** e = envp; *e; e++) { size_t l = strlen(*e); memcpy(w, *e, l); w += l; *w++ = '\0'; }
    *w++ = '\0'; *w = '\0';
    *outLen = total;
    return buf;
}
// A child's pipe (KR-3 step 8, C5), over CRT fds so File{int32 fd} works unchanged: a named pipe pair whose PARENT end
// is overlapped, so a fiber parks on its reads and writes (kama_file_read), and whose child end is synchronous, so the
// child reads and writes a plain stream. `parentWrites`: the parent keeps the write end (a child's stdin), else the
// read end. The name is \\.\pipe\kama-<pid>-<n>-<random>, made with FILE_FLAG_FIRST_PIPE_INSTANCE and one instance:
// a name another process holds fails the server, a client that connects before ours fails ours, and either way the
// pair is made again under a new name. The documented calls, as libuv, Python, Zig, .NET and Rust before 1.89 make it
// (Rust 1.89's unnamed pipe is NtCreateNamedPipeFile, which Microsoft does not document). The child's end asks for
// the attribute access libuv's does. Neither end is inheritable; kama_proc_spawn names the child's for the one call.
// Measured: an overlapped read of 256 MiB runs as fast as `_pipe`'s blocking one (bench/winio/pipes.c).
#ifndef BCRYPT_USE_SYSTEM_PREFERRED_RNG
#  define BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002   // <bcrypt.h>'s, which this header does not pull (kama_random.h does)
#endif
// The name's random part, from BCryptGenRandom looked up once: a name another process cannot guess cannot be taken
// ahead of us. Where it is missing the clock stands in; the pair is still checked, so that costs only a retry.
static inline uint64_t kama__pipe_salt(void) {
    typedef LONG (WINAPI *gen_t)(PVOID, PUCHAR, ULONG, ULONG);
    static void* gen;
    void* g = __atomic_load_n(&gen, __ATOMIC_ACQUIRE);
    if (!g) {
        HMODULE m = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        g = m ? (void*)GetProcAddress(m, "BCryptGenRandom") : NULL;
        if (g) __atomic_store_n(&gen, g, __ATOMIC_RELEASE);
    }
    uint64_t v = 0;
    if (!g || ((gen_t)g)(NULL, (PUCHAR)&v, (ULONG)sizeof v, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER q; QueryPerformanceCounter(&q); v = (uint64_t)q.QuadPart;
    }
    return v;
}
static inline int kama__pipe_hex(wchar_t* w, int k, uint64_t v) {
    int n = 1;
    for (uint64_t t = v >> 4; t; t >>= 4) n++;
    for (int i = n - 1; i >= 0; i--, v >>= 4) w[k + i] = L"0123456789abcdef"[v & 15];
    return k + n;
}
static inline int32_t kama_pipe(int32_t parentWrites, int32_t* outRd, int32_t* outWr) {
    static volatile LONG serial;
    for (int attempt = 0; attempt < 16; attempt++) {
        wchar_t name[64];
        int k = 0;
        for (const wchar_t* p = L"\\\\.\\pipe\\kama-"; *p; p++) name[k++] = *p;
        k = kama__pipe_hex(name, k, GetCurrentProcessId()); name[k++] = L'-';
        k = kama__pipe_hex(name, k, (uint64_t)(ULONG)InterlockedIncrement(&serial)); name[k++] = L'-';
        k = kama__pipe_hex(name, k, kama__pipe_salt()); name[k] = 0;
        HANDLE ours = CreateNamedPipeW(name, (parentWrites ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND)
                                             | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                       1, 65536, 65536, 0, NULL);
        DWORD e = ours == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        if (e == ERROR_ACCESS_DENIED || e == ERROR_PIPE_BUSY) continue;              // the name is another's
        HANDLE theirs = INVALID_HANDLE_VALUE;
        if (!e) {
            theirs = CreateFileW(name, parentWrites ? GENERIC_READ | FILE_WRITE_ATTRIBUTES : GENERIC_WRITE | FILE_READ_ATTRIBUTES,
                                 0, NULL, OPEN_EXISTING, 0, NULL);
            if (theirs == INVALID_HANDLE_VALUE) {
                e = GetLastError();
                CloseHandle(ours);
                if (e == ERROR_PIPE_BUSY) continue;                                  // another client connected first
            }
        }
        if (e) {
            kama__os_fail(e, e == ERROR_TOO_MANY_OPEN_FILES ? EMFILE
                             : (e == ERROR_NOT_ENOUGH_MEMORY || e == ERROR_NO_SYSTEM_RESOURCES) ? ENOMEM : EINVAL);
            return -1;
        }
        const int o = _open_osfhandle((intptr_t)ours, _O_BINARY | _O_NOINHERIT);
        if (o < 0) { CloseHandle(ours); CloseHandle(theirs); return -1; }               // errno: the CRT's (EMFILE)
        const int t = _open_osfhandle((intptr_t)theirs, _O_BINARY | _O_NOINHERIT);
        if (t < 0) { _close(o); CloseHandle(theirs); return -1; }
        *outRd = (int32_t)(parentWrites ? t : o); *outWr = (int32_t)(parentWrites ? o : t);
        return 0;
    }
    kama__os_fail(ERROR_PIPE_BUSY, EAGAIN);
    return -1;
}
// The program CreateProcessW is told to start when it is named WITH a directory part (KR-380): resolved against the
// current directory, as the file APIs resolve a path, with `.exe` added when the name has no such ending and that file
// exists (Rust's `resolve_exe` does both). Without an application name Windows finds the program from the command line,
// and its search takes a name holding only `/` for a bare one: with NoDefaultCurrentDirectoryInExePath set,
// `sub/tool.exe` was "not found" while `sub\tool.exe` started. A bare name gives NULL and keeps that search. The command
// line, and so the child's argv[0], stays as written. Released by kama__wfree.
static inline wchar_t* kama__win_program(const char* prog) {
    if (!prog || !(strchr(prog, '/') || strchr(prog, '\\') || strchr(prog, ':'))) return NULL;
    wchar_t* w = kama__wide(prog, -1);
    if (!w) return NULL;
    DWORD n = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t* full = n ? (wchar_t*)kama__sized_alloc((size_t)(n + 4) * sizeof(wchar_t)) : NULL;   // room for ".exe"
    DWORD got = full ? GetFullPathNameW(w, n, full, NULL) : 0;
    kama__wfree(w);
    if (!got || got >= n) { kama__wfree(full); return NULL; }
    if (got < 4 || _wcsicmp(full + got - 4, L".exe") != 0) {
        memcpy(full + got, L".exe", 5 * sizeof(wchar_t));
        DWORD a = GetFileAttributesW(full);
        if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) full[got] = 0;
    }
    return full;
}
// Starting a process is desktop's: the console's Win32 has no job object, and `CHILD_PROCESSES` keeps `Command` out of a
// console build, so nothing there calls these two.
#if KAMA__WIN_DESKTOP
// `group` (KR-170): 0 the parent's group; 1 a NEW group — the child's own console process group
// (CREATE_NEW_PROCESS_GROUP: the parent's Ctrl+C no longer reaches it) and a Job Object holding it and everything
// it starts, killed when the job's last handle closes (the `Process` owns it). The child is created SUSPENDED and
// joins the job before its first instruction, so a grandchild cannot be started outside it. Joining a group and a
// new session are POSIX's alone (their `ProcessGroup` variants exist only there).
static inline int32_t kama_proc_spawn(void* argv, void* envp, const char* cwd,
                                      int32_t inFd, int32_t outFd, int32_t errFd, int32_t group, int32_t pgid,
                                      ptrdiff_t* outHandle, int32_t* outPid, ptrdiff_t* outJob) {
    (void)pgid;
    *outJob = 0;
    // Quote in UTF-8 first (the metacharacters are all ASCII, so the bytes >= 0x80 pass through untouched),
    // then convert the finished command line, the env block (by explicit length: it holds NULs) and the cwd.
    // The cwd gets the PLAIN conversion, not kama__wpath: CreateProcessW rejects a >MAX_PATH directory with
    // or without the `\\?\` prefix (probed: docs/platforms/windows.md), so prefixing would only change the
    // error. CreateProcessW writes into the command line, hence the heap copy.
    char* cmdline = kama__win_cmdline((char**)argv);
    if (!cmdline) { kama__os_fail(0, ENOMEM); return -1; }
    size_t envlen = 0;
    char* envblock = envp ? kama__win_envblock((char**)envp, &envlen) : NULL;
    wchar_t* wcmd = kama__wide(cmdline, -1);
    wchar_t* wenv = envblock ? kama__wide(envblock, (int)envlen) : NULL;
    wchar_t* wcwd = (cwd && cwd[0]) ? kama__wide(cwd, -1) : NULL;
    int convOk = wcmd && (!envblock || wenv) && (!(cwd && cwd[0]) || wcwd);
    kama__wfree(cmdline); kama__wfree(envblock);
    if (!convOk) { kama__wfree(wcmd); kama__wfree(wenv); kama__wfree(wcwd); return -1; }   // errno: EINVAL (bad UTF-8) or ENOMEM
    wchar_t* wapp = kama__win_program(((char**)argv)[0]);   // NULL: a bare name, found by CreateProcessW's search

    // What the child inherits is NAMED, not "every inheritable handle" (KR-174): `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`
    // limits inheritance to exactly its three streams, so neither a handle some C library made inheritable nor the
    // ends another isolate's spawn marked inheritable for ITS child can cross. A handle in the list must itself be
    // inheritable, so the redirected ends are marked for the call and unmarked after it, as before.
    STARTUPINFOEXW si; ZeroMemory(&si, sizeof si); si.StartupInfo.cb = sizeof si;
    int useStd = (inFd >= 0 || outFd >= 0 || errFd >= 0 || errFd == -2);
    HANDLE hIn = INVALID_HANDLE_VALUE, hOut = INVALID_HANDLE_VALUE, hErr = INVALID_HANDLE_VALUE;
    HANDLE list[3]; DWORD nList = 0;
    union { char b[256]; void* align; } attrBuf;            // one attribute: well under this on every Windows
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    if (useStd) {
        // A redirected stream -> the pipe/NUL fd's HANDLE; an inherited one (fd -1) -> the parent's std handle.
        hIn  = (inFd  >= 0) ? (HANDLE)_get_osfhandle((int)inFd)  : GetStdHandle(STD_INPUT_HANDLE);
        hOut = (outFd >= 0) ? (HANDLE)_get_osfhandle((int)outFd) : GetStdHandle(STD_OUTPUT_HANDLE);
        hErr = (errFd >= 0) ? (HANDLE)_get_osfhandle((int)errFd) : GetStdHandle(STD_ERROR_HANDLE);
        if (errFd == -2) hErr = hOut;                      // `2>&1` (KR-171): stderr goes wherever stdout went
        HANDLE three[3] = { hIn, hOut, hErr };
        for (int i = 0; i < 3; ++i) {
            HANDLE h = three[i];
            if (h == INVALID_HANDLE_VALUE || h == NULL) continue;   // no console: the child gets none either
            int seen = 0;
            for (DWORD j = 0; j < nList; ++j) if (list[j] == h) seen = 1;
            if (seen) continue;                                      // the list refuses a handle twice
            SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
            list[nList++] = h;
        }
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = hIn; si.StartupInfo.hStdOutput = hOut; si.StartupInfo.hStdError = hErr;
        if (nList > 0) {
            SIZE_T sz = 0;
            InitializeProcThreadAttributeList(NULL, 1, 0, &sz);
            if (sz <= sizeof attrBuf.b
                && InitializeProcThreadAttributeList((LPPROC_THREAD_ATTRIBUTE_LIST)attrBuf.b, 1, 0, &sz)) {
                attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)attrBuf.b;
                if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, nList * sizeof(HANDLE), NULL, NULL)) {
                    DeleteProcThreadAttributeList(attrs); attrs = NULL;
                }
            }
        }
    }
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof pi);
    BOOL ok = FALSE; DWORD e = 0;
    HANDLE job = NULL;
    if (group == 1) {
        job = CreateJobObjectW(NULL, NULL);                   // not inheritable: a NULL security attribute
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim; ZeroMemory(&lim, sizeof lim);
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof lim)) {
            e = GetLastError(); if (job) CloseHandle(job); job = NULL;
        }
    }
    if (nList > 0 && !attrs) e = ERROR_NOT_ENOUGH_MEMORY;    // never fall back to inheriting everything
    else if (group != 1 || job) {
        si.lpAttributeList = attrs;
        ok = CreateProcessW(wapp, wcmd, NULL, NULL, nList > 0 ? TRUE : FALSE,
                            CREATE_UNICODE_ENVIRONMENT | (attrs ? EXTENDED_STARTUPINFO_PRESENT : 0)
                            | (group == 1 ? CREATE_NEW_PROCESS_GROUP | CREATE_SUSPENDED : 0),
                            wenv, wcwd, &si.StartupInfo, &pi);
        if (!ok) e = GetLastError();
        if (ok && job) {                                      // into the job before its first instruction
            if (!AssignProcessToJobObject(job, pi.hProcess) || ResumeThread(pi.hThread) == (DWORD)-1) {
                e = GetLastError();
                TerminateProcess(pi.hProcess, 1);
                CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
                ok = FALSE;
            }
        }
    }
    if (!ok && job) { CloseHandle(job); job = NULL; }
    if (attrs) DeleteProcThreadAttributeList(attrs);
    if (useStd) {   // undo inheritability on the parent's copies of the redirected ends
        if (inFd  >= 0 && hIn  != INVALID_HANDLE_VALUE) SetHandleInformation(hIn,  HANDLE_FLAG_INHERIT, 0);
        if (outFd >= 0 && hOut != INVALID_HANDLE_VALUE) SetHandleInformation(hOut, HANDLE_FLAG_INHERIT, 0);
        if (errFd >= 0 && hErr != INVALID_HANDLE_VALUE) SetHandleInformation(hErr, HANDLE_FLAG_INHERIT, 0);
    }
    kama__wfree(wcmd); kama__wfree(wenv); kama__wfree(wcwd); kama__wfree(wapp);
    if (!ok) {
        kama__os_fail(e, (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT
                         : e == ERROR_NOT_ENOUGH_MEMORY ? ENOMEM : EACCES);
        return -1;
    }
    CloseHandle(pi.hThread);
    *outHandle = (ptrdiff_t)pi.hProcess;
    *outPid    = (int32_t)pi.dwProcessId;
    *outJob    = (ptrdiff_t)job;
    return 0;
}
// Ask a child to stop: Ctrl+Break, the one console event a parent can send to a child and not to itself, and only to a child
// in a group of its own on the same console. (Ctrl+C reaches every process on the console, whatever group is named.) It goes
// to the whole group; a program that does not hear it ends. ENOTSUP where it cannot be sent: no group of the child's own,
// or a parent with no console.
static inline int32_t kama__group_ask(int32_t pgid) {
    if (pgid <= 0) { kama__os_fail(0, ENOTSUP); return -1; }
    if (!GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, (DWORD)pgid)) {
        const DWORD e = GetLastError();
        kama__os_fail(e, e == ERROR_INVALID_HANDLE ? ENOTSUP : EINVAL);
        return -1;
    }
    return 0;
}
// Whether a process of the job still runs: 1, 0, or -1 with the error set. The job's own count is not the answer: a process
// leaves its job a moment AFTER a wait on it has returned (up to 2 ms measured, on a loaded box), so each one listed is asked.
// More than the list holds, or one that may not be opened, counts as running.
static inline int32_t kama__job_runs(HANDLE job) {
    union { JOBOBJECT_BASIC_PROCESS_ID_LIST list; char room[sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) + 63 * sizeof(ULONG_PTR)]; } in;
    if (!QueryInformationJobObject(job, JobObjectBasicProcessIdList, &in, sizeof in, NULL)) {
        const DWORD e = GetLastError();
        if (e == ERROR_MORE_DATA) return 1;
        kama__os_fail(e, EINVAL); return -1;
    }
    for (DWORD i = 0; i < in.list.NumberOfProcessIdsInList; ++i) {
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)in.list.ProcessIdList[i]);
        if (!h) { if (GetLastError() == ERROR_INVALID_PARAMETER) continue; return 1; }   // that id is nobody's any more
        const DWORD r = WaitForSingleObject(h, 0);
        CloseHandle(h);
        if (r != WAIT_OBJECT_0) return 1;
    }
    return 0;
}
// Signal a whole group (KR-170): `terminateGroup()`'s 15 asks, and any other ends every process in its Job Object, as
// `kama_kill` ends one. Ending an empty job is not an error; asking one is ESRCH, as on POSIX, and is never sent, since the
// group's id may be another process's by then. An ask that fails because the last of them ended meanwhile is ESRCH too.
static inline int32_t kama_group_signal(ptrdiff_t job, int32_t pgid, int32_t sig) {
    if (!job) { kama__os_fail(0, EINVAL); return -1; }
    if (sig == 15) {
        const int32_t runs = kama__job_runs((HANDLE)job);
        if (runs < 0) return -1;
        if (runs > 0 && kama__group_ask(pgid) == 0) return 0;
        if (runs == 0 || kama__job_runs((HANDLE)job) == 0) kama__os_fail(0, ESRCH);
        return -1;
    }
    if (!TerminateJobObject((HANDLE)job, 1)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    return 0;
}
#endif
static inline void kama_job_close(ptrdiff_t job) { if (job) CloseHandle((HANDLE)job); }
// A FILETIME duration (100 ns units) in nanoseconds.
static inline int64_t kama__filetime_ns(FILETIME t) {
    return (int64_t)(((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime) * 100ll;
}
// Wait on the process HANDLE. flags&1 (kama_WNOHANG) -> poll (timeout 0). Returns >0 (reaped; exit code in
// *outStatus, the child's CPU time in *outUser/*outSys when they are not NULL, and the HANDLE closed), 0 (WNOHANG:
// still running, HANDLE kept), -1 (error). The times are read before the close, the last moment the handle holds them.
static inline int32_t kama_proc_wait(ptrdiff_t handle, int32_t* outStatus, int32_t flags, int64_t* outUser, int64_t* outSys) {
    HANDLE h = (HANDLE)handle;
    DWORD r = WaitForSingleObject(h, (flags & 1) ? 0 : INFINITE);
    if (r == WAIT_TIMEOUT) return 0;                       // still running
    if (r != WAIT_OBJECT_0) { kama__os_fail(r == WAIT_FAILED ? GetLastError() : 0, EINVAL); return -1; }
    DWORD code = 0;
    if (!GetExitCodeProcess(h, &code)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    FILETIME made, ended, kernel, user;
    if ((outUser || outSys) && !GetProcessTimes(h, &made, &ended, &kernel, &user)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    CloseHandle(h);                                        // reaped: release the handle (Windows auto-cleans)
    *outStatus = (int32_t)code;
    if (outUser) *outUser = kama__filetime_ns(user);
    if (outSys) *outSys = kama__filetime_ns(kernel);
    return 1;
}
// This process's CPU time so far, user and system, in nanoseconds; it moves in timer ticks (15.625 ms by default).
// 0, or -1 on error, which the pseudo-handle's full access leaves no way to reach.
static inline int32_t kama_cpu_time(int64_t* outUser, int64_t* outSys) {
    FILETIME made, ended, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    *outUser = kama__filetime_ns(user);
    *outSys = kama__filetime_ns(kernel);
    return 0;
}
// No wait-status bit-packing on Windows: the status int IS the 32-bit exit code (a child is never "signalled"), which
// std::process's Windows `ExitStatus` reads with a `bitcast<uint32>` — so there are no WIF* accessors to stub.
// No POSIX signals: 15, `terminate()`'s, asks the child to stop, and any other ends it, with exit code 1. A child that has
// ended already is asked nothing, and is no error, as a signal to one not yet waited for is none on POSIX.
static inline int32_t kama_kill(ptrdiff_t handle, int32_t pgid, int32_t sig) {
#if KAMA__WIN_DESKTOP
    if (sig == 15) {
        if (pgid > 0 && WaitForSingleObject((HANDLE)handle, 0) == WAIT_OBJECT_0) return 0;
        if (kama__group_ask(pgid) == 0) return 0;
        return pgid > 0 && WaitForSingleObject((HANDLE)handle, 0) == WAIT_OBJECT_0 ? 0 : -1;   // it ended while it was asked
    }
#endif
    (void)pgid; (void)sig;
    if (!TerminateProcess((HANDLE)handle, 1)) { kama__os_fail(GetLastError(), EINVAL); return -1; }
    return 0;
}
// Non-blocking release on drop: reap-if-exited (harmless) then CloseHandle (detach — the child keeps running,
// the OS cleans up when it exits and no handle remains). Never blocks.
static inline void kama_proc_detach(ptrdiff_t handle) {
    HANDLE h = (HANDLE)handle;
    WaitForSingleObject(h, 0);
    CloseHandle(h);
}
static inline int32_t kama_WNOHANG(void) { return 1; }     // a private sentinel; kama_proc_wait tests flags&1
static inline int32_t kama_SIGKILL(void) { return 9; }     // any number but 15 ends the child (kama_kill)
static inline int32_t kama_SIGTERM(void) { return 15; }
static inline void    kama_sleep_ms(int32_t ms) { Sleep((DWORD)ms); }
static inline int32_t kama_open_null_read(void)  { return (int32_t)_wopen(L"NUL", _O_RDONLY | _O_BINARY | _O_NOINHERIT); }
static inline int32_t kama_open_null_write(void) { return (int32_t)_wopen(L"NUL", _O_WRONLY | _O_BINARY | _O_NOINHERIT); }

#else

#include <errno.h>
#include <string.h>       // memset, strlen
#include <stdlib.h>       // malloc, realloc, free (poller cursor)
#include <fcntl.h>        // open, O_*
#include <sys/stat.h>     // fstat, stat, S_ISDIR
#include <sys/file.h>     // flock (File.lock, KR-221)
#include <dirent.h>       // opendir, readdir, closedir
#include <sys/socket.h>   // socket, bind, listen, accept, connect, setsockopt, send, recv
#include <netinet/in.h>   // sockaddr_in, htons, htonl, INADDR_ANY
#include <netinet/tcp.h>  // TCP_NODELAY
#include <arpa/inet.h>    // htons, ntohs
#include <net/if.h>       // if_nametoindex (kama_interface_index)
#include <sys/un.h>       // sockaddr_un (Unix-domain sockets)
#include <pwd.h>          // getpwuid_r (UserId.name)
#include <grp.h>          // getgrgid_r (GroupId.name)
#if defined(__APPLE__)
#include <sys/ucred.h>    // struct xucred, LOCAL_PEERCRED (a Unix socket's peer)
#endif
// getaddrinfo, freeaddrinfo, EAI_* (kama_resolve_host). ⚠️ All three are past the ISO C line glibc draws
// under `-std=c11`, which is why kama_runtime.h asks for `_DEFAULT_SOURCE` at the top of every generated
// TU — see the block there before moving this include or "simplifying" that one.
#include <netdb.h>
#include <poll.h>         // poll, struct pollfd, POLLIN/POLLOUT (the Poller's fallback; kama_capture2; kama_sleep_ms)
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <sys/epoll.h>    // epoll_create1, epoll_ctl, epoll_wait (std::net::Poller, KR-230)
#include <sys/eventfd.h>  // eventfd: a Poller's waker (std::concurrent::Waker, KR-201)
#include <sys/inotify.h>  // inotify_init1, inotify_add_watch (std::fs::Watcher, KR-330)
#include <sys/vfs.h>      // statfs: a file system that reports no change (std::fs::Watcher, KR-330)
#elif defined(__APPLE__) || defined(__FreeBSD__)
#include <sys/event.h>    // kqueue, kevent, EV_SET (std::net::Poller, KR-230)
// A kqueue call that waits, looks or changes what is watched. On Apple's systems a look at an empty queue, `kevent` with a zero
// timeout, takes 12 µs on an M6, where any other call takes a third of one. `kevent64` takes Apple's own flag for "do not
// wait", and a look is then 0.14 µs (macOS 27.3, 2027-01-01). A queue belongs to the kind of call that used it first, and refuses
// the other with EINVAL, so every call on a queue of the Poller's or the scheduler's is this one.
#if defined(__APPLE__)
typedef struct kevent64_s kama__kev;
#define KAMA__KEV_SET(k, id, filter, flags, notes, data, ud) \
    EV_SET64(k, (uint64_t)(id), filter, flags, notes, data, (uint64_t)(uintptr_t)(ud), 0, 0)
static inline int kama__kevent(int kq, const kama__kev* ch, int nch, kama__kev* out, int nout, const struct timespec* ts) {
    const int look = ts && ts->tv_sec == 0 && ts->tv_nsec == 0;
    return kevent64(kq, ch, nch, out, nout, look ? KEVENT_FLAG_IMMEDIATE : 0u, look ? NULL : ts);
}
#else
typedef struct kevent kama__kev;
#define KAMA__KEV_SET(k, id, filter, flags, notes, data, ud) EV_SET(k, (uintptr_t)(id), filter, flags, notes, data, (void*)(uintptr_t)(ud))
static inline int kama__kevent(int kq, const kama__kev* ch, int nch, kama__kev* out, int nout, const struct timespec* ts) {
    return kevent(kq, ch, nch, out, nout, ts);
}
#endif
#endif
#include <sys/wait.h>     // waitpid, WIFEXITED/WEXITSTATUS/WIFSIGNALED/WTERMSIG, WNOHANG  (std::process)
#include <signal.h>       // kill, SIGKILL, SIGTERM  (std::process)
#include <sys/resource.h> // getrlimit/setrlimit RLIMIT_NOFILE (std::process openFileLimit, KR-210)
#if defined(__APPLE__)
#include <sys/sysctl.h>   // sysctl KERN_PROC_PID / KERN_BOOTTIME, kern.bootsessionuuid (std::process, KR-219)
#elif defined(__linux__)
#include <sys/auxv.h>     // getauxval(AT_CLKTCK): /proc's clock ticks per second (std::process, KR-219)
#endif

// NOT <unistd.h>: declaring the handful we need directly keeps libc decls out of user code, matching
// kama_runtime.h's block-scoped-extern style. On macOS, <unistd.h> gives `read`, `write` and `close` a
// `__DARWIN_ALIAS_C` asm label, and clang refuses a labelled declaration that follows an unlabelled one
// ("cannot apply asm label to function after its first use") — so these three carry the same label, as
// `pread`/`pwrite` below and kama_raw_write do, and a <unistd.h> may come before or after this header.
// Through 0.9.676 they did not: a unit that included this header and then kama_isolate.h (which pulls
// <unistd.h> for `sysconf`), or a C header a program names for FFI, stopped in clang — a release build
// that made a `std::process::Command` beside `std::concurrent` was the shape that found it.
// tools/check-header-order.sh compiles every pair of these headers, both ways, to hold it.
#if defined(__APPLE__)
extern long read(int, void*, size_t)        __asm("_read");
extern long write(int, const void*, size_t) __asm("_write");
extern int  close(int)                      __asm("_close");
#else
extern long read(int, void*, size_t);
extern long write(int, const void*, size_t);
extern int  close(int);
#endif
extern int  unlink(const char*);
// std::process (fork/exec/pipe): hand-declared for the same reason as read/write above. These have no
// asm-label alias on macOS, so redeclaring is safe even if a socket header transitively pulls <unistd.h>.
extern int   rename(const char*, const char*);   // <stdio.h>'s, and the only thing this file wants from it
extern int   rmdir(const char*);                 // <unistd.h>'s, which this file deliberately does not pull
extern int   symlink(const char*, const char*);
extern int   link(const char*, const char*);
extern int   pipe(int[2]);
extern int   dup2(int, int);
extern int   chdir(const char*);
extern int   execvp(const char*, char* const[]);
extern int   fork(void);
extern void  _exit(int);
extern int   kill(int, int);
extern int   fcntl(int, int, ...);
#if defined(__linux__)
extern int   pipe2(int[2], int);                 // glibc declares both only under _GNU_SOURCE (KR-174)
extern int   accept4(int, struct sockaddr*, socklen_t*, int);
#endif
extern int   ftruncate(int, off_t);              // <unistd.h>'s (KR-92: `File.openWith` empties a file only after its mode is set)
extern uid_t getuid(void);                       // <unistd.h>'s (std::process::currentUser)
extern gid_t getgid(void);
extern pid_t getpid(void);                       // (std::process::currentProcessId)
extern char** environ;

// ---- errno / last-error ----------------------------------------------------
// A stable accessor + constant accessors, so kama never hardcodes per-OS errno numbers. (The Windows
// branch will map WSAGetLastError() codes onto these same POSIX values.)
static inline int32_t kama_last_error(void)   { return (int32_t)errno; }
// The Windows branch's pair, over errno: here the OS's own code IS errno, so a seam refusal sets it and that
// is all (`native` exists for the Windows half, and is ignored).
static inline void kama__os_fail(unsigned long native, int posix) { (void)native; errno = posix; }
static inline int32_t kama_last_os_error(void) { return (int32_t)errno; }
// The OS's text for an errno value, into[0..cap): its length, or 0 when there is none. strerror_r, not strerror —
// an isolate is a thread. glibc's GNU strerror_r (under _GNU_SOURCE) RETURNS its text, maybe not in `into`;
// every other libc's (macOS, musl, glibc's XSI one) fills `into` and returns 0.
static inline ptrdiff_t kama_os_error_text(int32_t code, uint8_t* into, size_t cap) {
    if (!into || cap < 2 || code == 0) return 0;
    char* buf = (char*)into;
#if defined(__EMSCRIPTEN__)
    // The wasm build compiles strict C11, under which musl's <string.h> does not declare strerror_r — and musl's
    // strerror answers from a constant table with no shared buffer, so it is the thread-safe call there anyway.
    const char* t = strerror(code);
    if (!t) return 0;
    size_t n = strlen(t);
    if (n >= cap) n = cap - 1;
    memcpy(buf, t, n);
    return (ptrdiff_t)n;
#elif defined(__GLIBC__) && defined(_GNU_SOURCE)
    const char* t = strerror_r(code, buf, cap);
    if (!t) return 0;
    size_t n = strlen(t);
    if (n >= cap) n = cap - 1;
    if (t != buf) memcpy(buf, t, n);
    return (ptrdiff_t)n;
#else
    if (strerror_r(code, buf, cap) != 0) return 0;
    return (ptrdiff_t)strlen(buf);
#endif
}
static inline int32_t kama_ENOENT(void)       { return (int32_t)ENOENT; }
static inline int32_t kama_EISDIR(void)       { return (int32_t)EISDIR; }
static inline int32_t kama_EACCES(void)       { return (int32_t)EACCES; }
static inline int32_t kama_EPERM(void)        { return (int32_t)EPERM; }
static inline int32_t kama_EAGAIN(void)       { return (int32_t)EAGAIN; }
static inline int32_t kama_EINTR(void)        { return (int32_t)EINTR; }
static inline int32_t kama_ECONNREFUSED(void) { return (int32_t)ECONNREFUSED; }
static inline int32_t kama_ECONNRESET(void)   { return (int32_t)ECONNRESET; }
static inline int32_t kama_EADDRINUSE(void)   { return (int32_t)EADDRINUSE; }
static inline int32_t kama_EINPROGRESS(void)  { return (int32_t)EINPROGRESS; }
static inline int32_t kama_ETIMEDOUT(void)    { return (int32_t)ETIMEDOUT; }
static inline int32_t kama_EHOSTUNREACH(void) { return (int32_t)EHOSTUNREACH; }
static inline int32_t kama_ENETUNREACH(void)  { return (int32_t)ENETUNREACH; }
static inline int32_t kama_EMSGSIZE(void)     { return (int32_t)EMSGSIZE; }
static inline int32_t kama_EPIPE(void)        { return (int32_t)EPIPE; }
static inline int32_t kama_EINVAL(void)       { return (int32_t)EINVAL; }
static inline int32_t kama_ESPIPE(void)       { return (int32_t)ESPIPE; }   // a seek on a pipe (KR-168)
static inline int32_t kama_EEXIST(void)       { return (int32_t)EEXIST; }   // something is already there (KR-177)
static inline int32_t kama_ESRCH(void)        { return (int32_t)ESRCH; }    // no such process — a group long gone (KR-170)
static inline int32_t kama_EMFILE(void)       { return (int32_t)EMFILE; }   // this process is out of descriptors (KR-210)
static inline int32_t kama_ENFILE(void)       { return (int32_t)ENFILE; }   // the whole system is (KR-210)
static inline int32_t kama_ENOTCONN(void)     { return (int32_t)ENOTCONN; } // a send on a connection that is gone
static inline int32_t kama_ENOSYS(void)       { return (int32_t)ENOSYS; }   // no such call here: IoErrorKind::Unsupported
static inline int32_t kama_ENOTSUP(void)      { return (int32_t)ENOTSUP; }  // ...or not on this file or socket
static inline int32_t kama_EOPNOTSUPP(void)   { return (int32_t)EOPNOTSUPP; } // (Apple numbers the two apart)
static inline int32_t kama_ENOTDIR(void)      { return (int32_t)ENOTDIR; }
static inline int32_t kama_ENOTEMPTY(void)    { return (int32_t)ENOTEMPTY; }
static inline int32_t kama_ELOOP(void)        { return (int32_t)ELOOP; }
static inline int32_t kama_ENAMETOOLONG(void) { return (int32_t)ENAMETOOLONG; }
static inline int32_t kama_EROFS(void)        { return (int32_t)EROFS; }
static inline int32_t kama_ENOSPC(void)       { return (int32_t)ENOSPC; }
static inline int32_t kama_EDQUOT(void)       { return (int32_t)EDQUOT; }
static inline int32_t kama_EFBIG(void)        { return (int32_t)EFBIG; }
static inline int32_t kama_EMLINK(void)       { return (int32_t)EMLINK; }
static inline int32_t kama_EXDEV(void)        { return (int32_t)EXDEV; }
static inline int32_t kama_EBUSY(void)        { return (int32_t)EBUSY; }
static inline int32_t kama_ETXTBSY(void)      { return (int32_t)ETXTBSY; }
static inline int32_t kama_E2BIG(void)        { return (int32_t)E2BIG; }
static inline int32_t kama_ENETDOWN(void)     { return (int32_t)ENETDOWN; }
static inline int32_t kama_EDEADLK(void)      { return (int32_t)EDEADLK; }
static inline int32_t kama_ESTALE(void)       { return (int32_t)ESTALE; }

// ---- close-on-exec (KR-174) -------------------------------------------------
// Every descriptor kama makes is close-on-exec, so a child std::process starts holds the three streams it was
// given and nothing else of its parent's — not a listening socket (the port stays held after the parent exits),
// not a file the parent meant to keep, not the write end of a pipe whose reader then never sees EOF. Rust, Go and
// Python (PEP 446) make every descriptor so by default. It is atomic where the OS lets it be: `O_CLOEXEC` on every
// `open` (POSIX 2008), and on Linux `SOCK_CLOEXEC`, `accept4`, `pipe2` and `MSG_CMSG_CLOEXEC`. Elsewhere (macOS has
// none of the four) a descriptor is made and THEN marked, and a fork in another isolate landing between the two
// would hand the child an unmarked one. So making-and-marking holds this gate shared and `fork` holds it
// exclusive — Go's `syscall.ForkLock`, as a spin gate: a holder keeps it for one syscall pair, or for one fork().
// A pending fork turns new makers away, so a busy accept loop cannot starve it.
#if defined(__linux__) || defined(__EMSCRIPTEN__)
#define KAMA__CLOEXEC_ATOMIC 1
#else
#define KAMA__CLOEXEC_ATOMIC 0
#endif
#if defined(__EMSCRIPTEN__)
#define KAMA__O_CLOEXEC 0         // no process model, so nothing to inherit — and the flag stays out of its FS layer
#else
#define KAMA__O_CLOEXEC O_CLOEXEC
#endif
extern int kama__fork_gate;      // makers inside (low bits) | a fork pending or running (KAMA__FORK_GATE_W)
#define KAMA__FORK_GATE_W 0x40000000
static inline void kama__cloexec_enter(void) {
#if !KAMA__CLOEXEC_ATOMIC
    for (;;) {
        int v = __atomic_load_n(&kama__fork_gate, __ATOMIC_RELAXED);
        if (!(v & KAMA__FORK_GATE_W)
            && __atomic_compare_exchange_n(&kama__fork_gate, &v, v + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
    }
#endif
}
static inline void kama__cloexec_leave(void) {
#if !KAMA__CLOEXEC_ATOMIC
    __atomic_fetch_sub(&kama__fork_gate, 1, __ATOMIC_RELEASE);
#endif
}
// Mark a descriptor made a moment ago; on failure it is closed and -1 returned, with errno from fcntl.
static inline int kama__cloexec_mark(int fd) {
    if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) { int e = errno; close(fd); errno = e; return -1; }
    return fd;
}
static inline void kama__fork_gate_close(void) {
#if !KAMA__CLOEXEC_ATOMIC
    for (;;) {
        int v = __atomic_load_n(&kama__fork_gate, __ATOMIC_RELAXED);
        if (!(v & KAMA__FORK_GATE_W)
            && __atomic_compare_exchange_n(&kama__fork_gate, &v, v | KAMA__FORK_GATE_W, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    while ((__atomic_load_n(&kama__fork_gate, __ATOMIC_ACQUIRE) & ~KAMA__FORK_GATE_W) != 0) { }
#endif
}
static inline void kama__fork_gate_open(void) {
#if !KAMA__CLOEXEC_ATOMIC
    __atomic_fetch_and(&kama__fork_gate, ~KAMA__FORK_GATE_W, __ATOMIC_RELEASE);
#endif
}

// ---- files -----------------------------------------------------------------
// A plain create asks for 0666 and the process umask narrows it — the default of C `fopen` (POSIX says so), Go,
// Rust, Python, Node, Zig, Java and .NET, and what `mkdir` below already did for a directory (KR-92). It was a
// hardcoded 0644, which agrees under the usual umask 022 and 077 but under 002 (a group-shared directory)
// stripped the group-write bit the user's own umask granted — overriding the one setting that says what a new
// file should allow. Only an explicit `permissions:` (kama_open_create_mode) promises a mode.
static inline int32_t   kama_open_read(const char* path)   { return (int32_t)open(path, O_RDONLY | KAMA__O_CLOEXEC); }
static inline int32_t   kama_open_create(const char* path) { return (int32_t)open(path, O_WRONLY | O_CREAT | O_TRUNC | KAMA__O_CLOEXEC, 0666); }
static inline int32_t   kama_open_append(const char* path) { return (int32_t)open(path, O_WRONLY | O_CREAT | O_APPEND | KAMA__O_CLOEXEC, 0666); }
static inline int32_t   kama_open_rw(const char* path)     { return (int32_t)open(path, O_RDWR | O_CREAT | KAMA__O_CLOEXEC, 0666); }
// Create, and fail with EEXIST if anything is there already — a dangling link included (KR-177).
static inline int32_t   kama_open_new(const char* path)    { return (int32_t)open(path, O_WRONLY | O_CREAT | O_EXCL | KAMA__O_CLOEXEC, 0666); }
// ---- random access (KR-168) -----------------------------------------------------------------------------------
// <unistd.h>'s, declared here for the reason `read`/`write` are (above). macOS labels pread/pwrite with
// __DARWIN_ALIAS_C, and kama_isolate.h pulls <unistd.h> later in some TUs, so the SAME label is carried here —
// a consistent redeclaration rather than "cannot apply asm label after first use" (see kama_raw_write).
#if defined(__APPLE__)
extern ssize_t pread(int, void*, size_t, off_t) __asm("_pread");
extern ssize_t pwrite(int, const void*, size_t, off_t) __asm("_pwrite");
#else
extern ssize_t pread(int, void*, size_t, off_t);
extern ssize_t pwrite(int, const void*, size_t, off_t);
#endif
extern off_t lseek(int, off_t, int);
static inline int64_t kama_seek(int32_t fd, int64_t off, int32_t whence) {
    return (int64_t)lseek((int)fd, (off_t)off, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END);
}
static inline ptrdiff_t kama_pread(int32_t fd, uint8_t* buf, size_t n, uint64_t off)        { return (ptrdiff_t)pread((int)fd, buf, n, (off_t)off); }
static inline ptrdiff_t kama_pwrite(int32_t fd, const uint8_t* buf, size_t n, uint64_t off) { return (ptrdiff_t)pwrite((int)fd, buf, n, (off_t)off); }
static inline int32_t   kama_set_length(int32_t fd, uint64_t len) { return (int32_t)ftruncate((int)fd, (off_t)len); }
// A lock on the whole file (KR-221): `op` is 1 exclusive, 2 shared, 3 unlock, plus 4 for "do not wait". flock, not an
// fcntl record lock: flock belongs to the open file and is released by its last close, where any close of the same
// file by the process drops an fcntl lock. Advisory. A busy try is EWOULDBLOCK, which is EAGAIN on every POSIX
// system kama targets. The browser and Node's emscripten file system have no locks to take: ENOSYS, never a fake.
static inline int32_t kama_flock(int32_t fd, int32_t op) {
#if defined(__EMSCRIPTEN__)
    (void)fd; (void)op; errno = ENOSYS; return -1;
#else
    int how = (op & 3) == 1 ? LOCK_EX : (op & 3) == 2 ? LOCK_SH : LOCK_UN;
    if (op & 4) how |= LOCK_NB;
    for (;;) { if (flock((int)fd, how) == 0) return 0; if (errno != EINTR) return -1; }
#endif
}
static inline ptrdiff_t kama_read(int32_t fd, uint8_t* buf, size_t n)        { return (ptrdiff_t)read((int)fd, buf, n); }
static inline ptrdiff_t kama_write(int32_t fd, const uint8_t* buf, size_t n) {
    ptrdiff_t r = (ptrdiff_t)write((int)fd, buf, n);
#if !defined(__EMSCRIPTEN__)
    if (r < 0 && (fd == 1 || fd == 2)) { extern void kama__stdio_write_failed(void); kama__stdio_write_failed(); }   // EPIPE
#endif
    return r;
}
static inline int32_t   kama_close_fd(int32_t fd) { return (int32_t)close((int)fd); }
static inline int32_t   kama_unlink(const char* path) { return (int32_t)unlink(path); }

// `struct stat` stays opaque: one call folds every fact kama's `Metadata` carries into scalar out-params.
// 0 = ok, -1 = error (errno set). mtime is NANOSECONDS from the UNIX epoch, so it IS a
// `std::time::Timestamp` at the kama end with no conversion.
//
// The sub-second field is spelled three ways across the platforms this branch serves, and each one is
// picked by the spelling it actually has rather than by the OS name: macOS/BSD's `st_mtimespec` is visible
// whenever no strict `_POSIX_C_SOURCE` hides it (nothing in `include/` sets one); POSIX.1-2008 defines
// `st_mtime` as a MACRO over `st_mtim.tv_sec` — glibc under `_DEFAULT_SOURCE` (set above), musl, and
// emscripten's musl all do — so `defined(st_mtime)` is the portable test for `st_mtim`; and a libc with
// neither gets whole seconds, which is exactly what this seam reported everywhere until 0.9.220. It used
// to stop at whole seconds on purpose, "not worth the precision nothing in `std` compares on" — the
// consumer-driven audit reversed that: a build tool compares mtimes, and a rebuild inside one second is
// the common case on a fast box. (The Windows branch stays at whole seconds: `_stat64` has no field.)
#if defined(__APPLE__)
#  define KAMA_ST_MTIME_NSEC(st) ((int64_t)(st).st_mtimespec.tv_nsec)
#  define KAMA_ST_CTIME_NSEC(st) ((int64_t)(st).st_ctimespec.tv_nsec)
#elif defined(st_mtime)
#  define KAMA_ST_MTIME_NSEC(st) ((int64_t)(st).st_mtim.tv_nsec)
#  define KAMA_ST_CTIME_NSEC(st) ((int64_t)(st).st_ctim.tv_nsec)
#else
#  define KAMA_ST_MTIME_NSEC(st) ((int64_t)0)
#  define KAMA_ST_CTIME_NSEC(st) ((int64_t)0)
#endif
// The kind of file an `st_mode` describes, in std::fs::FileKind's order: 0 file, 1 directory, 2 symlink, 3 FIFO,
// 4 character device, 5 block device, 6 socket, 7 anything else.
static inline int32_t kama__file_kind(mode_t m) {
    if (S_ISREG(m)) return 0;
    if (S_ISDIR(m)) return 1;
    if (S_ISLNK(m)) return 2;
    if (S_ISFIFO(m)) return 3;
    if (S_ISCHR(m)) return 4;
    if (S_ISBLK(m)) return 5;
#if defined(S_ISSOCK)
    if (S_ISSOCK(m)) return 6;
#endif
    return 7;
}
// The change time (`st_ctim`: any change to the file or to what is recorded about it, which no user tool can set back)
// and the identity (device and inode) come from the same stat (KR-220): two calls could describe two files.
static inline void kama__stat_facts(const struct stat* st, uint64_t* outSize, int32_t* outKind, int64_t* outMtimeNs,
                                    uint32_t* outMode, uint32_t* outUid, uint32_t* outGid, int64_t* outCtimeNs,
                                    uint64_t* outDev, uint64_t* outIno) {
    *outSize = (uint64_t)st->st_size; *outKind = kama__file_kind(st->st_mode);
    *outMtimeNs = (int64_t)st->st_mtime * 1000000000ll + KAMA_ST_MTIME_NSEC(*st);
    *outMode = (uint32_t)st->st_mode & 0777u;
    *outUid = (uint32_t)st->st_uid; *outGid = (uint32_t)st->st_gid;   // the owner and group
    *outCtimeNs = (int64_t)st->st_ctime * 1000000000ll + KAMA_ST_CTIME_NSEC(*st);
    *outDev = (uint64_t)st->st_dev; *outIno = (uint64_t)st->st_ino;
}
// `outMode` is the nine PERMISSION bits the file records, not an access check for this process (root ignores
// them, and an ACL can deny a file whose mode looks writable) — `access(W_OK)` would answer a different question.
// `follow` 0 is `lstat`: a symbolic link's own facts, its kind Symlink; 1 is `stat`, what it points at.
static inline int32_t kama_path_meta(const char* path, int32_t follow, uint64_t* outSize, int32_t* outKind,
                                     int64_t* outMtimeNs, uint32_t* outMode, uint32_t* outUid, uint32_t* outGid,
                                     int64_t* outCtimeNs, uint64_t* outDev, uint64_t* outIno) {
    struct stat st; if ((follow ? stat(path, &st) : lstat(path, &st)) != 0) return -1;
    kama__stat_facts(&st, outSize, outKind, outMtimeNs, outMode, outUid, outGid, outCtimeNs, outDev, outIno);
    return 0;
}
// The same facts for an OPEN file (`fstat`) — so a check and the read that follows it are about one file, with no
// time between them in which the path can be pointed elsewhere.
static inline int32_t kama_fd_meta(int32_t fd, uint64_t* outSize, int32_t* outKind, int64_t* outMtimeNs,
                                   uint32_t* outMode, uint32_t* outUid, uint32_t* outGid, int64_t* outCtimeNs,
                                   uint64_t* outDev, uint64_t* outIno) {
    struct stat st; if (fstat(fd, &st) != 0) return -1;
    kama__stat_facts(&st, outSize, outKind, outMtimeNs, outMode, outUid, outGid, outCtimeNs, outDev, outIno);
    return 0;
}
// Directory creation, rename and existence. 0777 is the POSIX default — the process umask narrows it,
// which is the one place a mode belongs. `rename` already replaces an existing destination here; the
// Windows branch has to ask for that explicitly to match.
static inline int32_t kama_mkdir(const char* path) { return (int32_t)mkdir(path, 0777); }
static inline int32_t kama_rmdir(const char* path) { return (int32_t)rmdir(path); }

// ---- permissions (KR-92) ------------------------------------------------------------------------------------
// A plain create asks for 0666 (above) and the process umask narrows it — the default of C `fopen`, Go, Rust,
// Python, Node, Zig, Java and .NET. `permissions:` is different, and EXACT (the maintainer's ruling): what the
// code says is what the file holds, on every platform, whether the call created the file or found it. The
// umask is the user's standing policy for DEFAULTS; an explicit request is the program's, and `install -m`,
// `mkdir -m` and `cp -p` already set exact modes. Exactness also closes the gap Go documents and leaves open:
// `O_TRUNC` keeps an existing file's mode, so a secret written through it lands in whatever the file was.
//
// The order is the point:
//   1. `O_CREAT|O_EXCL` — this call made the file, so a failure below may remove it again;
//   2. otherwise open WITHOUT `O_TRUNC` — an existing file is not emptied until its mode is right;
//   3. `fchmod` to exactly `mode` when it differs, then `fstat` again — a filesystem that cannot hold a mode
//      (FAT, some network mounts) either refuses or silently keeps its own, and the second answer is what
//      turns that into EPERM instead of a file left open;
//   4. only then `ftruncate` — a failed call never truncates a file it could not make private.
// A dangling link fails `O_EXCL` (EEXIST) and then the plain open (ENOENT): the last attempt is an ordinary
// `O_CREAT` open, which makes the link's target, and is treated as found rather than made.
static inline int32_t kama__mode_exact(int fd, uint32_t mode)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    if (((uint32_t)st.st_mode & 0777u) == mode) return 0;
    if (fchmod(fd, (mode_t)mode) != 0) return -1;
    if (fstat(fd, &st) != 0) return -1;
    if (((uint32_t)st.st_mode & 0777u) != mode) { errno = EPERM; return -1; }
    return 0;
}
// `how`: 0 write (an existing file is emptied), 1 append, 2 read and write (KR-168 — never emptied), 3 a NEW file
// (KR-177 — anything already there is EEXIST, never opened).
static inline int32_t kama_open_create_mode(const char* path, uint32_t mode, int32_t how)
{
    const int flags = (how == 2 ? O_RDWR : O_WRONLY) | (how == 1 ? O_APPEND : 0) | KAMA__O_CLOEXEC;
    int made = 1;
    int fd = open(path, flags | O_CREAT | O_EXCL, (mode_t)mode);
    if (fd < 0 && errno == EEXIST && how != 3) {
        made = 0;
        fd = open(path, flags);
        if (fd < 0 && errno == ENOENT) fd = open(path, flags | O_CREAT, (mode_t)mode);
    }
    if (fd < 0) return -1;
    if (kama__mode_exact(fd, mode) != 0 || (how == 0 && !made && ftruncate(fd, 0) != 0)) {
        int e = errno;
        close(fd);
        if (made) unlink(path);
        errno = e;
        return -1;
    }
    return (int32_t)fd;
}
// A directory the same way: `mkdir` narrows by the umask like any create, so the mode is set exactly on a
// descriptor opened with `O_NOFOLLOW` — never by path, which a racing rename could point at something else.
// Opening a directory needs read on it, so the owner holds read until the descriptor sets the real bits: a
// bit only the owner gains, for a moment, on a directory the owner could chmod anyway. Without it a mode
// that gives the owner no read (0o300) could never be set by anyone but root.
static inline int32_t kama_mkdir_mode(const char* path, uint32_t mode)
{
    if (mkdir(path, (mode_t)(mode | 0400u)) != 0) return -1;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | KAMA__O_CLOEXEC);
    if (fd < 0 || kama__mode_exact(fd, mode) != 0) {
        int e = errno;
        if (fd >= 0) close(fd);
        rmdir(path);
        errno = e;
        return -1;
    }
    close(fd);
    return 0;
}
// ---- the current directory and a canonical path (KR-167) ----------------------------------------------------
// Both answer with the grow-and-retry protocol kama_id_name uses: the full length, and min(len, cap) bytes copied.
extern char* getcwd(char*, size_t);   // <unistd.h>'s, which this file deliberately does not pull
// <stdlib.h>'s, but declared there only past ISO C (glibc's _DEFAULT_SOURCE; emscripten's strict C11 hides it).
extern char* realpath(const char*, char*);
static inline ptrdiff_t kama_getcwd(uint8_t* out, size_t cap) {
    for (size_t sz = 1024; ; sz *= 4) {   // through the allocation funnel, like every heap block
        char* buf = (char*)kama_alloc(sz, 1);
        if (!buf) { errno = ENOMEM; return -1; }
        if (getcwd(buf, sz)) {
            const size_t n = strlen(buf);
            memcpy(out, buf, n < cap ? n : cap);
            kama_free(buf, sz, 1);
            return (ptrdiff_t)n;
        }
        const int e = errno;
        kama_free(buf, sz, 1);
        if (e != ERANGE || sz >= ((size_t)1 << 22)) { errno = e; return -1; }
    }
}
static inline int32_t kama_chdir(const char* path) { return (int32_t)chdir(path); }
// The temporary directory when $TMPDIR is unset (std::process, KR-266): on macOS the per-user one confstr names, as
// Rust reads it (launchd sets $TMPDIR to it, so this is a daemon's or a cleared environment's case); on Android
// /data/local/tmp, which `adb shell` can write and an app's runtime never reaches (it sets $TMPDIR), as Go answers;
// else /tmp. The confstr answer ends in `/`, which std drops.
#if defined(__APPLE__)
extern size_t confstr(int, char*, size_t) __asm("_confstr");   // <unistd.h>'s, labelled as it labels it
#endif
static inline ptrdiff_t kama_temp_dir(uint8_t* out, size_t cap) {
#if defined(__APPLE__)
    char buf[1024];
    const size_t n = confstr(65537 /* _CS_DARWIN_USER_TEMP_DIR */, buf, sizeof buf);
    if (n > 1 && n <= sizeof buf) {
        memcpy(out, buf, n - 1 < cap ? n - 1 : cap);
        return (ptrdiff_t)(n - 1);
    }
#endif
#if defined(__ANDROID__)
    static const char dir[] = "/data/local/tmp";
#else
    static const char dir[] = "/tmp";
#endif
    memcpy(out, dir, sizeof dir - 1 < cap ? sizeof dir - 1 : cap);
    return (ptrdiff_t)(sizeof dir - 1);
}
// realpath writes into a PATH_MAX buffer the caller gives it, from the allocation funnel — never `realpath(p, NULL)`,
// whose block libc allocates and libc's `free` must release, outside the funnel every heap block goes through.
#if !defined(PATH_MAX)
#define PATH_MAX 4096
#endif
static inline ptrdiff_t kama_realpath(const char* path, uint8_t* out, size_t cap) {
    char* buf = (char*)kama_alloc((size_t)PATH_MAX + 1, 1);
    if (!buf) { errno = ENOMEM; return -1; }
    if (!realpath(path, buf)) { const int e = errno; kama_free(buf, (size_t)PATH_MAX + 1, 1); errno = e; return -1; }
    const size_t n = strlen(buf);
    memcpy(out, buf, n < cap ? n : cap);
    kama_free(buf, (size_t)PATH_MAX + 1, 1);
    return (ptrdiff_t)n;
}
// `chmod` follows a link, as `setPermissions` means: the permissions of what the path names.
static inline int32_t kama_set_permissions(const char* path, uint32_t mode)
{
    struct stat st;
    if (chmod(path, (mode_t)mode) != 0 || stat(path, &st) != 0) return -1;
    if (((uint32_t)st.st_mode & 0777u) != mode) { errno = EPERM; return -1; }
    return 0;
}

static inline int32_t kama_rename(const char* from, const char* to) { return (int32_t)rename(from, to); }
static inline int32_t kama_symlink(const char* original, const char* at) { return (int32_t)symlink(original, at); }
static inline int32_t kama_hard_link(const char* original, const char* at) { return (int32_t)link(original, at); }
static inline int32_t kama_exists(const char* path) {
    struct stat st; return stat(path, &st) == 0 ? 1 : 0;
}

// Directory iteration: `DIR*` stays opaque (void*); each entry's `d_name` (inline char[]) is copied into
// a kama string via the runtime's kama_string_from_raw. An empty string signals end-of-directory (kama
// filters "." / ".." itself). NULL dirp = open failed (errno set).
static inline void*       kama_diropen(const char* path)  { return (void*)opendir(path); }
static inline int32_t     kama_dirclose(void* dirp)       { return (int32_t)closedir((DIR*)dirp); }
static inline kama_string kama_dirnext(void* dirp) {
    struct dirent* e = readdir((DIR*)dirp);
    if (!e) { kama_string r; r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0; return r; }
    return kama_string_from_raw((const uint8_t*)e->d_name, 0, (int32_t)strlen(e->d_name));
}

// ---- a directory as a root (std::fs::Root, KR-311) ---------------------------------------------------------
// A path resolved beneath a directory descriptor, so that no name in it can lead outside: Linux's
// `RESOLVE_BENEATH` rule. A link is followed while the path stays beneath the root; `..` above it, a leading
// separator and a link that leaves — an absolute target included — are the escape.
//
// Linux asks the kernel: `openat2(RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS)` (5.6) decides the whole path in one
// call and is the fastest way in (2.98 µs against 3.28 for a plain open, 6.17 for the walk; measured, four
// levels deep). EXDEV is its escape. ENOSYS (an older kernel) is remembered; EPERM (a sandbox that filters the
// call) and EAGAIN four times over (a rename racing the kernel's own check) are not, and each sends this one
// open to the walk. Android always walks: its app seccomp filter kills the process on a call it does not list,
// and lists openat2 only from API 37. 32-bit Linux walks too (glibc's `openat` is what knows O_LARGEFILE there).
//
// The walk is Go's `os.Root`, and every other OS's way in: each component is opened with `O_NOFOLLOW`, so a
// link is never crossed by the kernel. One that will not open as a directory is read (`readlinkat`) and spliced
// into the path in its place; `..` is removed with the component before it — which was opened as a real
// directory, never a link — and the walk starts again from the root, so no descriptor ever names a directory
// by `..`. A link swapped in between two steps is therefore met by `O_NOFOLLOW` or read as a link: it changes
// what the path names beneath the root, never whether it stays there.
extern ssize_t readlinkat(int, const char*, char*, size_t);   // <unistd.h>'s, which this file deliberately does not pull
extern int unlinkat(int, const char*, int);
extern int symlinkat(const char*, int, const char*);
extern int linkat(int, const char*, int, const char*, int);
extern int renameat(int, const char*, int, const char*);      // <stdio.h>'s
#define KAMA__ROOT_ESCAPE (-2)          /* the path leaves the root: std::io::IoErrorKind::OutsideRoot */
#define KAMA__ROOT_NOT_FILE (-4)        /* a root's open met no regular file: std::io::IoErrorKind::NotAFile (KR-592) */
#define KAMA__ROOT_LINKS 40             /* links followed in one resolution, Linux's own limit */
// What a component on the way is opened as: a place to resolve from, which needs search permission alone where
// the OS has O_PATH. emscripten's VFS defines the flag and does not implement it; glibc hides it behind _GNU_SOURCE.
#if defined(__EMSCRIPTEN__)
#define KAMA__O_WALK O_RDONLY
#elif defined(O_PATH)
#define KAMA__O_WALK O_PATH
#elif defined(__linux__)
#define KAMA__O_WALK 010000000
#else
#define KAMA__O_WALK O_RDONLY
#endif
// The flags of std::fs::OpenMode, in its order (0 read, 1 write, 2 append, 3 read and write, 4 a new file):
// kama_open_*'s for the same mode.
static inline int kama__root_flags(int how) {
    switch (how) {
        case 0:  return O_RDONLY;
        case 1:  return O_WRONLY | O_CREAT | O_TRUNC;
        case 2:  return O_WRONLY | O_CREAT | O_APPEND;
        case 3:  return O_RDWR | O_CREAT;
        default: return O_WRONLY | O_CREAT | O_EXCL;
    }
}
// What a resolution ends in:
//   OPEN    what the path names, opened with `flags` (and `mode`, where they create). O_EXCL or O_NOFOLLOW in
//           them means a link at the end is not followed: it is EEXIST to the first and ENOTDIR to the second.
//   STAT    the facts of what the path names, in `*st`; LSTAT those of a link itself.
//   ENTRY   the directory an entry is in, and the entry's own name in `leaf`: what `mkdirat`, `unlinkat` and
//           `renameat` take, none of which follows a link at the end. A separator at the end is dropped (the
//           caller decides what it asked for). ENTRY_FOLLOW is the same once a link at the end has been followed.
#define KAMA__ROOT_OPEN 0
#define KAMA__ROOT_STAT 1
#define KAMA__ROOT_LSTAT 2
#define KAMA__ROOT_ENTRY 3
#define KAMA__ROOT_ENTRY_FOLLOW 4
#define KAMA__ROOT_LEAF 256             /* NAME_MAX and its NUL: the longest name a directory holds */
// A descriptor (OPEN; ENTRY, where it is `root` itself for an entry directly beneath) or 0 (STAT, LSTAT); -1 with
// errno set; KAMA__ROOT_ESCAPE. KAMA_NOINLINE: two PATH_MAX buffers, which no caller's frame should carry.
KAMA_NOINLINE static int32_t kama__root_walk(int root, const char* path, int what, int flags, uint32_t mode,
                                             struct stat* st, char* leaf) {
    char p[PATH_MAX + 1], t[PATH_MAX + 1];
    size_t n = strlen(path);
    if (n == 0) { errno = ENOENT; return -1; }
    if (n > PATH_MAX) { errno = ENAMETOOLONG; return -1; }
    if (path[0] == '/') return KAMA__ROOT_ESCAPE;
    memcpy(p, path, n + 1);
    if (what >= KAMA__ROOT_ENTRY) while (n > 1 && p[n - 1] == '/') p[--n] = '\0';
    int cur = root, links = 0, steps = 0, restarts = 0;
    size_t pos = 0;                                    // p[0, pos) is walked: `cur` is that directory
    int32_t r = -1;
    for (;;) {
        // Go's bound on a path built to restart the walk over and over (`a/../a/../…` through long links).
        if (++steps > 255 && restarts > 8) { errno = ENAMETOOLONG; break; }
        char* c = p + pos;
        size_t len = 0; while (c[len] != '\0' && c[len] != '/') len++;
        const int last = c[len] == '\0';
        const char* name = c;
        if (len == 0 || (len == 1 && c[0] == '.')) {
            if (!last) { memmove(c, c + len + 1, strlen(c + len + 1) + 1); continue; }
            name = ".";                                // nothing left to resolve: the directory itself
        } else if (len == 2 && c[0] == '.' && c[1] == '.') {
            if (pos == 0) { r = KAMA__ROOT_ESCAPE; break; }
            size_t prev = pos - 1;                     // p[pos - 1] is the separator after the component to drop
            while (prev > 0 && p[prev - 1] != '/') prev--;
            if (last) p[prev] = '\0'; else memmove(p + prev, c + len + 1, strlen(c + len + 1) + 1);
            if (cur != root) close(cur);
            cur = root; pos = 0; restarts++;
            continue;
        }
        const char sep = c[len];
        if (name == c) c[len] = '\0';
        if (!last) {
            const int fd = openat(cur, name, KAMA__O_WALK | O_DIRECTORY | O_NOFOLLOW | KAMA__O_CLOEXEC);
            if (fd >= 0) { c[len] = sep; if (cur != root) close(cur); cur = fd; pos += len + 1; continue; }
        } else if (what == KAMA__ROOT_STAT || what == KAMA__ROOT_LSTAT) {
            if (fstatat(cur, name, st, AT_SYMLINK_NOFOLLOW) != 0) break;
            if (what == KAMA__ROOT_LSTAT || !S_ISLNK(st->st_mode)) { r = 0; break; }
            errno = ELOOP;                             // a link to follow: read below
        } else if (what >= KAMA__ROOT_ENTRY) {
            struct stat ls; ls.st_mode = 0;
            if (what == KAMA__ROOT_ENTRY_FOLLOW && fstatat(cur, name, &ls, AT_SYMLINK_NOFOLLOW) != 0) break;
            if (what == KAMA__ROOT_ENTRY || !S_ISLNK(ls.st_mode)) {
                const size_t nl = strlen(name);
                if (nl >= KAMA__ROOT_LEAF) { errno = ENAMETOOLONG; break; }
                memcpy(leaf, name, nl + 1);
                return (int32_t)cur;                   // the caller's to close, unless it is the root
            }
            errno = ELOOP;
        } else {
            const int fd = openat(cur, name, flags | O_NOFOLLOW | KAMA__O_CLOEXEC, (mode_t)mode);
            if (fd >= 0) { r = (int32_t)fd; break; }
            if (flags & O_EXCL) break;                 // a new file: anything there is EEXIST, a link included (KR-177)
        }
        // It did not open. A link is spliced into the path where it stood; anything else is the error it was.
        // (Asking is the one test every OS agrees on: a link refused by O_NOFOLLOW is ELOOP, EMLINK or ENOTDIR.)
        const int e = errno;
        const ssize_t tn = readlinkat(cur, name, t, PATH_MAX);
        if (name == c) c[len] = sep;
        if (tn < 0) { errno = e; break; }
        if (last && what == KAMA__ROOT_OPEN && (flags & O_NOFOLLOW)) { errno = ENOTDIR; break; }   // the link itself was asked for
        if (tn == 0) { errno = ENOENT; break; }
        if (t[0] == '/') { r = KAMA__ROOT_ESCAPE; break; }
        if (++links > KAMA__ROOT_LINKS) { errno = ELOOP; break; }
        const size_t rest = strlen(c + len);           // the separator and what follows, or nothing
        if (pos + (size_t)tn + rest > PATH_MAX) { errno = ENAMETOOLONG; break; }
        memmove(c + tn, c + len, rest + 1);
        memcpy(c, t, (size_t)tn);
    }
    if (cur != root) { const int e = errno; close(cur); errno = e; }
    return r;
}
#if defined(__linux__) && !defined(__ANDROID__) && defined(__LP64__)
extern long syscall(long, ...);                        // <unistd.h>'s
struct kama__open_how { uint64_t kama_flags; uint64_t kama_mode; uint64_t kama_resolve; };
// The walk's answers, or -3: this open is the walk's.
static inline int32_t kama__root_openat2(int root, const char* path, int what, int flags, uint32_t mode, struct stat* st) {
    static int missing;                                // 1 once the kernel has said ENOSYS
    if (what >= KAMA__ROOT_ENTRY || __atomic_load_n(&missing, __ATOMIC_RELAXED)) return -3;
    struct kama__open_how how;
    how.kama_flags = what != KAMA__ROOT_OPEN ? (uint64_t)(KAMA__O_WALK | O_CLOEXEC | (what == KAMA__ROOT_LSTAT ? O_NOFOLLOW : 0))
                                             : (uint64_t)(flags | O_CLOEXEC);
    how.kama_mode = (how.kama_flags & O_CREAT) ? (uint64_t)mode : 0u;
    how.kama_resolve = 0x08u /* RESOLVE_BENEATH */ | 0x02u /* RESOLVE_NO_MAGICLINKS */;
    for (int tries = 0; tries < 4; tries++) {
        const long fd = syscall(437 /* SYS_openat2, one number on every architecture */, root, path, &how, sizeof how);
        if (fd >= 0) {
            if (what == KAMA__ROOT_OPEN) return (int32_t)fd;
            const int rc = fstat((int)fd, st);
            const int e = errno; close((int)fd); errno = e;
            return (int32_t)rc;
        }
        if (errno == EXDEV) return KAMA__ROOT_ESCAPE;
        if (errno == ENOSYS) { __atomic_store_n(&missing, 1, __ATOMIC_RELAXED); return -3; }
        if (errno == EPERM) return -3;
        if (errno == ELOOP && what == KAMA__ROOT_OPEN && (flags & O_NOFOLLOW) && !(flags & O_EXCL)) return -3;   // a link at the end, or 40 on the way: the walk says which
        if (errno != EAGAIN) return -1;
    }
    return -3;
}
#endif
static inline int32_t kama__root_do(intptr_t root, const char* path, int what, int flags, uint32_t mode, struct stat* st, char* leaf) {
#if defined(__linux__) && !defined(__ANDROID__) && defined(__LP64__)
    const int32_t r = kama__root_openat2((int)root, path, what, flags, mode, st);
    if (r != -3) return r;
#endif
    return kama__root_walk((int)root, path, what, flags, mode, st, leaf);
}
// A directory to resolve beneath: its own path is followed like any other (the caller chose it).
static inline intptr_t kama_root_open(const char* path) { return (intptr_t)open(path, O_RDONLY | O_DIRECTORY | KAMA__O_CLOEXEC); }
static inline void     kama_root_close(intptr_t root)   { (void)close((int)root); }
// A root's names come from strangers (a request path, an archive entry), so what it opens as a file is a regular file
// and nothing else (KR-592). The open does not wait: O_NONBLOCK makes a FIFO's answer immediate, where a read-only open
// of one waits for a writer (C, Rust, Go and Python all do, measured), and a write-only open of one with no reader is
// ENXIO, as a socket's is on Linux (macOS answers a socket EOPNOTSUPP). O_NOCTTY keeps a terminal beneath the root
// from becoming the process's controlling one on its way to the refusal. Then the descriptor is asked what it is, so
// the check and the open are one file: a directory is EISDIR, anything else but a regular file KAMA__ROOT_NOT_FILE,
// and a regular file is handed back blocking again.
// nginx's mechanism (`ngx_open_and_stat_file`, "not to hang on FIFO files"); lighttpd opens the same way.
#define KAMA__O_ROOTFILE (O_NONBLOCK | O_NOCTTY)
static inline int32_t kama__root_regular(int32_t fd) {
    if (fd < 0) return fd == -1 && (errno == ENXIO || errno == EOPNOTSUPP) ? KAMA__ROOT_NOT_FILE : fd;
    struct stat st;
    if (fstat((int)fd, &st) != 0) { const int e = errno; close((int)fd); errno = e; return -1; }
    if (S_ISDIR(st.st_mode)) { close((int)fd); errno = EISDIR; return -1; }
    if (!S_ISREG(st.st_mode)) { close((int)fd); return KAMA__ROOT_NOT_FILE; }
    const int fl = fcntl((int)fd, F_GETFL);
    if (fl < 0 || fcntl((int)fd, F_SETFL, fl & ~O_NONBLOCK) != 0) { const int e = errno; close((int)fd); errno = e; return -1; }
    return fd;
}
// A file beneath the root. `how` is std::fs::OpenMode's order. -1, KAMA__ROOT_ESCAPE, or KAMA__ROOT_NOT_FILE.
static inline int32_t  kama_root_open_file(intptr_t root, const char* path, int32_t how) {
    return kama__root_regular(kama__root_do(root, path, KAMA__ROOT_OPEN, kama__root_flags((int)how) | KAMA__O_ROOTFILE,
                                            0666u, NULL, NULL));
}
// A directory beneath the root, as a descriptor: a root of its own, or one to list. `follow` 0 asks for the
// directory the path names itself, and a link there is ENOTDIR: a tree is removed through it, never through a link.
static inline intptr_t kama_root_open_dir(intptr_t root, const char* path, int32_t follow) {
    return (intptr_t)kama__root_do(root, path, KAMA__ROOT_OPEN, O_RDONLY | O_DIRECTORY | (follow ? 0 : O_NOFOLLOW), 0, NULL, NULL);
}
// kama_path_meta's facts for a path beneath the root.
static inline int32_t kama_root_meta(intptr_t root, const char* path, int32_t follow, uint64_t* outSize, int32_t* outKind,
                                     int64_t* outMtimeNs, uint32_t* outMode, uint32_t* outUid, uint32_t* outGid,
                                     int64_t* outCtimeNs, uint64_t* outDev, uint64_t* outIno) {
    struct stat st;
    const int32_t r = kama__root_do(root, path, follow ? KAMA__ROOT_STAT : KAMA__ROOT_LSTAT, 0, 0, &st, NULL);
    if (r == 0) kama__stat_facts(&st, outSize, outKind, outMtimeNs, outMode, outUid, outGid, outCtimeNs, outDev, outIno);
    return r;
}
// A directory's entries, read through its descriptor, so the directory listed is the one the resolution
// reached. The cursor owns the descriptor (`closedir` closes it); kama_dirnext's and kama_dirclose's DIR*.
static inline void* kama_root_dirlist(intptr_t dir) {
    DIR* d = fdopendir((int)dir);
    if (!d) { const int e = errno; close((int)dir); errno = e; }
    return (void*)d;
}
static inline kama_string kama_root_dirnext(void* dirp)  { return kama_dirnext(dirp); }
static inline int32_t     kama_root_dirclose(void* dirp) { return kama_dirclose(dirp); }

// The calls that name an ENTRY (make it, remove it, rename it): the path is resolved to the directory the entry
// is in, and the OS's own `…at` call is made there with the entry's bare name. None of them follows a link at
// that name, and the name holds no separator and is never `..`, so nothing they do can land outside.
// A separator at the end is never handed to the OS (BSD follows a link named `link/`): it is dropped for a call
// that means a directory, and ENOTDIR for one that cannot.
static inline int kama__root_ends_sep(const char* path) { const size_t n = strlen(path); return n > 1 && path[n - 1] == '/'; }
static inline int32_t kama__root_entry(intptr_t root, const char* path, int follow, char* leaf) {
    return kama__root_do(root, path, follow ? KAMA__ROOT_ENTRY_FOLLOW : KAMA__ROOT_ENTRY, 0, 0, NULL, leaf);
}
static inline int32_t kama__root_done(intptr_t root, int32_t dir, int rc) {
    if (dir != (int32_t)root) { const int e = errno; close((int)dir); errno = e; }
    return (int32_t)rc;
}
static inline int32_t kama_root_mkdir(intptr_t root, const char* path) {
    char leaf[KAMA__ROOT_LEAF];
    const int32_t d = kama__root_entry(root, path, 0, leaf);
    return d < 0 ? d : kama__root_done(root, d, mkdirat((int)d, leaf, 0777));
}
static inline int32_t kama_root_unlink(intptr_t root, const char* path) {
    char leaf[KAMA__ROOT_LEAF];
    if (kama__root_ends_sep(path)) { errno = ENOTDIR; return -1; }
    const int32_t d = kama__root_entry(root, path, 0, leaf);
    return d < 0 ? d : kama__root_done(root, d, unlinkat((int)d, leaf, 0));
}
static inline int32_t kama_root_rmdir(intptr_t root, const char* path) {
    char leaf[KAMA__ROOT_LEAF];
    const int32_t d = kama__root_entry(root, path, 0, leaf);
    return d < 0 ? d : kama__root_done(root, d, unlinkat((int)d, leaf, AT_REMOVEDIR));
}
// kama_mkdir_mode beneath a root: the mode set exactly, on a descriptor of the directory just made.
static inline int32_t kama_root_mkdir_mode(intptr_t root, const char* path, uint32_t mode) {
    char leaf[KAMA__ROOT_LEAF];
    const int32_t d = kama__root_entry(root, path, 0, leaf);
    if (d < 0) return d;
    int rc = mkdirat((int)d, leaf, (mode_t)(mode | 0400u));
    if (rc == 0) {
        const int fd = openat((int)d, leaf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | KAMA__O_CLOEXEC);
        if (fd < 0 || kama__mode_exact(fd, mode) != 0) {
            const int e = errno;
            (void)unlinkat((int)d, leaf, AT_REMOVEDIR);
            errno = e; rc = -1;
        }
        if (fd >= 0) { const int e = errno; close(fd); errno = e; }
    }
    return kama__root_done(root, d, rc);
}
// Both names beneath the root. A separator at the end of either means a directory is being renamed.
static inline int32_t kama_root_rename(intptr_t root, const char* from, const char* to) {
    char lf[KAMA__ROOT_LEAF], lt[KAMA__ROOT_LEAF];
    const int32_t df = kama__root_entry(root, from, 0, lf);
    if (df < 0) return df;
    const int32_t dt = kama__root_entry(root, to, 0, lt);
    if (dt < 0) return kama__root_done(root, df, (int)dt);
    int rc = 0;
    if (kama__root_ends_sep(from) || kama__root_ends_sep(to)) {
        struct stat st;
        rc = fstatat((int)df, lf, &st, AT_SYMLINK_NOFOLLOW);
        if (rc == 0 && !S_ISDIR(st.st_mode)) { errno = ENOTDIR; rc = -1; }
    }
    if (rc == 0) rc = renameat((int)df, lf, (int)dt, lt);
    (void)kama__root_done(root, dt, 0);
    return kama__root_done(root, df, rc);
}
// `original` is stored as written: a link's target is read when the link is followed, and judged then.
static inline int32_t kama_root_symlink(intptr_t root, const char* original, const char* at) {
    char leaf[KAMA__ROOT_LEAF];
    if (kama__root_ends_sep(at)) { errno = ENOTDIR; return -1; }
    const int32_t d = kama__root_entry(root, at, 0, leaf);
    return d < 0 ? d : kama__root_done(root, d, symlinkat(original, (int)d, leaf));
}
// A second name for the entry `original` names: a link there is itself given the name (`linkat` without
// AT_SYMLINK_FOLLOW), since the file it points at is not one this resolution reached.
static inline int32_t kama_root_hard_link(intptr_t root, const char* original, const char* at) {
    char lo[KAMA__ROOT_LEAF], la[KAMA__ROOT_LEAF];
    if (kama__root_ends_sep(original) || kama__root_ends_sep(at)) { errno = ENOTDIR; return -1; }
    const int32_t dorig = kama__root_entry(root, original, 0, lo);
    if (dorig < 0) return dorig;
    const int32_t da = kama__root_entry(root, at, 0, la);
    if (da < 0) return kama__root_done(root, dorig, (int)da);
    const int rc = linkat((int)dorig, lo, (int)da, la, 0);
    (void)kama__root_done(root, da, 0);
    return kama__root_done(root, dorig, rc);
}
// kama_set_permissions beneath a root. A link at the end is followed by the walk, so the name handed over is
// not one, and the mode is set without following (should a link be swapped in there, it is the link that is
// refused or changed, never what it points at). Linux has no such `chmod`: glibc learned AT_SYMLINK_NOFOLLOW in
// 2.32, by the route taken here, an O_PATH descriptor of the entry itself named through /proc. Where /proc is
// not mounted that is ENOTSUP, as glibc answers.
static inline int32_t kama_root_set_permissions(intptr_t root, const char* path, uint32_t mode) {
    char leaf[KAMA__ROOT_LEAF];
    const int32_t d = kama__root_entry(root, path, 1, leaf);
    if (d < 0) return d;
    struct stat st;
    int rc;
#if defined(__linux__)
    const int fd = openat((int)d, leaf, KAMA__O_WALK | O_NOFOLLOW | KAMA__O_CLOEXEC);
    rc = fd < 0 ? -1 : fstat(fd, &st);
    if (rc == 0 && S_ISLNK(st.st_mode)) { errno = ELOOP; rc = -1; }
    if (rc == 0) {
        char proc[32] = "/proc/self/fd/"; char digits[12]; int k = 0, at = 14;
        for (int v = fd; v > 0 || k == 0; v /= 10) digits[k++] = (char)('0' + v % 10);
        while (k > 0) proc[at++] = digits[--k];
        proc[at] = '\0';
        rc = chmod(proc, (mode_t)mode);
        if (rc != 0 && errno == ENOENT) errno = ENOTSUP;
        if (rc == 0) rc = fstat(fd, &st);
    }
    if (fd >= 0) { const int e = errno; close(fd); errno = e; }
#else
    rc = fchmodat((int)d, leaf, (mode_t)mode, AT_SYMLINK_NOFOLLOW);
    if (rc == 0) rc = fstatat((int)d, leaf, &st, AT_SYMLINK_NOFOLLOW);
#endif
    if (rc == 0 && ((uint32_t)st.st_mode & 0777u) != mode) { errno = EPERM; rc = -1; }
    return kama__root_done(root, d, rc);
}
// kama_open_create_mode beneath a root: the same order (made new, or opened without emptying; the mode made
// exact; only then emptied), each open a resolution of its own.
static inline int32_t kama_root_open_create_mode(intptr_t root, const char* path, uint32_t mode, int32_t how) {
    const int flags = (how == 2 ? O_RDWR : O_WRONLY) | (how == 1 ? O_APPEND : 0) | KAMA__O_ROOTFILE;
    int made = 1;
    int32_t fd = kama__root_do(root, path, KAMA__ROOT_OPEN, flags | O_CREAT | O_EXCL, mode, NULL, NULL);
    if (fd == -1 && errno == EEXIST && how != 3) {
        made = 0;
        fd = kama__root_do(root, path, KAMA__ROOT_OPEN, flags, 0, NULL, NULL);
        if (fd == -1 && errno == ENOENT) fd = kama__root_do(root, path, KAMA__ROOT_OPEN, flags | O_CREAT, mode, NULL, NULL);
    }
    fd = kama__root_regular(fd);   // before its mode is set or it is emptied: a FIFO's mode is never changed
    if (fd < 0) return fd;
    if (kama__mode_exact((int)fd, mode) != 0 || (how == 0 && !made && ftruncate((int)fd, 0) != 0)) {
        const int e = errno;
        close((int)fd);
        if (made) (void)kama_root_unlink(root, path);
        errno = e;
        return -1;
    }
    return fd;
}

// ---- process (std::process; POSIX fork/exec) -------------------------------
// A child's argv/envp are built HERE as copied `char*[]` (kama__sized_strdup) — owned independently of the kama `string` RAII,
// so they survive across fork even after the parent frees the source strings. kama holds only the opaque
// vector `UnsafePtr`, `int32` fds/pid, and the `int` wait-status folded to scalar accessors (like `struct stat`).
static inline void* kama_argv_new(int32_t n) {
    return kama__sized_zeroed(((size_t)n + 1) * sizeof(char*));   // n slots + NULL terminator, zeroed
}
static inline void kama_argv_set(void* v, int32_t i, const char* s) {
    ((char**)v)[i] = kama__sized_strdup(s ? s : "");       // own a copy (survives kama-string drop across fork)
}
static inline void kama_argv_free(void* v) {
    if (!v) return;
    for (char** p = (char**)v; *p; ++p) kama__sized_free(*p);
    kama__sized_free(v);
}
// Build the child's envp: start from the parent `environ` (unless `clear`), then apply each "KEY=VALUE"
// override — REPLACING an inherited entry with the same KEY (getenv semantics: a plain append wouldn't
// override, since libc returns the first match), else appending. `overrides` is a NULL-terminated char*[]
// of "KEY=VALUE". Returns a fresh char*[] of copies (free with kama_argv_free). Done in the PARENT (allocating
// is safe there); the child only assigns the result to `environ` then execs.
static inline void* kama_envp_build(void* overridesV, int32_t clear) {
    char** ov = (char**)overridesV;
    int nov = 0; if (ov) while (ov[nov]) nov++;
    int nbase = 0; if (!clear && environ) while (environ[nbase]) nbase++;
    char** out = (char**)kama__sized_zeroed(((size_t)nbase + (size_t)nov + 1) * sizeof(char*));
    int k = 0;
    for (int i = 0; i < nbase; i++) {
        const char* e = environ[i];
        const char* eq = strchr(e, '=');
        size_t klen = eq ? (size_t)(eq - e) : strlen(e);
        int overridden = 0;
        for (int j = 0; j < nov; j++) {
            const char* o = ov[j]; const char* oeq = strchr(o, '=');
            size_t olen = oeq ? (size_t)(oeq - o) : strlen(o);
            if (olen == klen && strncmp(o, e, klen) == 0) { overridden = 1; break; }
        }
        if (!overridden) out[k++] = kama__sized_strdup(e);
    }
    for (int j = 0; j < nov; j++) out[k++] = kama__sized_strdup(ov[j]);
    out[k] = NULL;
    return out;
}
// Create a pipe with BOTH ends close-on-exec. Critical for the fork/exec model: without it the child
// inherits a copy of EVERY parent pipe fd, and in particular a stdin pipe's WRITE end — so `closeStdin()`
// in the parent would never deliver EOF (the child keeps its own inherited write end open) and a child
// like `cat` blocks forever. CLOEXEC makes exec close every inherited end; the dup2'd 0/1/2 survive (dup2
// clears CLOEXEC on the new fd). Linux makes both ends so in one call; macOS has no pipe2(), so the pair is
// marked under the fork gate above.
// `parentWrites` says which end the parent keeps, which only Windows needs (its parent end is the overlapped one).
static inline int32_t kama_pipe(int32_t parentWrites, int32_t* outRd, int32_t* outWr) {
    (void)parentWrites;
    int fds[2];
#if defined(__linux__)
    if (pipe2(fds, O_CLOEXEC) != 0) return -1;
#else
    kama__cloexec_enter();
    if (pipe(fds) != 0) { kama__cloexec_leave(); return -1; }
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        int e = errno; close(fds[0]); close(fds[1]); kama__cloexec_leave(); errno = e; return -1;
    }
    kama__cloexec_leave();
#endif
    *outRd = (int32_t)fds[0]; *outWr = (int32_t)fds[1];
    return 0;
}
// fork + (optional chdir) + dup2 the three std fds + execvp. Between fork and exec the child touches ONLY
// async-signal-safe calls (chdir/dup2/close/execvp/_exit + a bare `environ =` pointer store) — NEVER malloc
// or setenv — so a custom env is a fully-built envp assigned to `environ` (built in the PARENT, where malloc
// is safe). In a multithreaded (isolate) parent only the forking thread survives in the child, and it holds
// no lock it must kama_release, so this is safe. Each std-fd arg is a real fd to dup2 (a pipe end or /dev/null),
// or -1 to leave the inherited fd untouched. Returns 0 (pid in *outPid) or -1 (fork failed).
// Two out-params carry the child identity: `outHandle` is the wait handle (`isize`/ptrdiff_t — a raw pid on
// POSIX, so handle==pid here; a `(ptrdiff_t)HANDLE` on Windows) and `outPid` is the real OS pid for `.id()`.
// Keeping them separate lets Windows wait/kill on the HANDLE while `.id()` still reports the pid.
// `group` (KR-170): 0 the parent's group, 1 a NEW group the child leads, 2 JOIN group `pgid` (a pipeline's
// children share one), 3 a new SESSION (setsid: a new group too, and no controlling terminal). They exclude each
// other — setsid fails in a process that already leads a group — so they are one value. Set in the child, before
// exec, and for a group in the parent as well, which closes the race where the parent signals the group before
// the child has joined it (EACCES once the child has exec'd is that race lost harmlessly: the child did it).
// `outJob` is Windows' (a Job Object); POSIX answers 0.
extern int setpgid(pid_t, pid_t);
extern pid_t setsid(void);
extern int killpg(pid_t, int);         // <signal.h>'s, likewise past ISO C
#if !defined(__EMSCRIPTEN__)   // no `fork` there: `CHILD_PROCESSES` keeps `Command` out of a wasm build, so nothing calls it
static inline int32_t kama_proc_spawn(void* argv, void* envp, const char* cwd,
                                      int32_t inFd, int32_t outFd, int32_t errFd, int32_t group, int32_t pgid,
                                      ptrdiff_t* outHandle, int32_t* outPid, ptrdiff_t* outJob) {
    *outJob = 0;
    // A new SESSION can only be made by the child (setsid), so the parent cannot close that race the way it does
    // for a group. It waits instead, on a close-on-exec pipe the child holds until its exec (or its exit): once
    // that read sees end-of-file, the session — and the group it leads — exists, and a group signal finds it.
    int32_t syncRd = -1, syncWr = -1;
    if (group == 3 && kama_pipe(0, &syncRd, &syncWr) != 0) return -1;   // before the gate: kama_pipe may take it
    kama__fork_gate_close();                               // no descriptor half-made in another isolate (KR-174)
    // Signals are held across the fork. Until its exec the child has the parent's handlers, so one it was sent that soon
    // ran in the child as the parent's: a parent that listens for a request to stop (kama_stop.h) heard its child's.
    sigset_t all, was;
    sigfillset(&all);
    sigprocmask(SIG_SETMASK, &all, &was);
    int pid = fork();
    if (pid != 0) {                                        // the parent, or a failed fork; the child execs or exits
        sigprocmask(SIG_SETMASK, &was, NULL);
        kama__fork_gate_open();
    }
    if (pid < 0) { if (syncRd >= 0) { close(syncRd); close(syncWr); } return -1; }
    if (pid == 0) {                                        // ---- child (async-signal-safe only) ----
        if (syncRd >= 0) close(syncRd);                    // the write end stays, until exec closes it
        static const int asks[2] = { SIGTERM, SIGINT };    // back to the default, unless ignored: `nohup` reaches a child
        for (int i = 0; i < 2; ++i) {
            struct sigaction had;
            if (sigaction(asks[i], NULL, &had) == 0 && had.sa_handler != SIG_IGN) (void)signal(asks[i], SIG_DFL);
        }
        // None held, whichever thread started it: a job's holds every one, and a child given that mask never heard
        // `terminate()`. (Rust's std starts a child so too.)
        sigemptyset(&all);
        sigprocmask(SIG_SETMASK, &all, NULL);
        // SIGPIPE at its default, which is what an exec'd program expects: an ignored signal survives exec, so a
        // `head` or `yes` spawned from here would otherwise get EPIPE where it expects to be stopped.
        { extern int kama__sigpipe_owned; if (kama__sigpipe_owned) (void)signal(SIGPIPE, SIG_DFL); }
        if (group == 1 && setpgid(0, 0) != 0) _exit(127);
        if (group == 2 && setpgid(0, (pid_t)pgid) != 0) _exit(127);
        if (group == 3 && setsid() < 0) _exit(127);
        if (cwd && cwd[0]) { if (chdir(cwd) != 0) _exit(127); }
        // The three streams (KR-171). A source already in 0..2 but not in its own place is moved above 2 first,
        // or an earlier dup2 would overwrite it (a `Handle` that is the parent's stdin, given as stdout); one
        // already in its place keeps it, with close-on-exec cleared, as dup2 would have. `errFd` -2 is stderr
        // into stdout (`2>&1`), done last so it follows wherever stdout went. Every dup2 is checked: a child
        // whose streams are not what it was promised never runs.
        int src[3] = { (int)inFd, (int)outFd, (int)errFd };
        for (int t = 0; t < 3; ++t)
            if (src[t] >= 0 && src[t] <= 2 && src[t] != t) { src[t] = fcntl(src[t], F_DUPFD, 3); if (src[t] < 0) _exit(127); }
        for (int t = 0; t < 3; ++t) {
            if (src[t] < 0) continue;
            if (src[t] == t) { if (fcntl(t, F_SETFD, 0) != 0) _exit(127); continue; }
            if (dup2(src[t], t) != t) _exit(127);
        }
        if (errFd == -2 && dup2(1, 2) != 2) _exit(127);
        for (int t = 0; t < 3; ++t)
            if (src[t] > 2 && (t == 0 || src[t] != src[t - 1]) && (t < 2 || src[t] != src[0])) close(src[t]);
        if (envp) environ = (char**)envp;
        execvp(((char**)argv)[0], (char* const*)argv);
        _exit(127);                                        // exec failed (ENOENT/EACCES/...) — 127 convention
    }
    if (group == 1) (void)setpgid((pid_t)pid, (pid_t)pid);     // ---- parent: the same, so no signal can race it
    if (group == 2) (void)setpgid((pid_t)pid, (pid_t)pgid);
    if (syncRd >= 0) {                                         // a session: wait for the child's exec (above)
        close(syncWr);
        char c;
        while (read(syncRd, &c, 1) < 0 && errno == EINTR) { }
        close(syncRd);
    }
    *outHandle = (ptrdiff_t)pid; *outPid = (int32_t)pid;   // ---- parent (POSIX: handle == pid) ----
    return 0;
}
#endif
// Signal a whole process group (KR-170) — every process in it, the leader's children included. `job` is Windows'.
static inline int32_t kama_group_signal(ptrdiff_t job, int32_t pgid, int32_t sig) {
    (void)job;
    if (pgid <= 0) { errno = EINVAL; return -1; }        // never "this process's own group" (pgid 0)
    return (int32_t)killpg((pid_t)pgid, (int)sig);
}
static inline void kama_job_close(ptrdiff_t job) { (void)job; }
// A `struct timeval` duration in nanoseconds.
static inline int64_t kama__timeval_ns(struct timeval t) { return (int64_t)t.tv_sec * 1000000000ll + (int64_t)t.tv_usec * 1000ll; }
extern pid_t wait4(pid_t, int*, int, struct rusage*);   // <sys/wait.h>'s, BSD's: past POSIX, so musl hides it from -std=c11
// wait4 folded to scalar; `handle` is the pid on POSIX. Returns >0 (reaped; status in *outStatus, and the child's
// CPU time in *outUser/*outSys when they are not NULL), 0 (WNOHANG: still running), -1 (err). `wait4` is the
// reap that keeps the child's usage, which no later call can read: it is gone with the child.
static inline int32_t kama_proc_wait(ptrdiff_t handle, int32_t* outStatus, int32_t flags, int64_t* outUser, int64_t* outSys) {
    int st = 0;
    struct rusage ru;
    int r = (int)wait4((pid_t)handle, &st, (int)flags, &ru);
    if (r > 0) {
        *outStatus = (int32_t)st;
        if (outUser) *outUser = kama__timeval_ns(ru.ru_utime);
        if (outSys) *outSys = kama__timeval_ns(ru.ru_stime);
    }
    return (int32_t)r;
}
// This process's CPU time so far, user and system, in nanoseconds; `getrusage` counts in microseconds. 0, or -1 on
// error, which only a bad pointer reaches.
static inline int32_t kama_cpu_time(int64_t* outUser, int64_t* outSys) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return -1;
    *outUser = kama__timeval_ns(ru.ru_utime);
    *outSys = kama__timeval_ns(ru.ru_stime);
    return 0;
}
static inline int32_t kama_proc_exited(int32_t st)      { return WIFEXITED(st)   ? 1 : 0; }
static inline uint8_t kama_proc_exit_code(int32_t st)   { return (uint8_t)WEXITSTATUS(st); }   // POSIX keeps one byte
static inline int32_t kama_proc_signaled(int32_t st)    { return WIFSIGNALED(st) ? 1 : 0; }
static inline int32_t kama_proc_term_signal(int32_t st) { return (int32_t)WTERMSIG(st); }
static inline int32_t kama_kill(ptrdiff_t handle, int32_t pgid, int32_t sig) { (void)pgid; return (int32_t)kill((int)handle, (int)sig); }
// ---- detached-child reaper -------------------------------------------------
// POSIX has NO "detach" for a child. A Process dropped before its child exits leaves a ZOMBIE in this
// process's table until the PARENT exits — reparenting to init happens on parent death, not on handle
// drop. So dropping N not-yet-exited children pins N process-table slots, and once the per-user cap is
// hit `fork()` starts failing with EAGAIN (macOS kern.maxprocperuid = 2666, so a few thousand detaches
// is enough to wedge a program; Linux's default cap is high enough to hide it).
//
// So a drop that can't reap immediately PARKS the pid here, and every later drop sweeps the park with
// WNOHANG. That keeps the destructor non-blocking (the whole point of detach-on-drop) while bounding
// zombies to children that are genuinely still running. Only pids their owner has already given up on
// are ever parked, so a Process the user can still wait() on can never have its status stolen.
//
// One definition, in the entry TU (kama.cemit.cpp emits it): the accessors are `static inline` and get
// inlined into every TU, so a per-TU `static` would give each TU its own park and defeat the sweep —
// the same hazard as the panic hook / log sink / argv slots.
extern int*   kama_reap_pids;
extern size_t kama_reap_len;
extern size_t kama_reap_cap;
extern int    kama_reap_lock;   // test-and-set spinlock: two isolates can drop a Process concurrently

static inline int kama_reap_keep(int r) {                  // still ours to reap later?
    return r == 0 || (r < 0 && errno == EINTR);            // 0 = running; EINTR = ask again
}
// Sweep the park, compacting out everything reaped (or gone). Caller holds the lock.
static inline void kama_reap_sweep(void) {
    size_t w = 0;
    for (size_t i = 0; i < kama_reap_len; ++i) {
        int st = 0;
        int r = (int)waitpid(kama_reap_pids[i], &st, WNOHANG);
        if (kama_reap_keep(r)) kama_reap_pids[w++] = kama_reap_pids[i];
    }
    kama_reap_len = w;
}
// Non-blocking release on drop: reap the child if it already exited, else park it for a later sweep.
// Never blocks. (The Windows branch above closes the process HANDLE instead — no zombies there.)
static inline void kama_proc_detach(ptrdiff_t handle) {
    while (__atomic_test_and_set(&kama_reap_lock, __ATOMIC_ACQUIRE)) { }
    kama_reap_sweep();
    int st = 0;
    int r = (int)waitpid((int)handle, &st, WNOHANG);
    if (kama_reap_keep(r)) {
        if (kama_reap_len == kama_reap_cap) {
            size_t cap = kama_reap_cap ? kama_reap_cap * 2 : 16;
            int* p = (int*)kama_alloc(cap * sizeof(int), _Alignof(int));
            if (p) {
                if (kama_reap_len) kama_copy(p, kama_reap_pids, kama_reap_len * sizeof(int));
                if (kama_reap_pids) kama_free(kama_reap_pids, kama_reap_cap * sizeof(int), _Alignof(int));
                kama_reap_pids = p; kama_reap_cap = cap;
            }
        }
        if (kama_reap_len < kama_reap_cap) kama_reap_pids[kama_reap_len++] = (int)handle;
        // else: allocation failed — drop the pid rather than fail the destructor. That child stays a
        // zombie until exit (the pre-reaper behaviour), which is the right way to lose this race.
    }
    __atomic_clear(&kama_reap_lock, __ATOMIC_RELEASE);
}
// The platform null device, opened read/write. POSIX = "/dev/null" (Windows branch = "NUL").
static inline int32_t kama_open_null_read(void)  { return (int32_t)open("/dev/null", O_RDONLY | KAMA__O_CLOEXEC); }
static inline int32_t kama_open_null_write(void) { return (int32_t)open("/dev/null", O_WRONLY | KAMA__O_CLOEXEC); }
static inline int32_t kama_WNOHANG(void) { return (int32_t)WNOHANG; }
static inline int32_t kama_SIGKILL(void) { return (int32_t)SIGKILL; }
static inline int32_t kama_SIGTERM(void) { return (int32_t)SIGTERM; }

// Millisecond sleep (used by the cross-platform proc_* test helper; a general convenience too). POSIX uses
// the `poll(NULL, 0, ms)` idiom — no extra include beyond <poll.h>, already pulled in above.
static inline void kama_sleep_ms(int32_t ms) { poll((struct pollfd*)0, 0, (int)ms); }

// Concurrent dual-drain of two pipe read-fds to EOF, each into its own growable funnel buffer. This
// is what `run()` uses to capture a child's stdout+stderr without deadlocking (reading one to EOF then the
// other would block once the child fills the second pipe). POSIX drains via `poll` (works on pipe fds); the
// Windows branch reads both with overlapped operations instead (kama__capture_win, at the end of this file). On success returns 0 and fills
// *outBuf/*outLen/*outCap and *errBuf/*errLen/*errCap — each a heap buffer the caller copies out then frees
// with kama_free(buf, cap, 1) (a NULL buffer with len 0 when a stream produced no bytes). Returns -1 on a hard poll/read error (both
// buffers freed). `poll` ignores a negative fd, so a finished stream is masked by setting its pollfd.fd to -1.
// One read of `fd` onto the end of its capture buffer, grown by doubling from 64 KiB: the count, 0 at EOF, or -1 with
// errno set (ENOMEM when the buffer cannot grow). kama_capture2_parked's too.
static inline ptrdiff_t kama__capture_read(int fd, uint8_t** buf, size_t* len, size_t* cap) {
    if (*len == *cap) {
        size_t ncap = *cap ? *cap * 2 : 65536;
        uint8_t* nb = (uint8_t*)kama_alloc(ncap, 1);
        if (!nb) { errno = ENOMEM; return -1; }
        if (*len) kama_copy(nb, *buf, *len);
        if (*buf) kama_free(*buf, *cap, 1);
        *buf = nb; *cap = ncap;
    }
    const ptrdiff_t r = (ptrdiff_t)read(fd, *buf + *len, *cap - *len);
    if (r > 0) *len += (size_t)r;
    return r;
}
static inline int32_t kama_capture2(int32_t outFd, int32_t errFd,
                                    uint8_t** outBuf, size_t* outLen, size_t* outCap,
                                    uint8_t** errBuf, size_t* errLen, size_t* errCap) {
    int    fds[2]  = { (int)outFd, (int)errFd };
    uint8_t* buf[2] = { NULL, NULL };
    size_t len[2]  = { 0, 0 }, cap[2] = { 0, 0 };
    int    done[2] = { outFd < 0, errFd < 0 };              // a stream not captured (KR-171) is drained at once
    struct pollfd pfd[2];
    while (!done[0] || !done[1]) {
        for (int i = 0; i < 2; i++) {
            pfd[i].fd = done[i] ? -1 : fds[i];      // negative fd => poll ignores this slot
            pfd[i].events = POLLIN; pfd[i].revents = 0;
        }
        int pr = poll(pfd, 2, -1);
        if (pr < 0) { if (errno == EINTR) continue; goto fail; }
        for (int i = 0; i < 2; i++) {
            if (done[i] || !(pfd[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ptrdiff_t r = kama__capture_read(fds[i], &buf[i], &len[i], &cap[i]);
            if (r == 0) { done[i] = 1; }                    // EOF: child closed this end
            else if (r < 0) { if (errno == EINTR || errno == EAGAIN) continue; goto fail; }
        }
    }
    *outBuf = buf[0]; *outLen = len[0]; *outCap = cap[0];
    *errBuf = buf[1]; *errLen = len[1]; *errCap = cap[1];
    return 0;
fail:
    for (int i = 0; i < 2; i++) if (buf[i]) kama_free(buf[i], cap[i], 1);
    return -1;
}

// ---- TCP sockets -----------------------------------------------------------
// Handles are `ptrdiff_t` (isize). The address calls (bind/connect/sendto/recvfrom/getsockname) are written
// once, below the platform split. `family` is kama's 4 or 6, never an AF_* value, which differ per OS.
static inline int32_t   kama_net_init(void) { return 0; }   // POSIX: nothing to init (Windows: WSAStartup)
// A write to a peer that has closed must return EPIPE, not raise SIGPIPE: MSG_NOSIGNAL on every send, and on
// Apple SO_NOSIGPIPE on every socket kama makes or accepts as well. Per SOCKET, so it holds in a `--shared` library
// too, where the process-wide disposition belongs to the host (see kama__sigpipe_init).
static inline void kama__nosigpipe(ptrdiff_t fd) {
#if defined(SO_NOSIGPIPE)
    if (fd >= 0) { int one = 1; (void)setsockopt((int)fd, SOL_SOCKET, SO_NOSIGPIPE, &one, (socklen_t)sizeof one); }
#else
    (void)fd;
#endif
}
#if defined(MSG_NOSIGNAL)
#define KAMA__SEND_FLAGS MSG_NOSIGNAL
#else
#define KAMA__SEND_FLAGS 0
#endif
// A data call on a socket kama made non-blocking also passes MSG_DONTWAIT (KR-3 decision 13): the mode belongs to the
// open file, which a duplicate shares, so a duplicate set back to blocking could otherwise stall a fiber's core.
#if defined(MSG_DONTWAIT)
#define KAMA__NET_DONTWAIT(mode) (((mode) & KAMA_NET_KAMA_NB) ? MSG_DONTWAIT : 0)
#else
#define KAMA__NET_DONTWAIT(mode) ((void)(mode), 0)
#endif
// Every socket kama opens, close-on-exec (KR-174): atomically by SOCK_CLOEXEC on Linux, else marked under the gate.
static inline ptrdiff_t kama__socket(int domain, int type) {
#if defined(__linux__)
    return (ptrdiff_t)socket(domain, type | SOCK_CLOEXEC, 0);
#elif defined(__EMSCRIPTEN__)
    return (ptrdiff_t)socket(domain, type, 0);
#else
    kama__cloexec_enter();
    int fd = kama__cloexec_mark(socket(domain, type, 0));
    kama__cloexec_leave();
    return (ptrdiff_t)fd;
#endif
}
static inline ptrdiff_t kama_socket_tcp(int32_t family) {
    ptrdiff_t fd = kama__socket(family == 6 ? AF_INET6 : AF_INET, SOCK_STREAM);
    kama__nosigpipe(fd);
    return fd;
}
static inline int32_t   kama_set_reuseaddr(ptrdiff_t fd) {
    int one = 1; return (int32_t)setsockopt((int)fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof one);
}
// See the Windows twin: POSIX refuses a second bind of a held port without asking.
static inline int32_t   kama_set_exclusiveaddr(ptrdiff_t fd) { (void)fd; return 0; }
// A listener's: TIME_WAIT reuse, so a restarted server binds its port at once (see the Windows twin for why that
// one sets nothing).
static inline int32_t   kama_set_listen_reuseaddr(ptrdiff_t fd) { return kama_set_reuseaddr(fd); }
// Several listeners on one port (KR-206), set before `bind`. What the kernel then does differs, and each OS's
// `ListenOptions` names its own: Linux spreads new connections across the listeners (`balance`); macOS hands every
// new connection to the listener bound last (`handOff`, measured: 200 of 200).
static inline int32_t   kama_set_reuseport(ptrdiff_t fd) {
#ifdef SO_REUSEPORT
    int one = 1; return (int32_t)setsockopt((int)fd, SOL_SOCKET, SO_REUSEPORT, &one, (socklen_t)sizeof one);
#else
    (void)fd; errno = EINVAL; return -1;
#endif
}
static inline int32_t   kama_listen(ptrdiff_t fd, int32_t backlog) { return (int32_t)listen((int)fd, (int)backlog); }
// The accepted socket starts in the listener's blocking mode on every OS. The BSDs' accept() inherits O_NONBLOCK;
// Linux's accept4() does not, so it is read off the listener and passed on — a non-blocking listener means an event
// loop, and on Linux its first idle client used to block it. The listener's flags are the only truth: kama keeps no
// mode of its own, and an adopted descriptor arrives with whatever mode its maker set.
static inline ptrdiff_t kama_accept(ptrdiff_t fd) {
#if defined(__linux__)
    int fl = fcntl((int)fd, F_GETFL);
    int nb = (fl >= 0 && (fl & O_NONBLOCK)) ? SOCK_NONBLOCK : 0;
    ptrdiff_t c = (ptrdiff_t)accept4((int)fd, (struct sockaddr*)0, (socklen_t*)0, SOCK_CLOEXEC | nb);
#elif defined(__EMSCRIPTEN__)
    ptrdiff_t c = (ptrdiff_t)accept((int)fd, (struct sockaddr*)0, (socklen_t*)0);
#else
    kama__cloexec_enter();
    ptrdiff_t c = (ptrdiff_t)kama__cloexec_mark(accept((int)fd, (struct sockaddr*)0, (socklen_t*)0));
    kama__cloexec_leave();
#endif
    kama__nosigpipe(c);
    return c;
}
static inline ptrdiff_t kama_recv(ptrdiff_t fd, uint8_t* buf, size_t n, int32_t mode) {
    return (ptrdiff_t)recv((int)fd, buf, n, KAMA__NET_DONTWAIT(mode));
}
static inline ptrdiff_t kama_send(ptrdiff_t fd, const uint8_t* buf, size_t n, int32_t mode) {
    return (ptrdiff_t)send((int)fd, buf, n, KAMA__SEND_FLAGS | KAMA__NET_DONTWAIT(mode));
}
// `TcpStream.sendFile` (KR-207): up to `count` bytes of the file `fd` from `offset`, straight from the page cache to the
// socket, and the file's own cursor never moves. The count sent, 0 when `offset` is at or past the end, or -1 with
// errno. ENOSYS means "not this way": this OS has no such call, or the kernel cannot send THIS file so (Linux's EINVAL
// for a file with no page-cache path, a pipe or /proc; macOS's ENOTSUP and EOPNOTSUPP), each folded into ENOSYS here.
// The kama side answers ENOSYS with a buffered copy, so the result is the same everywhere and only the cost differs.
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <sys/sendfile.h>
// Linux's sendfile takes no MSG_NOSIGNAL, so a peer that has gone raises SIGPIPE. A kama executable ignores it from
// `main` on, but a `--shared` library has no `main`, and there each socket must cover itself, as MSG_NOSIGNAL does for
// every other send: a host at the default would be killed. So it is blocked for the call, and one this call raised is
// consumed (one already pending is left alone), and the caller sees EPIPE, as from any send. tools/check-sigpipe.sh's
// fourth check holds it down (measured: without the block, a C host at the default dies, 141). `sigprocmask`, not
// `pthread_sigmask`: on Linux it acts on the calling thread alone, and it is in libc on every glibc, where
// `pthread_sigmask` needs libpthread before 2.34, which kama links only for a program with isolates.
static inline ptrdiff_t kama_send_file(ptrdiff_t sock, int32_t fd, uint64_t offset, uint64_t count, int32_t mode, uint64_t by) {
    (void)mode; (void)by;                                  // Windows' alone: its overlapped wait (below)
    sigset_t pipe, old, pending;
    sigemptyset(&pipe); sigaddset(&pipe, SIGPIPE);
    sigprocmask(SIG_BLOCK, &pipe, &old);
    sigpending(&pending);
    const int already = sigismember(&pending, SIGPIPE);
    off_t off = (off_t)offset;
    const size_t n = count > 0x7ffff000u ? (size_t)0x7ffff000u : (size_t)count;   // the most Linux moves in one call
    const ssize_t r = sendfile((int)sock, (int)fd, &off, n);
    const int e = errno;
    // Consumed whatever the call returned: a send cut short by the peer going answers the PARTIAL count and still
    // raises SIGPIPE (measured: a check on EPIPE alone let it through, and the process died, 141).
    if (!already) {
        sigset_t now;
        sigpending(&now);
        if (sigismember(&now, SIGPIPE)) { const struct timespec zero = { 0, 0 }; (void)sigtimedwait(&pipe, NULL, &zero); }
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
    errno = e == EINVAL ? ENOSYS : e;
    return (ptrdiff_t)r;
}
#elif defined(__APPLE__)
// SO_NOSIGPIPE, set on every kama socket at creation, covers sendfile too. A non-blocking socket that took part of the
// count says so in `len` alongside EAGAIN, and what went counts.
static inline ptrdiff_t kama_send_file(ptrdiff_t sock, int32_t fd, uint64_t offset, uint64_t count, int32_t mode, uint64_t by) {
    (void)mode; (void)by;                                  // Windows' alone: its overlapped wait (below)
    off_t len = (off_t)(count > (uint64_t)0x7fffffffffffffffull ? 0x7fffffffffffffffull : count);
    if (sendfile((int)fd, (int)sock, (off_t)offset, &len, NULL, 0) == 0) return (ptrdiff_t)len;
    if ((errno == EAGAIN || errno == EINTR) && len > 0) return (ptrdiff_t)len;
    if (errno == ENOTSUP || errno == EOPNOTSUPP) errno = ENOSYS;
    return -1;
}
#else
static inline ptrdiff_t kama_send_file(ptrdiff_t sock, int32_t fd, uint64_t offset, uint64_t count, int32_t mode, uint64_t by) {
    (void)mode; (void)by;                                  // Windows' alone: its overlapped wait (below)
    (void)sock; (void)fd; (void)offset; (void)count; errno = ENOSYS; return -1;
}
#endif
static inline int32_t   kama_close_socket(ptrdiff_t fd) { return (int32_t)close((int)fd); }

// ---- Unix-domain sockets and who is on the other end ---------------------------------------------------------
// The SIGPIPE rule of the TCP sockets above holds here unchanged: SO_NOSIGPIPE at creation (Apple), MSG_NOSIGNAL
// on every send, and kama_accept already applies it to an accepted socket of any family.
static inline ptrdiff_t kama_socket_unix(int32_t datagram) {
    ptrdiff_t fd = kama__socket(AF_UNIX, datagram ? SOCK_DGRAM : SOCK_STREAM);
    kama__nosigpipe(fd);
    return fd;
}
// The peer of a connected Unix socket: its process, user and primary group. Linux reports what the kernel
// recorded at connect (SO_PEERCRED); macOS the peer's credentials (LOCAL_PEERCRED, whose first group is the
// effective one) and its pid (LOCAL_PEERPID).
static inline int32_t kama_unix_peer(ptrdiff_t fd, int32_t* pid, uint32_t* uid, uint32_t* gid) {
#if defined(__APPLE__)
    struct xucred xc; socklen_t l = (socklen_t)sizeof xc;
    if (getsockopt((int)fd, SOL_LOCAL, LOCAL_PEERCRED, &xc, &l) != 0) return -1;
    if (xc.cr_version != XUCRED_VERSION || xc.cr_ngroups < 1) { errno = EINVAL; return -1; }
    pid_t p = 0; socklen_t pl = (socklen_t)sizeof p;
    if (getsockopt((int)fd, SOL_LOCAL, LOCAL_PEERPID, &p, &pl) != 0) return -1;
    *pid = (int32_t)p; *uid = (uint32_t)xc.cr_uid; *gid = (uint32_t)xc.cr_groups[0];
    return 0;
#elif defined(SO_PEERCRED)
    // `struct ucred`'s layout, spelled here: glibc declares the name only under _GNU_SOURCE.
    struct { int32_t pid; uint32_t uid; uint32_t gid; } c; socklen_t l = (socklen_t)sizeof c;
    if (getsockopt((int)fd, SOL_SOCKET, SO_PEERCRED, &c, &l) != 0) return -1;
    *pid = c.pid; *uid = c.uid; *gid = c.gid;
    return 0;
#else
    (void)fd; (void)pid; (void)uid; (void)gid; errno = ENOPROTOOPT; return -1;
#endif
}
// Every group the peer belongs to, up to `cap` into out[]. Returns how many there are, which may exceed cap —
// the caller asks again with room. Linux 4.13+ (SO_PEERGROUPS); macOS lists up to 16 (LOCAL_PEERCRED).
static inline ptrdiff_t kama_unix_peer_groups(ptrdiff_t fd, uint32_t* out, size_t cap) {
#if defined(__APPLE__)
    struct xucred xc; socklen_t l = (socklen_t)sizeof xc;
    if (getsockopt((int)fd, SOL_LOCAL, LOCAL_PEERCRED, &xc, &l) != 0) return -1;
    if (xc.cr_version != XUCRED_VERSION) { errno = EINVAL; return -1; }
    for (int i = 0; i < xc.cr_ngroups && (size_t)i < cap; ++i) out[i] = (uint32_t)xc.cr_groups[i];
    return (ptrdiff_t)xc.cr_ngroups;
#elif defined(SO_PEERGROUPS)
    socklen_t l = (socklen_t)(cap * sizeof(uint32_t));
    if (getsockopt((int)fd, SOL_SOCKET, SO_PEERGROUPS, out, &l) != 0) {
        if (errno == ERANGE) return (ptrdiff_t)(l / sizeof(uint32_t));   // l now says how much room it needs
        return -1;
    }
    return (ptrdiff_t)(l / sizeof(uint32_t));
#else
    (void)fd; (void)out; (void)cap; errno = ENOPROTOOPT; return -1;
#endif
}
static inline uint32_t kama_getuid(void) { return (uint32_t)getuid(); }
static inline int32_t  kama_getpid(void) { return (int32_t)getpid(); }

// ---- other processes: liveness and identity (std::process, KR-219) ----------------------------------------------
// 1 when a process has this id (or group), 0 when none does, -1 on error. `kill(…, 0)` sends nothing; EPERM is a
// process that exists and is another user's. An exited child its parent has not reaped still exists. The browser
// and Node's emscripten runtime have no other processes to ask about: ENOSYS.
static inline int32_t kama__kill0(pid_t target) {
#if defined(__EMSCRIPTEN__)
    (void)target; errno = ENOSYS; return -1;
#else
    if (kill(target, 0) == 0) return 1;
    if (errno == EPERM) return 1;
    if (errno == ESRCH) return 0;
    return -1;
#endif
}
static inline int32_t kama_proc_exists(int32_t pid) {
    if (pid <= 0) { errno = EINVAL; return -1; }
    return kama__kill0((pid_t)pid);
}
static inline int32_t kama_pgrp_exists(int32_t group) {
    if (group <= 0) { errno = EINVAL; return -1; }
    return kama__kill0(-(pid_t)group);
}
// The limit on open descriptors, RLIMIT_NOFILE (std::process, KR-210), as what can actually be opened. No limit at all
// reads as UINT64_MAX, whatever the OS spells RLIM_INFINITY (macOS: 2^63-1). macOS also enforces
// `kern.maxfilesperproc` whatever setrlimit accepted: measured on Darwin 25, setrlimit takes any soft value up to
// RLIM_INFINITY and reads it back, so a shell's 1048576 is a number nothing can reach (61440 here). Both values are
// bounded by it there, which is also Go's cap (os/rlimit_darwin.go). Older macOS refused a soft limit above it.
static inline uint64_t kama__nofile_u64(rlim_t v) { return v == RLIM_INFINITY ? UINT64_MAX : (uint64_t)v; }
static inline int32_t kama_nofile_limit(uint64_t* soft, uint64_t* hard) {
    struct rlimit r;
    if (getrlimit(RLIMIT_NOFILE, &r) != 0) return -1;
    uint64_t s = kama__nofile_u64(r.rlim_cur), h = kama__nofile_u64(r.rlim_max);
#if defined(__APPLE__)
    int per = 0; size_t n = sizeof per;
    if (sysctlbyname("kern.maxfilesperproc", &per, &n, NULL, 0) == 0 && per > 0) {
        if (s > (uint64_t)per) s = (uint64_t)per;
        if (h > (uint64_t)per) h = (uint64_t)per;
    }
#endif
    *soft = s; *hard = h;
    return 0;
}
// Soft to hard, never lowering it. 0, or -1 with errno.
static inline int32_t kama_nofile_raise(void) {
    uint64_t s, h;
    if (kama_nofile_limit(&s, &h) != 0) return -1;
    if (s >= h) return 0;
    struct rlimit r;
    if (getrlimit(RLIMIT_NOFILE, &r) != 0) return -1;
    r.rlim_cur = h == UINT64_MAX ? RLIM_INFINITY : (rlim_t)h;
    return setrlimit(RLIMIT_NOFILE, &r) == 0 ? 0 : -1;
}
// This boot's UUID — Linux's `boot_id`, macOS's `kern.bootsessionuuid` — which no clock change moves.
static inline int32_t kama__boot_uuid(uint8_t out[16]) {
    char text[64]; size_t n = 0;
#if defined(__linux__)
    const int fd = open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const long r = read(fd, text, sizeof text - 1); close(fd);
    if (r <= 0) { errno = EIO; return -1; }
    n = (size_t)r;
#elif defined(__APPLE__)
    size_t len = sizeof text;
    if (sysctlbyname("kern.bootsessionuuid", text, &len, NULL, 0) != 0) return -1;
    n = len;
#else
    (void)text; errno = ENOSYS; return -1;
#endif
    int k = 0, hi = -1;
    for (size_t i = 0; i < n && k < 16; ++i) {
        const char c = text[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) continue;   // the dashes, and the trailing newline
        if (hi < 0) hi = v; else { out[k++] = (uint8_t)((hi << 4) | v); hi = -1; }
    }
    if (k != 16) { errno = EIO; return -1; }
    return 0;
}
// A process's start as its kernel recorded it: Linux's `/proc/<pid>/stat` field 22 (clock ticks since boot, read
// after the LAST `)` — the command name may hold spaces and parentheses), macOS's `p_starttime` (microseconds since
// the epoch, set at fork). 1 found, 0 no such process, -1 on error.
static inline int32_t kama__proc_start_raw(int32_t pid, uint64_t* out) {
    if (pid <= 0) { errno = EINVAL; return -1; }
#if defined(__linux__)
    char path[32] = "/proc/"; size_t at = 6; char digits[12]; int nd = 0;
    for (uint32_t v = (uint32_t)pid; v; v /= 10) digits[nd++] = (char)('0' + v % 10);
    while (nd) path[at++] = digits[--nd];
    memcpy(path + at, "/stat", 6);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    char buf[1024]; const long r = read(fd, buf, sizeof buf - 1); close(fd);
    if (r <= 0) { errno = EIO; return -1; }
    buf[r] = 0;
    const char* q = strrchr(buf, ')');
    if (!q) { errno = EIO; return -1; }
    ++q; int f = 3;
    while (*q == ' ') ++q;
    while (*q && f < 22) { while (*q && *q != ' ') ++q; while (*q == ' ') ++q; ++f; }
    if (f != 22 || *q < '0' || *q > '9') { errno = EIO; return -1; }
    uint64_t v = 0;
    while (*q >= '0' && *q <= '9') v = v * 10 + (uint64_t)(*q++ - '0');
    *out = v;
    return 1;
#elif defined(__APPLE__)
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    struct kinfo_proc kp; size_t len = sizeof kp;
    memset(&kp, 0, sizeof kp);
    if (sysctl(mib, 4, &kp, &len, NULL, 0) != 0) return -1;
    if (len == 0) return 0;
    *out = (uint64_t)kp.kp_proc.p_starttime.tv_sec * 1000000ull + (uint64_t)kp.kp_proc.p_starttime.tv_usec;
    return 1;
#else
    (void)out; errno = ENOSYS; return -1;
#endif
}
// The stamp: this boot's UUID and the start as recorded. 1 found, 0 gone, -1 on error.
static inline int32_t kama_proc_stamp(int32_t pid, uint8_t* boot16, uint64_t* start) {
    const int32_t r = kama__proc_start_raw(pid, start);
    if (r != 1) return r;
    return kama__boot_uuid(boot16) == 0 ? 1 : -1;
}
// The boot time from the wall clock — Linux's `/proc/stat` `btime`, macOS's `kern.boottime` — each now less the time
// since boot, recomputed when the clock is set; for display, never for identity.
static inline int32_t kama_boot_time_ns(int64_t* out) {
#if defined(__linux__)
    const int fd = open("/proc/stat", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[8192]; long total = 0, r;
    while (total < (long)sizeof buf - 1 && (r = read(fd, buf + total, sizeof buf - 1 - (size_t)total)) > 0) total += r;
    close(fd);
    buf[total > 0 ? total : 0] = 0;
    const char* p = strstr(buf, "\nbtime ");
    if (!p) { errno = EIO; return -1; }
    p += 7;
    int64_t s = 0;
    while (*p >= '0' && *p <= '9') s = s * 10 + (*p++ - '0');
    *out = s * 1000000000ll;
    return 0;
#elif defined(__APPLE__)
    int mib[2] = { CTL_KERN, KERN_BOOTTIME };
    struct timeval tv; size_t len = sizeof tv;
    if (sysctl(mib, 2, &tv, &len, NULL, 0) != 0) return -1;
    *out = (int64_t)tv.tv_sec * 1000000000ll + (int64_t)tv.tv_usec * 1000ll;
    return 0;
#else
    (void)out; errno = ENOSYS; return -1;
#endif
}
static inline int32_t kama_proc_started_ns(int32_t pid, int64_t* out) {
    uint64_t raw = 0; const int32_t r = kama__proc_start_raw(pid, &raw);
    if (r != 1) return r;
#if defined(__linux__)
    int64_t boot = 0; if (kama_boot_time_ns(&boot) != 0) return -1;
    unsigned long hz = getauxval(AT_CLKTCK); if (hz == 0) hz = 100;
    *out = boot + (int64_t)(raw / hz) * 1000000000ll + (int64_t)(raw % hz) * (1000000000ll / (int64_t)hz);
#else
    *out = (int64_t)raw * 1000ll;
#endif
    return 1;
}

// ---- descriptors (std::io::Descriptor) and passing them to another process (SCM_RIGHTS) -----------------------
// A POSIX descriptor is one small integer whatever it names, so `kind` only matters on Windows.
static inline int32_t kama_desc_close(ptrdiff_t h, int32_t kind) { (void)kind; return (int32_t)close((int)h); }
static inline int32_t kama_desc_is_socket(ptrdiff_t h, int32_t kind) {
    (void)kind; struct stat st;
    return fstat((int)h, &st) == 0 && S_ISSOCK(st.st_mode);
}
static inline int32_t kama_desc_kind_fits(int32_t kind, int32_t socket) { (void)kind; (void)socket; return 1; }
static inline ptrdiff_t kama_desc_dup(ptrdiff_t h, int32_t kind) {   // close-on-exec, like every descriptor kama makes
    (void)kind;
    return (ptrdiff_t)fcntl((int)h, F_DUPFD_CLOEXEC, 0);
}
#define KAMA__FD_MAX 253   // Linux's SCM_MAX_FD — the most one message carries
// Descriptors ride with at least one byte of data (a stream carries ancillary data only alongside some).
static inline ptrdiff_t kama_send_fds(ptrdiff_t sock, const uint8_t* buf, size_t n, const ptrdiff_t* hs, const int32_t* kinds, size_t count,
                                      void* io, int32_t mode, uint64_t by) {
    (void)kinds; (void)io; (void)by;                              // one sendmsg: the kama side's retry waits
    if (count == 0 || count > KAMA__FD_MAX || n == 0) { errno = EINVAL; return -1; }
    struct iovec iov; iov.iov_base = (void*)(uintptr_t)buf; iov.iov_len = n;
    union { struct cmsghdr align; char b[CMSG_SPACE(sizeof(int) * KAMA__FD_MAX)]; } cb;
    memset(&cb, 0, sizeof cb);
    struct msghdr m; memset(&m, 0, sizeof m);
    m.msg_iov = &iov; m.msg_iovlen = 1;
    m.msg_control = cb.b; m.msg_controllen = (socklen_t)CMSG_SPACE(sizeof(int) * count);
    struct cmsghdr* c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = (socklen_t)CMSG_LEN(sizeof(int) * count);
    for (size_t i = 0; i < count; ++i) { int fd = (int)hs[i]; memcpy(CMSG_DATA(c) + i * sizeof(int), &fd, sizeof fd); }
    return (ptrdiff_t)sendmsg((int)sock, &m, KAMA__SEND_FLAGS | KAMA__NET_DONTWAIT(mode));
}
// Up to n bytes and up to `cap` descriptors. Every received descriptor is close-on-exec — atomically where
// MSG_CMSG_CLOEXEC exists (Linux); elsewhere (macOS) they arrive unmarked and are marked at once, under the fork
// gate so no fork in another isolate can land in that instant (KR-174). A truncated control message (more
// descriptors than room, or than the kernel kept) closes every one that did arrive and fails with EMSGSIZE:
// nothing half-received is handed on, and nothing leaks.
#if defined(MSG_CMSG_CLOEXEC)
#define KAMA__RECV_CLOEXEC MSG_CMSG_CLOEXEC
#else
#define KAMA__RECV_CLOEXEC 0
#endif
static inline ptrdiff_t kama_recv_fds(ptrdiff_t sock, uint8_t* buf, size_t n, ptrdiff_t* hs, int32_t* kinds, size_t cap, size_t* count,
                                      void* io, int32_t mode, uint64_t by) {
    (void)io; (void)by;                                           // one recvmsg: the kama side's retry waits
    *count = 0;
    struct iovec iov; iov.iov_base = buf; iov.iov_len = n;
    union { struct cmsghdr align; char b[CMSG_SPACE(sizeof(int) * KAMA__FD_MAX)]; } cb;
    struct msghdr m; memset(&m, 0, sizeof m);
    m.msg_iov = &iov; m.msg_iovlen = 1; m.msg_control = cb.b; m.msg_controllen = (socklen_t)sizeof cb.b;
    if (!KAMA__RECV_CLOEXEC) kama__cloexec_enter();
    ptrdiff_t r = (ptrdiff_t)recvmsg((int)sock, &m, KAMA__RECV_CLOEXEC | KAMA__NET_DONTWAIT(mode));
    size_t got = 0; int over = 0;
    if (r >= 0) {
        for (struct cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
            size_t k = ((size_t)c->cmsg_len - (size_t)CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < k; ++i) {
                int fd; memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
                if (!KAMA__RECV_CLOEXEC) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
                if (got < cap) { hs[got] = fd; kinds[got] = 0; ++got; } else { (void)close(fd); over = 1; }
            }
        }
    }
    if (!KAMA__RECV_CLOEXEC) { int e = errno; kama__cloexec_leave(); errno = e; }
    if (r < 0) return -1;
    if ((m.msg_flags & MSG_CTRUNC) || over) {
        for (size_t i = 0; i < got; ++i) (void)close((int)hs[i]);
        errno = EMSGSIZE; return -1;
    }
    *count = got;
    return r;
}
static inline uint32_t kama_getgid(void) { return (uint32_t)getgid(); }
// The account name of a uid (`group` 0) or gid (`group` 1), or a uid's home directory (`group` 2): its length,
// with up to `cap` bytes of it copied into out (the caller asks again with room when it is longer), or -1 with
// ENOENT when no account has that id (or, for a home directory, records none).
static inline ptrdiff_t kama_id_name(int32_t group, uint32_t id, uint8_t* out, size_t cap) {
    for (size_t sz = 4096; ; sz *= 4) {                     // through the allocation funnel, like every heap block
        char* buf = (char*)kama_alloc(sz, sizeof(void*));
        if (!buf) { errno = ENOMEM; return -1; }
        const char* name = NULL; int e;
        if (group != 1) { struct passwd pw, *r = NULL; e = getpwuid_r((uid_t)id, &pw, buf, sz, &r);
                          if (!e && r) name = group == 2 ? (pw.pw_dir && *pw.pw_dir ? pw.pw_dir : NULL) : pw.pw_name; }
        else        { struct group  gr, *r = NULL; e = getgrgid_r((gid_t)id, &gr, buf, sz, &r); if (!e && r) name = gr.gr_name; }
        if (e == ERANGE && sz < ((size_t)1 << 22)) { kama_free(buf, sz, sizeof(void*)); continue; }
        if (!name) { kama_free(buf, sz, sizeof(void*)); errno = e ? e : ENOENT; return -1; }
        size_t n = strlen(name);
        memcpy(out, name, n < cap ? n : cap);
        kama_free(buf, sz, sizeof(void*));
        return (ptrdiff_t)n;
    }
}

// ---- UDP datagrams ---------------------------------------------------------
static inline ptrdiff_t kama_socket_udp(int32_t family) { return kama__socket(family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM); }

// See the Winsock twin: the native handle, and errno on failure (already set here — a connect's included: POSIX
// itself says EINPROGRESS for one in flight and ENOENT for a Unix path with nothing at it).
typedef int kama__sock;
static inline int32_t kama__sock_fail(void) { return -1; }
static inline int32_t kama__connect_fail(const uint8_t* path, size_t n) { (void)path; (void)n; return -1; }
static inline int32_t kama__bind_fail(void) { return -1; }

// ---- socket options ----------------------------------------------------------
static inline int32_t kama_set_nonblocking(ptrdiff_t fd, int32_t on) {
    int fl = fcntl((int)fd, F_GETFL, 0);
    if (fl < 0) return -1;
    if (on) fl |= O_NONBLOCK; else fl &= ~O_NONBLOCK;
    return (int32_t)fcntl((int)fd, F_SETFL, fl);
}
static inline int32_t kama_set_broadcast(ptrdiff_t fd, int32_t on) {
    int v = on ? 1 : 0; return (int32_t)setsockopt((int)fd, SOL_SOCKET, SO_BROADCAST, &v, (socklen_t)sizeof v);
}
static inline int32_t kama_set_nodelay(ptrdiff_t fd, int32_t on) {
    int v = on ? 1 : 0; return (int32_t)setsockopt((int)fd, IPPROTO_TCP, TCP_NODELAY, &v, (socklen_t)sizeof v);
}
// Resolve a non-blocking connect after the socket reports writable: 0 = connected; -1 with errno set to the
// pending/failed cause (SO_ERROR). Used by TcpStream.checkConnected().
static inline int32_t kama_socket_error(ptrdiff_t fd) {
    int soerr = 0; socklen_t l = (socklen_t)sizeof soerr;
    if (getsockopt((int)fd, SOL_SOCKET, SO_ERROR, &soerr, &l) != 0) return -1;   // errno already set
    if (soerr != 0) { errno = soerr; return -1; }
    return 0;
}

#endif  // !_WIN32

// ---- readiness poller (std::net::Poller, KR-230) ----------------------------------------------------------------
// One interface over each OS's own mechanism, chosen here at compile time: AFD polling over an I/O completion port
// on Windows, epoll on Linux, kqueue on macOS and FreeBSD, and poll(2) on any other POSIX target (emscripten
// included, where no fixture runs it). Level-triggered on every backend: a descriptor still ready is reported again
// by the next wait.
//   interest bits  1 = read, 2 = write
//   ready bits     1 = readable — hangup and error included, so the read that follows sees EOF or the error
//                  2 = writable — on a connecting socket, the connect resolved (a failed one included)
// Every backend reports a descriptor at most once per wait. kqueue reports reading and writing as two events, so
// its backend merges them: code tested on Linux must not meet a second event for a connection it already closed.
//
// The ready list (std::net::Events) is the OS's own array, which the wait fills, beside the decoded (token, bits)
// pairs kama reads. Both are sized once, by `Events.withCapacity`, so a wait allocates nothing.
typedef struct kama__poll_ev { uint64_t token; int32_t bits; } kama__poll_ev;
typedef struct kama__poll_events { int kama_cap; void* os; kama__poll_ev* out; } kama__poll_events;

// A waker (std::concurrent::Waker, KR-201): a wake source registered with one Poller, which another isolate triggers
// to end that Poller's wait. The wait reports it as an event carrying the token it was made with. It is shared and
// reference-counted: the Poller holds one reference and every Waker handle another, so a handle that outlives its
// Poller wakes nothing and frees nothing early. Each backend owns its own OS object, duplicated where the Poller's
// could close under it:
//   epoll    an eventfd in the epoll set
//   kqueue   EVFILT_USER on a duplicate of the kqueue descriptor (no descriptor of its own)
//   AFD      a packet posted to a duplicate of the completion port's handle
//   poll(2)  a pipe
// A wake is COALESCED: `pending` says one is on its way, so only the clear-to-set transition makes a system call.
// The wait that reports it DRAINS the counter first and clears the flag after (an eventfd and a pipe count their
// signals; a packet and EVFILT_USER have nothing to drain). Through 0.9.911 it cleared first: a wake landing between
// the clear and the drain set the flag and wrote a signal the drain then swallowed, so the flag stayed set with
// nothing pending and every later wake coalesced into it — a scheduler on Linux slept for good with work queued.
// Drained first, a wake that sees the flag still set has published its work before the clear, and the scheduler's
// next turn, after the clear, finds it.
typedef struct kama__waker {
    const kama_waker_ops* ops;      // first, so kama_channel.h can trigger it (kama_runtime.h)
    int32_t refs;
    int32_t pending;
    uint64_t token;
    void* home;                     // while a fiber is parked in the Poller's wait, its scheduler: see kama__wakers
    int32_t here;                   // woken by another fiber of that scheduler, with no signal: the wait takes it
    struct kama__wakers* of;        // the Poller's; read only where `home` says the Poller waits on this thread
#if defined(_WIN32)
    HANDLE port;
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
    int efd;
#elif defined(__APPLE__) || defined(__FreeBSD__)
    int kq;
#else
    int rd, wr;
#endif
} kama__waker;
// The Poller's own references, one per waker it made (usually one), and what a fiber's wait keeps (kama__poller_wait_parked).
//
// A WAKE ON THE SAME THREAD asks the kernel nothing. While a fiber is parked in this Poller's wait, each waker's `home` is
// its scheduler, and a `wake` from another fiber of that scheduler marks the waker and readies the parked fiber, as a
// channel's send does. Any other wake sees another scheduler or none there, touches nothing else, and sends the signal. A mark
// never outlives the wait it ended: one that cannot be reported from it is sent as a signal then.
typedef struct kama__wakers {
    kama__waker** v; int n, cap;
    int32_t quiet;                  // the last look at the kernel found nothing, and nothing was added or reported since
    int32_t marks;                  // how many wakers are marked `here`
    void* io;                       // the parked wait's registration with its scheduler
} kama__wakers;
static inline int kama__wakers_push(kama__wakers* ws, kama__waker* w) {
    if (ws->n == ws->cap) {
        int nc = ws->cap ? ws->cap * 2 : 4;
        kama__waker** nv = (kama__waker**)kama_alloc((size_t)nc * sizeof *nv, _Alignof(kama__waker*));
        if (!nv) { errno = ENOMEM; return -1; }
        if (ws->n) kama_copy(nv, ws->v, (size_t)ws->n * sizeof *nv);
        if (ws->v) kama_free(ws->v, (size_t)ws->cap * sizeof *nv, _Alignof(kama__waker*));
        ws->v = nv; ws->cap = nc;
    }
    w->of = ws;
    ws->v[ws->n++] = w;
    return 0;
}
static inline void kama__waker_release(void* wp);
static inline void kama__wakers_drop(kama__wakers* ws) {
    for (int i = 0; i < ws->n; i++) kama__waker_release(ws->v[i]);
    if (ws->v) kama_free(ws->v, (size_t)ws->cap * sizeof *ws->v, _Alignof(kama__waker*));
    ws->v = NULL; ws->n = ws->cap = 0;
}
static inline const kama_waker_ops* kama__waker_ops(void);
static inline kama__waker* kama__waker_new(uint64_t token) {
    kama__waker* w = (kama__waker*)kama_alloc(sizeof *w, _Alignof(kama__waker));
    if (!w) { errno = ENOMEM; return NULL; }
    memset(w, 0, sizeof *w);
    w->ops = kama__waker_ops(); w->refs = 2; w->pending = 0; w->token = token;   // the Poller's and the handle's
    return w;
}
// The wait saw this waker's event, and the backend has drained it: clear (see above — draining after would lose one).
// An exchange, not a store: the program looks at its work next, and a wake that found the flag still set sent nothing. The
// exchange reads that wake's write, so the look sees what was published before it. After a store, an `Acquire` load on ARM may
// run first: 18,131 lost in 8.2 billion tries on an M6, and none in 7.6 billion this way (through 0.9.1526).
static inline void kama__waker_seen(kama__waker* w) { (void)__atomic_exchange_n(&w->pending, 0, __ATOMIC_SEQ_CST); }

#include "kama_time.h"   // kama_now_mono_ns: a timed wait and a socket's deadline count on the clock `Instant` reads

#if defined(_WIN32)
// AFD polling over an I/O completion port (KR-230): readiness, as epoll and kqueue give it, with no FD_SETSIZE ceiling
// and a wait that costs what is ready. mio (tokio's), wepoll and Java's Windows selector since JDK 17 use the same
// technique; this is kama's own code over the interface, and none of theirs. afd.sys, the driver under Winsock, takes
// IOCTL_AFD_POLL on a handle to \Device\Afd naming one socket's base handle and the events wanted, and completes it on
// the port once one holds. A poll is one-shot, so level-triggered means arming each socket again after its event is
// reported (at the next wait, which is when a still-ready socket completes at once).
//
// While a poll is in flight the kernel owns its IO_STATUS_BLOCK and poll record, so a socket's state is freed only
// once its completion has arrived: `remove` cancels and marks it, and the wait frees it. One completion port per
// Poller; the same port will carry overlapped I/O's completions too (KR-229's TransmitFile, KR-3's scheduler). An AFD
// handle serves at most 32 sockets, wepoll's and mio's figure. ntdll's four entry points are looked up at `create`
// (ntdll is mapped into every process), so no import library is needed and no declaration here can collide with a
// program's own <winternl.h>. The NT types they share with std::fs::Root's opens are declared with those, above.
#define KAMA__STATUS_PENDING   ((kama__ntstatus)0x00000103L)
#define KAMA__STATUS_CANCELLED ((kama__ntstatus)0xC0000120L)
#define KAMA__IOCTL_AFD_POLL   0x00012024UL
// AFD's event bits, the same in its requests and its answers.
#define KAMA__AFD_RECEIVE      0x0001UL
#define KAMA__AFD_SEND         0x0004UL
#define KAMA__AFD_DISCONNECT   0x0008UL
#define KAMA__AFD_ABORT        0x0010UL
#define KAMA__AFD_LOCAL_CLOSE  0x0020UL
#define KAMA__AFD_ACCEPT       0x0080UL
#define KAMA__AFD_CONNECT_FAIL 0x0100UL
// WSAIoctl codes for a socket's base handle: SIO_BASE_HANDLE, then the three an LSP that intercepts it leaves
// answering (mswsock.h spells them; kama's names keep this header from redefining the SDK's).
#define KAMA__SIO_BASE_HANDLE        0x48000022UL
#define KAMA__SIO_BSP_HANDLE_SELECT  0x4800001CUL
#define KAMA__SIO_BSP_HANDLE_POLL    0x4800001DUL
#define KAMA__SIO_BSP_HANDLE         0x4800001BUL

typedef struct kama__afd_handle { HANDLE kama_handle; ULONG kama_events; kama__ntstatus kama_status; } kama__afd_handle;
typedef struct kama__afd_poll {
    LARGE_INTEGER kama_timeout; ULONG kama_count; ULONG kama_exclusive; kama__afd_handle kama_handles[1];
} kama__afd_poll;
typedef OVERLAPPED_ENTRY kama__poll_os_ev;   // what a wait fills: std::net::Events' array

typedef kama__ntstatus (NTAPI *kama__NtDeviceIoControlFile)(HANDLE, HANDLE, PVOID, PVOID, kama__iosb*, ULONG, PVOID,
                                                            ULONG, PVOID, ULONG);
typedef kama__ntstatus (NTAPI *kama__NtCancelIoFileEx)(HANDLE, kama__iosb*, kama__iosb*);
// A wait completion packet (KR-3 step 8, C1): queued on a port when a waitable object is signaled. Microsoft Learn
// documents the three and says to reach them through GetProcAddress; Go relies on them on every Windows 10.
typedef kama__ntstatus (NTAPI *kama__NtCreateWaitCompletionPacket)(PHANDLE, ACCESS_MASK, PVOID);
typedef kama__ntstatus (NTAPI *kama__NtAssociateWaitCompletionPacket)(HANDLE, HANDLE, HANDLE, PVOID, PVOID, kama__ntstatus,
                                                                      ULONG_PTR, PBOOLEAN);
typedef kama__ntstatus (NTAPI *kama__NtCancelWaitCompletionPacket)(HANDLE, BOOLEAN);

struct kama__afd_group;
// One watched socket. `iosb` comes first: a completion's lpOverlapped is its address, and so the state's.
typedef struct kama__afd_sock {
    kama__iosb iosb;
    kama__afd_poll poll;
    SOCKET sock;                    // the handle the program added: the table's key
    SOCKET base;                    // the base provider's handle, which AFD polls
    uint64_t token;
    int32_t interest;               // 1 = read, 2 = write
    uint8_t pending;                // a poll is in flight: the kernel owns iosb and poll
    uint8_t cancelling;             // ...and has been asked to stop, to be armed again with what `interest` says now
    uint8_t deleted;                // removed or closed: freed when the poll in flight completes
    uint8_t queued;                 // on the list of sockets to arm at the next wait
    struct kama__afd_sock* next;    // that list, doubly linked: a remove takes one out in O(1)
    struct kama__afd_sock* prev;
    struct kama__afd_group* group;
} kama__afd_sock;
typedef struct kama__afd_group { HANDLE afd; int kama_used; struct kama__afd_group* next; } kama__afd_group;

typedef struct kama__poller {
    HANDLE port;
    kama__afd_group* groups;
    kama__afd_sock** table;         // open addressing on the SOCKET value; NULL is empty
    size_t kama_cap, kama_len;
    kama__afd_sock* queue;          // sockets to arm at the next wait
    size_t inflight;                // polls the kernel still owns (drop waits for each)
    kama__NtCreateFile NtCreateFile;
    kama__NtDeviceIoControlFile NtDeviceIoControlFile;
    kama__NtCancelIoFileEx NtCancelIoFileEx;
    kama__RtlNtStatusToDosError RtlNtStatusToDosError;
    kama__wakers wk;
    // The fiber scheduler's timer (KR-3 step 8, C2): a high-resolution waitable timer whose wait packet ends a wait at
    // a deadline finer than the port's ~15.6 ms tick. Made the first time a scheduler sets one; a `Poller` a program
    // makes never does. `timerOff`: this Windows lacks the calls, and waits stay in milliseconds.
    HANDLE timer, packet;
    uint64_t timerDue;              // the deadline it is set to (kama_now_mono_ns), while `timerArmed`
    int timerArmed, timerFired;
    // Each arm's number, carried as its packet's pointer. std::app's watcher (kama_app.h) takes a packet off the port
    // and posts it back, so a fired packet it held while the timer was set again or stood down comes back late: only
    // the armed number's packet is the timer's.
    uintptr_t timerGen;
    int ntWait;                     // the wait-packet calls: 0 not looked up yet, 1 found, -1 missing (waits in ms)
    kama__NtCreateWaitCompletionPacket NtCreateWaitCompletionPacket;
    kama__NtAssociateWaitCompletionPacket NtAssociateWaitCompletionPacket;
    kama__NtCancelWaitCompletionPacket NtCancelWaitCompletionPacket;
} kama__poller;
// A waker's packet carries this key, the scheduler's timer the next, a wait record's (a fiber parked on a handle) the
// third; AFD's completions carry 0.
#define KAMA__WAKE_KEY ((ULONG_PTR)1)
#define KAMA__TIMER_KEY ((ULONG_PTR)2)
#define KAMA__WAITREC_KEY ((ULONG_PTR)3)
static inline int kama__waker_signal(kama__waker* w) {
    if (PostQueuedCompletionStatus(w->port, 0, KAMA__WAKE_KEY, (LPOVERLAPPED)(void*)w)) return 0;
    kama__os_fail(GetLastError(), ENOMEM); return -1;
}
static inline void kama__waker_close(kama__waker* w) { CloseHandle(w->port); }
static inline void* kama_poller_waker(void* ph, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    kama__waker* w = kama__waker_new(token);
    if (!w) { kama__os_fail(ERROR_NOT_ENOUGH_MEMORY, ENOMEM); return NULL; }
    if (!DuplicateHandle(GetCurrentProcess(), p->port, GetCurrentProcess(), &w->port, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        kama__os_fail(GetLastError(), ENOMEM); kama_free(w, sizeof *w, _Alignof(kama__waker)); return NULL;
    }
    if (kama__wakers_push(&p->wk, w) != 0) {
        CloseHandle(w->port); kama_free(w, sizeof *w, _Alignof(kama__waker));
        kama__os_fail(ERROR_NOT_ENOUGH_MEMORY, ENOMEM); return NULL;
    }
    return w;
}

static inline void kama__afd_ntfail(kama__poller* p, kama__ntstatus st) {
    const DWORD e = p->RtlNtStatusToDosError(st);
    kama__os_fail(e, e == ERROR_INVALID_HANDLE ? EBADF : e == ERROR_NOT_ENOUGH_MEMORY ? ENOMEM : kama__win_path_errno(e));
}

// ---- the table: SOCKET -> state, linear probing, deletion by backward shift (no tombstones) ----
static inline size_t kama__afd_hash(SOCKET s, size_t cap) { uint64_t h = (uint64_t)s * 0x9E3779B97F4A7C15ull; return (size_t)(h >> 32) & (cap - 1); }
static inline kama__afd_sock* kama__afd_find(kama__poller* p, SOCKET s) {
    if (!p->kama_cap) return NULL;
    for (size_t i = kama__afd_hash(s, p->kama_cap); p->table[i]; i = (i + 1) & (p->kama_cap - 1))
        if (p->table[i]->sock == s) return p->table[i];
    return NULL;
}
static inline int kama__afd_insert(kama__poller* p, kama__afd_sock* st) {
    if ((p->kama_len + 1) * 2 > p->kama_cap) {           // at most half full
        size_t nc = p->kama_cap ? p->kama_cap * 2 : 64;
        kama__afd_sock** nt = (kama__afd_sock**)kama_alloc(nc * sizeof *nt, _Alignof(kama__afd_sock*));
        if (!nt) { kama__os_fail(ERROR_NOT_ENOUGH_MEMORY, ENOMEM); return -1; }
        memset(nt, 0, nc * sizeof *nt);
        for (size_t i = 0; i < p->kama_cap; i++) if (p->table[i]) {
            size_t j = kama__afd_hash(p->table[i]->sock, nc);
            while (nt[j]) j = (j + 1) & (nc - 1);
            nt[j] = p->table[i];
        }
        if (p->table) kama_free(p->table, p->kama_cap * sizeof *p->table, _Alignof(kama__afd_sock*));
        p->table = nt; p->kama_cap = nc;
    }
    size_t i = kama__afd_hash(st->sock, p->kama_cap);
    while (p->table[i]) i = (i + 1) & (p->kama_cap - 1);
    p->table[i] = st; p->kama_len++;
    return 0;
}
static inline void kama__afd_unlink(kama__poller* p, kama__afd_sock* st) {
    size_t m = p->kama_cap - 1, i = kama__afd_hash(st->sock, p->kama_cap);
    while (p->table[i] != st) i = (i + 1) & m;
    p->table[i] = NULL; p->kama_len--;
    for (size_t j = (i + 1) & m; p->table[j]; j = (j + 1) & m) {   // pull later members of the run back over the gap
        size_t home = kama__afd_hash(p->table[j]->sock, p->kama_cap);
        if (((j - home) & m) >= ((j - i) & m)) { p->table[i] = p->table[j]; p->table[j] = NULL; i = j; }
    }
}

// ---- groups: an AFD handle, opened on demand, associated with the port ----
static inline kama__afd_group* kama__afd_group_for(kama__poller* p) {
    for (kama__afd_group* g = p->groups; g; g = g->next) if (g->kama_used < 32) return g;
    static const WCHAR name[] = L"\\Device\\Afd\\Kama";
    kama__ustr us = { (USHORT)(sizeof name - sizeof(WCHAR)), (USHORT)sizeof name, (PWSTR)name };
    kama__objattr oa = { sizeof oa, NULL, &us, 0, NULL, NULL };
    kama__iosb io;
    HANDLE h = INVALID_HANDLE_VALUE;
    const kama__ntstatus st = p->NtCreateFile(&h, SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                              1 /* FILE_OPEN */, 0, NULL, 0);
    if (st != 0) { kama__afd_ntfail(p, st); return NULL; }
    if (CreateIoCompletionPort(h, p->port, 0, 0) == NULL
        || !SetFileCompletionNotificationModes(h, FILE_SKIP_SET_EVENT_ON_HANDLE)) {
        kama__os_fail(GetLastError(), EINVAL); CloseHandle(h); return NULL;
    }
    kama__afd_group* g = (kama__afd_group*)kama_alloc(sizeof *g, _Alignof(kama__afd_group));
    if (!g) { CloseHandle(h); kama__os_fail(ERROR_NOT_ENOUGH_MEMORY, ENOMEM); return NULL; }
    g->afd = h; g->kama_used = 0; g->next = p->groups; p->groups = g;
    return g;
}

static inline void kama__afd_free_sock(kama__poller* p, kama__afd_sock* st) {
    (void)p;
    st->group->kama_used--;
    kama_free(st, sizeof *st, _Alignof(kama__afd_sock));
}
static inline void kama__afd_enqueue(kama__poller* p, kama__afd_sock* st) {
    if (st->queued) return;
    st->queued = 1; st->prev = NULL; st->next = p->queue;
    if (p->queue) p->queue->prev = st;
    p->queue = st;
}
static inline void kama__afd_dequeue(kama__poller* p, kama__afd_sock* st) {
    if (!st->queued) return;
    if (st->prev) st->prev->next = st->next; else p->queue = st->next;
    if (st->next) st->next->prev = st->prev;
    st->queued = 0; st->next = st->prev = NULL;
}
// Ask the kernel to stop a poll in flight. Its completion still arrives (STATUS_CANCELLED, or what it found first).
static inline void kama__afd_cancel(kama__poller* p, kama__afd_sock* st) {
    if (!st->pending || st->cancelling) return;
    kama__iosb ci;
    (void)p->NtCancelIoFileEx(st->group->afd, &st->iosb, &ci);   // NOT_FOUND: it completed already; same answer
    st->cancelling = 1;
}

static inline void* kama_poller_create(void) {
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    if (!nt) { kama__os_fail(GetLastError(), ENOSYS); return NULL; }
    kama__poller* p = (kama__poller*)kama_alloc(sizeof *p, _Alignof(kama__poller));
    if (!p) { kama__os_fail(ERROR_NOT_ENOUGH_MEMORY, ENOMEM); return NULL; }
    memset(p, 0, sizeof *p);
    p->NtCreateFile = (kama__NtCreateFile)(void*)GetProcAddress(nt, "NtCreateFile");
    p->NtDeviceIoControlFile = (kama__NtDeviceIoControlFile)(void*)GetProcAddress(nt, "NtDeviceIoControlFile");
    p->NtCancelIoFileEx = (kama__NtCancelIoFileEx)(void*)GetProcAddress(nt, "NtCancelIoFileEx");
    p->RtlNtStatusToDosError = (kama__RtlNtStatusToDosError)(void*)GetProcAddress(nt, "RtlNtStatusToDosError");
    if (!p->NtCreateFile || !p->NtDeviceIoControlFile || !p->NtCancelIoFileEx || !p->RtlNtStatusToDosError) {
        kama__os_fail(ERROR_PROC_NOT_FOUND, ENOSYS); kama_free(p, sizeof *p, _Alignof(kama__poller)); return NULL;
    }
    p->port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
    if (!p->port) { kama__os_fail(GetLastError(), ENOMEM); kama_free(p, sizeof *p, _Alignof(kama__poller)); return NULL; }
    return p;
}

// Set the scheduler's timer so the next wait ends at `due` (kama_now_mono_ns), re-arming only when the deadline moved
// (0.96 µs measured, paid only then). Go's design (cf52e70, 2024): one high-resolution timer and one wait packet per
// scheduler, made once; when the earliest deadline changes, cancel both, set the timer and associate the packet with
// the port. The wait keeps its own milliseconds as well, as Go's does, so it ends then if no packet came; where the
// calls are missing, or one refuses, nothing is set and those milliseconds end it, as before step 8.
// The three wait-packet calls, looked up once per Poller: 1 when this Windows has them.
static inline int kama__poller_ntWait(kama__poller* p) {
    if (!p->ntWait) {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        p->NtCreateWaitCompletionPacket = nt ? (kama__NtCreateWaitCompletionPacket)(void*)GetProcAddress(nt, "NtCreateWaitCompletionPacket") : NULL;
        p->NtAssociateWaitCompletionPacket = nt ? (kama__NtAssociateWaitCompletionPacket)(void*)GetProcAddress(nt, "NtAssociateWaitCompletionPacket") : NULL;
        p->NtCancelWaitCompletionPacket = nt ? (kama__NtCancelWaitCompletionPacket)(void*)GetProcAddress(nt, "NtCancelWaitCompletionPacket") : NULL;
        p->ntWait = p->NtCreateWaitCompletionPacket && p->NtAssociateWaitCompletionPacket && p->NtCancelWaitCompletionPacket ? 1 : -1;
    }
    return p->ntWait == 1;
}
static inline void kama__poller_timerAt(void* ph, uint64_t due) {
    kama__poller* p = (kama__poller*)ph;
    if (!p->timer) {
        if (!kama__poller_ntWait(p)) return;
        HANDLE t = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        HANDLE pk = NULL;
        if (!t || p->NtCreateWaitCompletionPacket(&pk, GENERIC_ALL, NULL) != 0) {
            if (t) CloseHandle(t);
            p->ntWait = -1;                         // no timer: every later wait stays in milliseconds
            return;
        }
        p->timer = t; p->packet = pk;
    }
    if (p->timerArmed) {
        if (p->timerDue == due) return;
        // TRUE: a packet already queued on the port goes too. Go's arm acts on the answer, and none is needed here:
        // SUCCESS and CANCELLED leave the packet free, and PENDING (a packet on its way to the port) makes the
        // association below refuse it, STATUS_INVALID_PARAMETER_1, while that stale packet arrives and `timerGen` drops
        // it, so this one wait ends on its milliseconds, as Go's does. All measured (KR-646), as is that a timer
        // already signaled at the association still delivers its packet, as C1 found for a child's handle.
        p->NtCancelWaitCompletionPacket(p->packet, TRUE);
        CancelWaitableTimer(p->timer);
        p->timerArmed = 0;
    }
    const uint64_t now = kama_now_mono_ns();
    LARGE_INTEGER at; at.QuadPart = -(LONGLONG)(due > now ? (due - now + 99) / 100 : 1);   // relative, 100 ns units, never early
    BOOLEAN already = 0;
    p->timerGen++;
    if (!SetWaitableTimer(p->timer, &at, 0, NULL, NULL, FALSE)
        || p->NtAssociateWaitCompletionPacket(p->packet, p->port, p->timer, (PVOID)KAMA__TIMER_KEY, (PVOID)p->timerGen,
                                              0, 0, &already) != 0)
        return;
    p->timerArmed = 1; p->timerDue = due;
}
// No deadline left: the timer stands down, so its packet cannot end a wait that has none.
static inline void kama__poller_timerClear(void* ph) {
    kama__poller* p = (kama__poller*)ph;
    if (!p->timerArmed) return;
    p->NtCancelWaitCompletionPacket(p->packet, TRUE);
    CancelWaitableTimer(p->timer);
    p->timerArmed = 0;
}
// A WAIT RECORD (KR-3 step 8, C1 and C3): tie the waitable handle `h` to this Poller's port, so that once it is signaled
// a wait reports `token` with bits 1, once — a child's process handle, an event. `*packet` is the waiting fiber's own,
// made here the first time and kept, since a reported packet may be associated again: C3's cost of a pend (0.6 µs) is
// a kept packet's (bench/winio/complete.c). A handle signaled already still delivers its packet (the association
// answers `AlreadySignaled`, measured). 0, or -1 where the calls are missing.
static inline int kama__poller_waitOn(void* ph, HANDLE h, uint64_t token, HANDLE* packet) {
    kama__poller* p = (kama__poller*)ph;
    if (!kama__poller_ntWait(p)) return -1;
    if (!*packet && p->NtCreateWaitCompletionPacket(packet, GENERIC_ALL, NULL) != 0) { *packet = NULL; return -1; }
    BOOLEAN already = 0;
    return p->NtAssociateWaitCompletionPacket(*packet, p->port, h, (PVOID)KAMA__WAITREC_KEY, (PVOID)(uintptr_t)token,
                                              0, 0, &already) == 0 ? 0 : -1;
}
// ...and cancel one before it is reported: 1 when no report will come. Measured: a cancel answers STATUS_SUCCESS for a
// packet whose handle is not signaled AND for one already queued on the port, which it removes (nothing came after it
// in 200 ms); STATUS_CANCELLED for one a wait already took off the port. Either way the packet may be associated again.
// The caller cancels only a packet not yet reported, and this thread reports what its own wait takes before the fiber
// runs again, so a packet taken off the port and unreported is in std::app's watcher (kama_app.h), which posts it
// back: its report is still to come, and the caller waits for it.
static inline int kama__poller_waitCancel(void* ph, HANDLE packet) {
    return ((kama__poller*)ph)->NtCancelWaitCompletionPacket(packet, TRUE) == 0;
}

// The socket AFD polls is the base provider's: a layered provider (an LSP) may stand between it and the handle the
// program holds. SIO_BASE_HANDLE names it; an LSP that intercepts that still answers one of the other three.
static inline SOCKET kama__afd_base(SOCKET s) {
    static const DWORD codes[4] = { KAMA__SIO_BASE_HANDLE, KAMA__SIO_BSP_HANDLE_POLL, KAMA__SIO_BSP_HANDLE_SELECT, KAMA__SIO_BSP_HANDLE };
    for (int i = 0; i < 4; i++) {
        SOCKET b = INVALID_SOCKET; DWORD n = 0;
        if (WSAIoctl(s, codes[i], NULL, 0, &b, sizeof b, &n, NULL, NULL) != SOCKET_ERROR && b != INVALID_SOCKET) return b;
        if (i == 0 && WSAGetLastError() == WSAENOTSOCK) break;
    }
    return INVALID_SOCKET;
}

static inline int32_t kama_poller_add(void* ph, ptrdiff_t fd, int32_t interest, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    const SOCKET s = (SOCKET)fd;
    const SOCKET base = kama__afd_base(s);
    if (base == INVALID_SOCKET) { kama__capture_wsa(); return -1; }   // not a socket: WSAENOTSOCK
    kama__afd_sock* st = kama__afd_find(p, s);
    if (st && st->base != base) {
        // The handle value came back for another socket: the one added under it closed without `remove`, and its
        // poll's LOCAL_CLOSE is not in yet. Retire the old state (its completion frees it) and start afresh.
        kama__afd_unlink(p, st); kama__afd_dequeue(p, st);
        if (st->pending) { st->deleted = 1; kama__afd_cancel(p, st); } else kama__afd_free_sock(p, st);
        st = NULL;
    }
    if (st) {
        // Re-adding: a new interest and token, armed afresh. The poll in flight is ALWAYS cancelled, not only when
        // the interest changed: with no layered provider a socket's base handle IS its handle, so a socket that
        // closed without `remove` and whose handle value came straight back looks the same here, and its old
        // poll's LOCAL_CLOSE would otherwise retire the new socket's state. A cancelled poll's completion re-arms.
        st->token = token; st->interest = interest;
        if (st->pending) kama__afd_cancel(p, st); else kama__afd_enqueue(p, st);
        return 0;
    }
    kama__afd_group* g = kama__afd_group_for(p);
    if (!g) return -1;
    st = (kama__afd_sock*)kama_alloc(sizeof *st, _Alignof(kama__afd_sock));
    if (!st) { kama__os_fail(ERROR_NOT_ENOUGH_MEMORY, ENOMEM); return -1; }
    memset(st, 0, sizeof *st);
    st->sock = s; st->base = base; st->token = token; st->interest = interest; st->group = g;
    if (kama__afd_insert(p, st) != 0) { kama_free(st, sizeof *st, _Alignof(kama__afd_sock)); return -1; }
    g->kama_used++;
    kama__afd_enqueue(p, st);
    return 0;
}

static inline int32_t kama_poller_remove(void* ph, ptrdiff_t fd) {
    kama__poller* p = (kama__poller*)ph;
    kama__afd_sock* st = kama__afd_find(p, (SOCKET)fd);
    if (!st) { kama__os_fail(ERROR_NOT_FOUND, ENOENT); return -1; }
    kama__afd_unlink(p, st); kama__afd_dequeue(p, st);
    if (st->pending) { st->deleted = 1; kama__afd_cancel(p, st); } else kama__afd_free_sock(p, st);
    return 0;
}

// Arm one socket: a poll for what it wants, plus what AFD always reports. 0, or -1 when the socket is gone (then
// the state is retired) or the request failed some other way (errno set).
static inline int kama__afd_arm(kama__poller* p, kama__afd_sock* st) {
    ULONG ev = KAMA__AFD_ABORT | KAMA__AFD_CONNECT_FAIL | KAMA__AFD_LOCAL_CLOSE;
    if (st->interest & 1) ev |= KAMA__AFD_RECEIVE | KAMA__AFD_ACCEPT | KAMA__AFD_DISCONNECT;
    if (st->interest & 2) ev |= KAMA__AFD_SEND;
    st->poll.kama_timeout.QuadPart = INT64_MAX;
    st->poll.kama_count = 1;
    st->poll.kama_exclusive = FALSE;
    st->poll.kama_handles[0].kama_handle = (HANDLE)st->base;
    st->poll.kama_handles[0].kama_events = ev;
    st->poll.kama_handles[0].kama_status = 0;
    st->iosb.kama_u.kama_status = KAMA__STATUS_PENDING;
    const kama__ntstatus r = p->NtDeviceIoControlFile(st->group->afd, NULL, NULL, &st->iosb, &st->iosb,
                                                      KAMA__IOCTL_AFD_POLL, &st->poll, sizeof st->poll,
                                                      &st->poll, sizeof st->poll);
    if (r == 0 || r == KAMA__STATUS_PENDING) { st->pending = 1; st->cancelling = 0; p->inflight++; return 0; }
    kama__afd_ntfail(p, r);
    return -1;
}

static inline int32_t kama_poller_wait(void* ph, void* eh, int32_t timeoutMs) {
    kama__poller* p = (kama__poller*)ph; kama__poll_events* e = (kama__poll_events*)eh;
    OVERLAPPED_ENTRY* os = (OVERLAPPED_ENTRY*)e->os;
    // The time is counted on the clock `Instant` reads, and the port's wait is only a way to spend it: the port ends
    // a wait on the ~15.6 ms timer tick, and one whose end falls just past a tick may end on it, early (KR-301).
    const uint64_t by = timeoutMs >= 0 ? kama_now_mono_ns() + (uint64_t)timeoutMs * 1000000ull : 0;
    p->timerFired = 0;
    for (;;) {
        int n = 0;
        // Arm what is queued. A socket that cannot be polled any more (closed under us) leaves; any other refusal is
        // reported as an event, both bits, so the read or write that follows meets the error itself, and is queued
        // again for the next wait (the list is taken whole first, so that cannot loop here).
        kama__afd_sock* q = p->queue; p->queue = NULL;
        while (q) {
            kama__afd_sock* st = q; q = st->next; st->queued = 0; st->next = st->prev = NULL;
            if (st->pending) continue;                 // armed already (a cancel is in flight; its completion re-queues)
            if (kama__afd_arm(p, st) != 0) {
                if (errno == EBADF) { kama__afd_unlink(p, st); kama__afd_free_sock(p, st); continue; }
                if (n < e->kama_cap) { e->out[n].token = st->token; e->out[n].bits = 3; n++; }
                kama__afd_enqueue(p, st);
            }
        }
        if (n > 0) return (int32_t)n;
        DWORD wait = INFINITE;
        if (timeoutMs >= 0) {
            const uint64_t now = kama_now_mono_ns();
            wait = now >= by ? 0 : (DWORD)((by - now + 999999) / 1000000);   // rounded up: never early
        }
        ULONG got = 0;
        if (!GetQueuedCompletionStatusEx(p->port, os, (ULONG)e->kama_cap, &got, wait, FALSE)) {
            const DWORD err = GetLastError();
            if (err != WAIT_TIMEOUT) { kama__os_fail(err, EINVAL); return -1; }
            if (kama_now_mono_ns() >= by) return 0;
            continue;                                  // the port gave up before the time did: wait out the rest
        }
        for (ULONG i = 0; i < got; i++) {
            if (os[i].lpCompletionKey == KAMA__WAKE_KEY) {   // a waker's packet: its event, once however many wakes
                kama__waker* w = (kama__waker*)(void*)os[i].lpOverlapped;
                kama__waker_seen(w);
                e->out[n].token = w->token; e->out[n].bits = 1; n++;
                continue;
            }
            // The scheduler's timer (kama__poller_timerAt): its deadline came, so this wait ends, with or without events.
            if (os[i].lpCompletionKey == KAMA__TIMER_KEY) {
                if (p->timerArmed && (uintptr_t)os[i].lpOverlapped == p->timerGen) { p->timerArmed = 0; p->timerFired = 1; }
                continue;                              // else an earlier arm's, posted back late (timerGen)
            }
            if (os[i].lpCompletionKey == KAMA__WAITREC_KEY) {   // a wait record's handle was signaled: its token, once
                e->out[n].token = (uint64_t)(uintptr_t)os[i].lpOverlapped; e->out[n].bits = 1; n++;
                continue;
            }
            if (!os[i].lpOverlapped) continue;             // a packet posted to the port, not a poll's completion
            kama__afd_sock* st = (kama__afd_sock*)(void*)os[i].lpOverlapped;
            st->pending = 0; p->inflight--;
            const int cancelled = st->cancelling; st->cancelling = 0;
            if (st->deleted) { kama__afd_free_sock(p, st); continue; }
            const kama__ntstatus status = st->iosb.kama_u.kama_status;
            if (status == KAMA__STATUS_CANCELLED || cancelled) { kama__afd_enqueue(p, st); continue; }   // arm with the new interest
            if (status < 0) {                          // the poll itself failed: the socket's own I/O will say how
                e->out[n].token = st->token; e->out[n].bits = 3; n++;
                kama__afd_enqueue(p, st); continue;
            }
            const ULONG ev = st->poll.kama_count ? st->poll.kama_handles[0].kama_events : 0;
            if (ev & KAMA__AFD_LOCAL_CLOSE) { kama__afd_unlink(p, st); kama__afd_free_sock(p, st); continue; }
            int32_t bits = 0;
            if (ev & (KAMA__AFD_RECEIVE | KAMA__AFD_ACCEPT | KAMA__AFD_DISCONNECT | KAMA__AFD_ABORT | KAMA__AFD_CONNECT_FAIL)) bits |= 1;
            if (ev & (KAMA__AFD_SEND | KAMA__AFD_CONNECT_FAIL)) bits |= 2;
            if (bits) { e->out[n].token = st->token; e->out[n].bits = bits; n++; }
            kama__afd_enqueue(p, st);                  // level-triggered: armed again at the next wait
        }
        if (n > 0 || p->timerFired) return (int32_t)n;
        if (timeoutMs >= 0 && kama_now_mono_ns() >= by) return 0;
        // Only cancellations and re-arms came in: wait out the time that is left.
    }
}

static inline void kama_poller_free(void* ph) {
    kama__poller* p = (kama__poller*)ph;
    if (!p) return;
    // A state the kernel still owns is cancelled and freed when its completion is drained; any other goes now. A
    // state retired earlier (removed, or its handle reused) is no longer in the table but is counted in `inflight`.
    for (size_t i = 0; i < p->kama_cap; i++) {
        kama__afd_sock* st = p->table[i];
        if (!st) continue;
        p->table[i] = NULL;
        if (st->pending) { st->deleted = 1; kama__afd_cancel(p, st); } else kama__afd_free_sock(p, st);
    }
    OVERLAPPED_ENTRY buf[64];
    while (p->inflight > 0) {
        ULONG got = 0;
        if (!GetQueuedCompletionStatusEx(p->port, buf, 64, &got, INFINITE, FALSE)) break;
        for (ULONG i = 0; i < got; i++) {
            if (buf[i].lpCompletionKey != 0 || !buf[i].lpOverlapped) continue;   // not a poll's completion (AFD's key is 0)
            kama__afd_sock* st = (kama__afd_sock*)(void*)buf[i].lpOverlapped;
            st->pending = 0; p->inflight--;
            kama__afd_free_sock(p, st);            // every state still in flight here is deleted
        }
    }
    kama__wakers_drop(&p->wk);                     // a waker's packet still queued is never read: the port goes too
    if (p->timer) {                                // the scheduler's timer, stood down before its port goes
        kama__poller_timerClear(p);
        CloseHandle(p->packet); CloseHandle(p->timer);
    }
    if (p->table) kama_free(p->table, p->kama_cap * sizeof *p->table, _Alignof(kama__afd_sock*));
    for (kama__afd_group* g = p->groups; g;) { kama__afd_group* nx = g->next; CloseHandle(g->afd); kama_free(g, sizeof *g, _Alignof(kama__afd_group)); g = nx; }
    CloseHandle(p->port);
    kama_free(p, sizeof *p, _Alignof(kama__poller));
}

#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
// epoll: the kernel keeps the registrations, and a wait returns only what is ready. The token rides in the
// event's own data, so nothing here keeps a table.
typedef struct epoll_event kama__poll_os_ev;
typedef struct kama__poller { int epfd; kama__wakers wk; } kama__poller;
static inline void* kama_poller_create(void) {
    int fd = epoll_create1(EPOLL_CLOEXEC);
    if (fd < 0) return NULL;
    kama__poller* p = (kama__poller*)kama_alloc(sizeof *p, _Alignof(kama__poller));
    if (!p) { close(fd); errno = ENOMEM; return NULL; }
    memset(p, 0, sizeof *p);
    p->epfd = fd; return p;
}
static inline int kama__waker_signal(kama__waker* w) {
    uint64_t one = 1;
    return write(w->efd, &one, sizeof one) == (long)sizeof one || errno == EAGAIN ? 0 : -1;   // EAGAIN: already set
}
static inline void kama__waker_close(kama__waker* w) { close(w->efd); }
static inline void* kama_poller_waker(void* ph, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    kama__waker* w = kama__waker_new(token);
    if (!w) return NULL;
    w->efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (w->efd < 0) { kama_free(w, sizeof *w, _Alignof(kama__waker)); return NULL; }
    struct epoll_event ev; memset(&ev, 0, sizeof ev);
    ev.events = EPOLLIN; ev.data.u64 = token;
    if (epoll_ctl(p->epfd, EPOLL_CTL_ADD, w->efd, &ev) != 0 || kama__wakers_push(&p->wk, w) != 0) {
        const int e = errno; close(w->efd); kama_free(w, sizeof *w, _Alignof(kama__waker)); errno = e; return NULL;
    }
    return w;
}
static inline int32_t kama_poller_add(void* ph, ptrdiff_t fd, int32_t interest, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    p->wk.quiet = 0;
    struct epoll_event ev; memset(&ev, 0, sizeof ev);
    ev.events = (uint32_t)((interest & 1 ? EPOLLIN | EPOLLRDHUP : 0) | (interest & 2 ? EPOLLOUT : 0));
    ev.data.u64 = token;
    if (epoll_ctl(p->epfd, EPOLL_CTL_ADD, (int)fd, &ev) == 0) return 0;
    if (errno != EEXIST) return -1;          // EPERM: a regular file or a directory, which epoll cannot watch
    return epoll_ctl(p->epfd, EPOLL_CTL_MOD, (int)fd, &ev) == 0 ? 0 : -1;   // re-adding replaces interest + token
}
static inline int32_t kama_poller_remove(void* ph, ptrdiff_t fd) {
    kama__poller* p = (kama__poller*)ph;
    struct epoll_event ev; memset(&ev, 0, sizeof ev);   // kernels before 2.6.9 refuse a NULL event, even for DEL
    return epoll_ctl(p->epfd, EPOLL_CTL_DEL, (int)fd, &ev) == 0 ? 0 : -1;   // ENOENT when it was not watched
}
static inline int32_t kama_poller_wait(void* ph, void* eh, int32_t timeoutMs) {
    kama__poller* p = (kama__poller*)ph; kama__poll_events* e = (kama__poll_events*)eh;
    struct epoll_event* os = (struct epoll_event*)e->os;
    int n = epoll_wait(p->epfd, os, e->kama_cap, (int)timeoutMs);
    p->wk.quiet = n == 0;
    if (n < 0) return -1;
    for (int i = 0; i < n; i++) {
        uint32_t ev = os[i].events;
        // A waker's eventfd carries its token. A socket the caller added under the same token is indistinguishable
        // to the caller anyway; draining an eventfd that was not set reads EAGAIN, which costs nothing.
        for (int k = 0; k < p->wk.n; k++) if (p->wk.v[k]->token == os[i].data.u64) {
            uint64_t v;
            while (read(p->wk.v[k]->efd, &v, sizeof v) == (long)sizeof v) { }
            kama__waker_seen(p->wk.v[k]);
        }
        int32_t bits = 0;
        if (ev & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR)) bits |= 1;
        if (ev & (EPOLLOUT | EPOLLERR)) bits |= 2;
        e->out[i].token = os[i].data.u64; e->out[i].bits = bits;
    }
    return (int32_t)n;
}
static inline void kama_poller_free(void* ph) {
    kama__poller* p = (kama__poller*)ph;
    if (!p) return;
    close(p->epfd);
    kama__wakers_drop(&p->wk);
    kama_free(p, sizeof *p, _Alignof(kama__poller));
}

#elif defined(__APPLE__) || defined(__FreeBSD__)
// kqueue: a registration is a (descriptor, filter) pair, so reading and writing are two, and a wait reports
// each as its own event. Per descriptor this keeps the token (full 64 bits on every arch, where `udata` is a
// pointer) and which slot of the current wait's list it took, which merges the two events in O(1).
typedef kama__kev kama__poll_os_ev;
typedef struct kama__kq_fd { uint64_t token; uint32_t gen; uint32_t slot; } kama__kq_fd;
typedef struct kama__poller { int kq; uint32_t gen; kama__kq_fd* fds; size_t nfds; kama__wakers wk; } kama__poller;
static inline void* kama_poller_create(void) {
    int kq = kqueue();
    if (kq < 0) return NULL;
    (void)fcntl(kq, F_SETFD, FD_CLOEXEC);
    kama__poller* p = (kama__poller*)kama_alloc(sizeof *p, _Alignof(kama__poller));
    if (!p) { close(kq); errno = ENOMEM; return NULL; }
    memset(p, 0, sizeof *p);
    p->kq = kq; return p;
}
// EVFILT_USER names a waker by its own address: a user event's identifier is its own namespace, apart from descriptors.
static inline int kama__waker_signal(kama__waker* w) {
    kama__kev k;
    KAMA__KEV_SET(&k, (uintptr_t)w, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    return kama__kevent(w->kq, &k, 1, NULL, 0, NULL) < 0 ? -1 : 0;
}
static inline void kama__waker_close(kama__waker* w) { close(w->kq); }
static inline void* kama_poller_waker(void* ph, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    kama__waker* w = kama__waker_new(token);
    if (!w) return NULL;
    w->kq = fcntl(p->kq, F_DUPFD_CLOEXEC, 0);        // the waker's own reference to the queue, which outlives p->kq
    if (w->kq < 0) { kama_free(w, sizeof *w, _Alignof(kama__waker)); return NULL; }
    kama__kev k;
    KAMA__KEV_SET(&k, (uintptr_t)w, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
    if (kama__kevent(p->kq, &k, 1, NULL, 0, NULL) < 0 || kama__wakers_push(&p->wk, w) != 0) {
        const int e = errno; close(w->kq); kama_free(w, sizeof *w, _Alignof(kama__waker)); errno = e; return NULL;
    }
    return w;
}
// The per-descriptor table covers `fd`: grown at add, so a wait never allocates. Descriptors are dense (the
// kernel hands out the lowest free one), so its size follows how many the process has open.
static inline int kama__kq_reserve(kama__poller* p, size_t fd) {
    if (fd < p->nfds) return 0;
    size_t n = p->nfds ? p->nfds : 64;
    while (n <= fd) n *= 2;
    kama__kq_fd* t = (kama__kq_fd*)kama_alloc(n * sizeof *t, _Alignof(kama__kq_fd));
    if (!t) { errno = ENOMEM; return -1; }
    memset(t, 0, n * sizeof *t);
    if (p->nfds) { kama_copy(t, p->fds, p->nfds * sizeof *t); kama_free(p->fds, p->nfds * sizeof *t, _Alignof(kama__kq_fd)); }
    p->fds = t; p->nfds = n;
    return 0;
}
// Both filters in one call, each answered on its own (EV_RECEIPT): a filter to drop that was never there is
// ENOENT, which is not a failure; any other answer is.
static inline int32_t kama__kq_change(kama__poller* p, ptrdiff_t fd, int32_t interest, int* missing) {
    kama__kev ch[2], res[2];
    KAMA__KEV_SET(&ch[0], fd, EVFILT_READ,  (interest & 1 ? EV_ADD : EV_DELETE) | EV_RECEIPT, 0, 0, NULL);
    KAMA__KEV_SET(&ch[1], fd, EVFILT_WRITE, (interest & 2 ? EV_ADD : EV_DELETE) | EV_RECEIPT, 0, 0, NULL);
    int n = kama__kevent(p->kq, ch, 2, res, 2, NULL);
    if (n < 0) return -1;
    *missing = 0;
    for (int i = 0; i < n; i++) {
        if (!(res[i].flags & EV_ERROR) || res[i].data == 0) continue;
        int adding = res[i].filter == EVFILT_READ ? (interest & 1) : (interest & 2);
        if (res[i].data == ENOENT && !adding) { (*missing)++; continue; }
        errno = (int)res[i].data; return -1;
    }
    return 0;
}
static inline int32_t kama_poller_add(void* ph, ptrdiff_t fd, int32_t interest, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    if (fd < 0) { errno = EBADF; return -1; }
    if (kama__kq_reserve(p, (size_t)fd) != 0) return -1;
    p->wk.quiet = 0;
    int missing;
    if (kama__kq_change(p, fd, interest, &missing) != 0) return -1;
    p->fds[fd].token = token;
    return 0;
}
static inline int32_t kama_poller_remove(void* ph, ptrdiff_t fd) {
    kama__poller* p = (kama__poller*)ph;
    if (fd < 0) { errno = EBADF; return -1; }
    int missing;
    if (kama__kq_change(p, fd, 0, &missing) != 0) return -1;
    if (missing == 2) { errno = ENOENT; return -1; }        // neither filter: it was not watched
    return 0;
}
static inline int32_t kama_poller_wait(void* ph, void* eh, int32_t timeoutMs) {
    kama__poller* p = (kama__poller*)ph; kama__poll_events* e = (kama__poll_events*)eh;
    kama__kev* os = (kama__kev*)e->os;
    struct timespec ts; struct timespec* pts = NULL;
    if (timeoutMs >= 0) { ts.tv_sec = timeoutMs / 1000; ts.tv_nsec = (long)(timeoutMs % 1000) * 1000000L; pts = &ts; }
    int n = kama__kevent(p->kq, NULL, 0, os, e->kama_cap, pts);
    p->wk.quiet = n == 0;
    if (n < 0) return -1;
    if (++p->gen == 0) {                     // the generation wrapped: forget every slot, then start at 1
        for (size_t i = 0; i < p->nfds; i++) p->fds[i].gen = 0;
        p->gen = 1;
    }
    int len = 0;
    for (int i = 0; i < n; i++) {
        if (os[i].filter == EVFILT_USER) {            // a waker: EV_CLEAR has reset it, so one event per trigger
            for (int k = 0; k < p->wk.n; k++) if ((uintptr_t)p->wk.v[k] == os[i].ident) {
                kama__waker_seen(p->wk.v[k]);
                e->out[len].token = p->wk.v[k]->token; e->out[len].bits = 1; len++;
            }
            continue;
        }
        size_t fd = (size_t)os[i].ident;
        if ((os[i].flags & EV_ERROR) || fd >= p->nfds) continue;
        int32_t bits = os[i].filter == EVFILT_READ ? 1 : os[i].filter == EVFILT_WRITE ? 2 : 0;
        if (os[i].flags & EV_EOF) bits |= 1;  // the peer is gone (or the connect failed): the read sees it
        if (!bits) continue;
        kama__kq_fd* r = &p->fds[fd];
        if (r->gen == p->gen) { e->out[r->slot].bits |= bits; continue; }
        r->gen = p->gen; r->slot = (uint32_t)len;
        e->out[len].token = r->token; e->out[len].bits = bits; len++;
    }
    return (int32_t)len;
}
static inline void kama_poller_free(void* ph) {
    kama__poller* p = (kama__poller*)ph;
    if (!p) return;
    close(p->kq);
    kama__wakers_drop(&p->wk);
    if (p->fds) kama_free(p->fds, p->nfds * sizeof(kama__kq_fd), _Alignof(kama__kq_fd));
    kama_free(p, sizeof *p, _Alignof(kama__poller));
}

#else
// poll(2), for a POSIX target with neither: correct, and a wait scans every registration.
typedef char kama__poll_os_ev;   // poll(2) reports in place: the list needs no array of the OS's own
typedef struct kama__poller { struct pollfd* fds; uint64_t* tokens; int kama_len; int kama_cap; kama__wakers wk; } kama__poller;
static inline void* kama_poller_create(void) {
    kama__poller* p = (kama__poller*)kama_alloc(sizeof *p, _Alignof(kama__poller));
    if (!p) { errno = ENOMEM; return NULL; }
    memset(p, 0, sizeof *p); return p;
}
static inline int32_t kama_poller_add(void* ph, ptrdiff_t fd, int32_t interest, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    short ev = 0;
    if (interest & 1) ev = (short)(ev | POLLIN);
    if (interest & 2) ev = (short)(ev | POLLOUT);
    for (int i = 0; i < p->kama_len; i++) if (p->fds[i].fd == (int)fd) { p->fds[i].events = ev; p->tokens[i] = token; return 0; }
    if (p->kama_len == p->kama_cap) {
        int nc = p->kama_cap ? p->kama_cap * 2 : 8;
        struct pollfd* nf = (struct pollfd*)kama_alloc((size_t)nc * sizeof(struct pollfd), _Alignof(struct pollfd));
        uint64_t* nt = (uint64_t*)kama_alloc((size_t)nc * sizeof(uint64_t), _Alignof(uint64_t));
        if (!nf || !nt) {
            if (nf) kama_free(nf, (size_t)nc * sizeof(struct pollfd), _Alignof(struct pollfd));
            if (nt) kama_free(nt, (size_t)nc * sizeof(uint64_t), _Alignof(uint64_t));
            errno = ENOMEM; return -1;
        }
        if (p->kama_len) { kama_copy(nf, p->fds, (size_t)p->kama_len * sizeof(struct pollfd)); kama_copy(nt, p->tokens, (size_t)p->kama_len * sizeof(uint64_t)); }
        if (p->fds) { kama_free(p->fds, (size_t)p->kama_cap * sizeof(struct pollfd), _Alignof(struct pollfd)); kama_free(p->tokens, (size_t)p->kama_cap * sizeof(uint64_t), _Alignof(uint64_t)); }
        p->fds = nf; p->tokens = nt; p->kama_cap = nc;
    }
    p->fds[p->kama_len].fd = (int)fd; p->fds[p->kama_len].events = ev; p->fds[p->kama_len].revents = 0;
    p->tokens[p->kama_len] = token; p->kama_len++;
    return 0;
}
static inline int32_t kama_poller_remove(void* ph, ptrdiff_t fd) {
    kama__poller* p = (kama__poller*)ph;
    for (int i = 0; i < p->kama_len; i++) if (p->fds[i].fd == (int)fd) {
        p->fds[i] = p->fds[p->kama_len - 1]; p->tokens[i] = p->tokens[p->kama_len - 1]; p->kama_len--; return 0;
    }
    errno = ENOENT; return -1;
}
static inline int32_t kama_poller_wait(void* ph, void* eh, int32_t timeoutMs) {
    kama__poller* p = (kama__poller*)ph; kama__poll_events* e = (kama__poll_events*)eh;
    int r = poll(p->fds, (nfds_t)p->kama_len, (int)timeoutMs);
    if (r < 0) return -1;
    int n = 0;
    for (int i = 0; i < p->kama_len && n < e->kama_cap; i++) {
        short rev = p->fds[i].revents;
        for (int k = 0; k < p->wk.n; k++) if (rev && p->fds[i].fd == p->wk.v[k]->rd) {
            char buf[64];
            while (read(p->wk.v[k]->rd, buf, sizeof buf) > 0) { }
            kama__waker_seen(p->wk.v[k]);
        }
        int32_t bits = 0;
        if (rev & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) bits |= 1;   // NVAL: closed while watched; the read says so
        if (rev & (POLLOUT | POLLERR)) bits |= 2;
        if (bits) { e->out[n].token = p->tokens[i]; e->out[n].bits = bits; n++; }
    }
    return (int32_t)n;
}
static inline void kama_poller_free(void* ph) {
    kama__poller* p = (kama__poller*)ph;
    if (!p) return;
    if (p->fds) { kama_free(p->fds, (size_t)p->kama_cap * sizeof(struct pollfd), _Alignof(struct pollfd)); kama_free(p->tokens, (size_t)p->kama_cap * sizeof(uint64_t), _Alignof(uint64_t)); }
    kama__wakers_drop(&p->wk);
    kama_free(p, sizeof *p, _Alignof(kama__poller));
}
static inline int kama__waker_signal(kama__waker* w) {
    const char b = 1;
    return write(w->wr, &b, 1) == 1 || errno == EAGAIN ? 0 : -1;   // EAGAIN: the pipe is full, so it is set
}
static inline void kama__waker_close(kama__waker* w) { close(w->rd); close(w->wr); }
static inline void* kama_poller_waker(void* ph, uint64_t token) {
    kama__poller* p = (kama__poller*)ph;
    kama__waker* w = kama__waker_new(token);
    if (!w) return NULL;
    int fds[2];
    if (pipe(fds) != 0) { kama_free(w, sizeof *w, _Alignof(kama__waker)); return NULL; }
    for (int i = 0; i < 2; i++) { (void)fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL, 0) | O_NONBLOCK); (void)fcntl(fds[i], F_SETFD, FD_CLOEXEC); }
    w->rd = fds[0]; w->wr = fds[1];
    if (kama_poller_add(p, w->rd, 1, token) != 0 || kama__wakers_push(&p->wk, w) != 0) {
        const int e = errno; kama__waker_close(w); kama_free(w, sizeof *w, _Alignof(kama__waker)); errno = e; return NULL;
    }
    return w;
}
#endif

static inline void kama__waker_retain(void* wp) { __atomic_add_fetch(&((kama__waker*)wp)->refs, 1, __ATOMIC_RELAXED); }
static inline void kama__waker_release(void* wp) {
    kama__waker* w = (kama__waker*)wp;
    if (__atomic_sub_fetch(&w->refs, 1, __ATOMIC_ACQ_REL) != 0) return;
    kama__waker_close(w);
    kama_free(w, sizeof *w, _Alignof(kama__waker));
}
static inline int32_t kama__waker_send(kama__waker* w) {
    if (kama__waker_signal(w) == 0) return 0;
    __atomic_store_n(&w->pending, 0, __ATOMIC_RELEASE);                   // nothing was sent: let the next one try
    return -1;
}
static inline int kama__waker_here(kama__waker* w);
static inline int32_t kama__waker_wake(void* wp) {
    kama__waker* w = (kama__waker*)wp;
    if (__atomic_exchange_n(&w->pending, 1, __ATOMIC_ACQ_REL)) return 0;   // a wake is on its way already
    return kama__waker_here(w) ? 0 : kama__waker_send(w);
}
static inline const kama_waker_ops* kama__waker_ops(void) {
    static const kama_waker_ops ops = { kama__waker_wake, kama__waker_retain, kama__waker_release };
    return &ops;
}
// The ready list. A capacity under 1 is a program's mistake (nothing could ever be reported), and one over what a
// single wait call takes is that many: the rest of a large ready set comes back at the next wait.
static inline void* kama_poll_events_new(ptrdiff_t capacity) {
    if (capacity < 1) kama_panic(kama_string_lit("Events.withCapacity: the capacity must be at least 1", 52));
    int cap = capacity > 0x7fffffff ? 0x7fffffff : (int)capacity;
    kama__poll_events* e = (kama__poll_events*)kama_alloc(sizeof *e, _Alignof(kama__poll_events));
    if (!e) kama_panic(kama_string_lit("out of memory", 13));
    e->kama_cap = cap;
    e->os = kama_alloc((size_t)cap * sizeof(kama__poll_os_ev), _Alignof(kama__poll_os_ev));
    e->out = (kama__poll_ev*)kama_alloc((size_t)cap * sizeof(kama__poll_ev), _Alignof(kama__poll_ev));
    if (!e->os || !e->out) {   // handed back before the panic, which may be recovered (KR-502)
        if (e->os) kama_free(e->os, (size_t)cap * sizeof(kama__poll_os_ev), _Alignof(kama__poll_os_ev));
        if (e->out) kama_free(e->out, (size_t)cap * sizeof(kama__poll_ev), _Alignof(kama__poll_ev));
        kama_free(e, sizeof *e, _Alignof(kama__poll_events));
        kama_panic(kama_string_lit("out of memory", 13));
    }
    return e;
}
static inline uint64_t kama_poll_events_token(void* eh, int32_t i) { return ((kama__poll_events*)eh)->out[i].token; }
static inline int32_t kama_poll_events_bits(void* eh, int32_t i) { return ((kama__poll_events*)eh)->out[i].bits; }
static inline void kama_poll_events_free(void* eh) {
    kama__poll_events* e = (kama__poll_events*)eh;
    if (!e) return;
    kama_free(e->os, (size_t)e->kama_cap * sizeof(kama__poll_os_ev), _Alignof(kama__poll_os_ev));
    kama_free(e->out, (size_t)e->kama_cap * sizeof(kama__poll_ev), _Alignof(kama__poll_ev));
    kama_free(e, sizeof *e, _Alignof(kama__poll_events));
}

// ---- socket addresses (both platforms) ---------------------------------------
// Written once: `sockaddr_in`/`sockaddr_in6`/`sockaddr_storage` and the five calls that take or return one
// are the same BSD interface on Winsock and on POSIX, and the platform blocks above supply the only two
// differences (`kama__sock`, `kama__sock_fail`).
//
// An address crosses as kama holds it: a family (4 or 6), sixteen bytes in NETWORK order (V4 uses the first
// four), a host-order port, and a scope id (the `sin6_scope_id`; ignored for V4). The bytes are copied, never
// byte-swapped, so no side of the seam has an endianness. There is no host TEXT here any more: `inet_addr`
// read `010.0.0.1` as octal, and kama's strict `parseIp` is now the only numeric parser.
static inline socklen_t kama__sa_fill(struct sockaddr_storage* ss, int32_t family, const uint8_t* ip, uint16_t port, uint32_t scope) {
    memset(ss, 0, sizeof *ss);
    if (family == 6) {
        struct sockaddr_in6* a = (struct sockaddr_in6*)(void*)ss;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons(port);
        memcpy(&a->sin6_addr, ip, 16);
        a->sin6_scope_id = scope;
        return (socklen_t)sizeof *a;
    }
    struct sockaddr_in* a = (struct sockaddr_in*)(void*)ss;
    a->sin_family = AF_INET;
    a->sin_port = htons(port);
    memcpy(&a->sin_addr, ip, 4);
    return (socklen_t)sizeof *a;
}
// The inverse. A family that is neither (never, for an inet socket) reads as family 0.
static inline void kama__sa_read(const struct sockaddr_storage* ss, int32_t* family, uint8_t* ip, uint16_t* port, uint32_t* scope) {
    memset(ip, 0, 16);
    *family = 0; *port = 0; *scope = 0;
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6* a = (const struct sockaddr_in6*)(const void*)ss;
        *family = 6; memcpy(ip, &a->sin6_addr, 16); *port = ntohs(a->sin6_port); *scope = a->sin6_scope_id;
    } else if (ss->ss_family == AF_INET) {
        const struct sockaddr_in* a = (const struct sockaddr_in*)(const void*)ss;
        *family = 4; memcpy(ip, &a->sin_addr, 4); *port = ntohs(a->sin_port);
    }
}
// ⚠️ A V6 bind turns IPV6_V6ONLY OFF, so one socket on `::` serves both families (a v4 peer shows up as
// `::ffff:a.b.c.d`). Linux and macOS default it off, Windows ON, so without this the same program listened
// dual-stack on two platforms and V6-only on the third. Best effort: a stack without the option still binds.
static inline int32_t kama_bind_addr(ptrdiff_t fd, int32_t family, const uint8_t* ip, uint16_t port, uint32_t scope) {
    struct sockaddr_storage ss;
    socklen_t len = kama__sa_fill(&ss, family, ip, port, scope);
    if (family == 6) {
        int off = 0;
        (void)setsockopt((kama__sock)fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&off, (socklen_t)sizeof off);
    }
    if (bind((kama__sock)fd, (struct sockaddr*)&ss, len) != 0) return kama__bind_fail();
    return 0;
}
static inline int32_t kama_connect_addr(ptrdiff_t fd, int32_t family, const uint8_t* ip, uint16_t port, uint32_t scope) {
    struct sockaddr_storage ss;
    socklen_t len = kama__sa_fill(&ss, family, ip, port, scope);
    if (connect((kama__sock)fd, (struct sockaddr*)&ss, len) != 0) return kama__connect_fail(NULL, 0);
    return 0;
}
static inline ptrdiff_t kama_sendto_addr(ptrdiff_t fd, const uint8_t* buf, size_t n, int32_t family, const uint8_t* ip, uint16_t port, uint32_t scope,
                                         int32_t mode) {
    struct sockaddr_storage ss;
    socklen_t len = kama__sa_fill(&ss, family, ip, port, scope);
    ptrdiff_t r = (ptrdiff_t)sendto((kama__sock)fd, (const char*)buf, (int)n, KAMA__NET_DONTWAIT(mode), (struct sockaddr*)&ss, len);
    if (r < 0) return kama__sock_fail();
    return r;
}
// The sender comes back through scalar out-params (never a struct), as kama_fstat_size folds `struct stat`.
static inline ptrdiff_t kama_recvfrom_addr(ptrdiff_t fd, uint8_t* buf, size_t n, int32_t* outFamily, uint8_t* outIp, uint16_t* outPort, uint32_t* outScope,
                                           int32_t mode) {
    struct sockaddr_storage ss; memset(&ss, 0, sizeof ss);
    socklen_t len = (socklen_t)sizeof ss;
    ptrdiff_t r = (ptrdiff_t)recvfrom((kama__sock)fd, (char*)buf, (int)n, KAMA__NET_DONTWAIT(mode), (struct sockaddr*)&ss, &len);
    if (r < 0) return kama__sock_fail();
    kama__sa_read(&ss, outFamily, outIp, outPort, outScope);
    return r;
}
static inline int32_t kama_getsockname_addr(ptrdiff_t fd, int32_t* outFamily, uint8_t* outIp, uint16_t* outPort, uint32_t* outScope) {
    struct sockaddr_storage ss; memset(&ss, 0, sizeof ss);
    socklen_t len = (socklen_t)sizeof ss;
    if (getsockname((kama__sock)fd, (struct sockaddr*)&ss, &len) != 0) return kama__sock_fail();
    kama__sa_read(&ss, outFamily, outIp, outPort, outScope);
    return 0;
}
// The peer's address — the inverse of connect, as getsockname is of bind. An accepted stream is the one
// way a server learns who called; `TcpStream.peerAddr()` is its only reader.
static inline int32_t kama_getpeername_addr(ptrdiff_t fd, int32_t* outFamily, uint8_t* outIp, uint16_t* outPort, uint32_t* outScope) {
    struct sockaddr_storage ss; memset(&ss, 0, sizeof ss);
    socklen_t len = (socklen_t)sizeof ss;
    if (getpeername((kama__sock)fd, (struct sockaddr*)&ss, &len) != 0) return kama__sock_fail();
    kama__sa_read(&ss, outFamily, outIp, outPort, outScope);
    return 0;
}

// ---- Unix-domain socket addresses (both platforms) ---------------------------------------------------------
// A name crosses as bytes, a length and its kind — 1 a path, 2 a Linux abstract-namespace name (the kama type
// that makes one exists only there), the same numbers kama_unix_name reports. kama has already refused an
// empty path, one holding a NUL, and one longer than kama_unix_path_max, so the fill never truncates. An
// abstract name has a NUL at sun_path[0] and follows it unterminated.
static inline int32_t kama_unix_path_max(void) { struct sockaddr_un a; return (int32_t)sizeof a.sun_path - 1; }
static inline socklen_t kama__sun_fill(struct sockaddr_un* a, const uint8_t* p, size_t n, int32_t kind) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    memcpy(a->sun_path + (kind == 2 ? 1 : 0), p, n);
    socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1);   // a path's NUL, or abstract's lead
#if defined(__APPLE__)
    a->sun_len = (unsigned char)len;
#endif
    return len;
}
static inline int32_t kama_bind_unix(ptrdiff_t fd, const uint8_t* p, size_t n, int32_t kind) {
    struct sockaddr_un a; socklen_t len = kama__sun_fill(&a, p, n, kind);
    if (bind((kama__sock)fd, (struct sockaddr*)&a, len) != 0) return kama__sock_fail();
    return 0;
}
static inline int32_t kama_connect_unix(ptrdiff_t fd, const uint8_t* p, size_t n, int32_t kind) {
    struct sockaddr_un a; socklen_t len = kama__sun_fill(&a, p, n, kind);
    if (connect((kama__sock)fd, (struct sockaddr*)&a, len) != 0) return kama__connect_fail(kind == 1 ? p : NULL, n);
    return 0;
}
// A connected pair of Unix sockets with no name (KR-178: `UnixStreamPair`, and `UnixDatagramPair` where datagrams
// exist), each end close-on-exec as every descriptor kama makes is. POSIX has `socketpair`: Linux marks both ends in
// the call, macOS under the fork gate as kama_pipe does, and Apple's ends get SO_NOSIGPIPE as every socket here does.
// Windows has AF_UNIX but no `socketpair`, so its twin is the established emulation on the right family: a listener
// on a private path in the temp directory, one connect, one accept, the path removed as soon as the connection is
// queued — and both ends must report this process as their peer, so a stranger who connected first is refused, not
// paired. Stream only there: Windows' AF_UNIX has no datagrams.
#if defined(_WIN32)
static inline int32_t kama_unix_pair(int32_t datagram, ptrdiff_t* a, ptrdiff_t* b) {
    static volatile LONG seq = 0;
    if (datagram) { kama__os_fail(ERROR_NOT_SUPPORTED, EAFNOSUPPORT); return -1; }
    wchar_t dir[MAX_PATH + 1];
    const DWORD dn = GetTempPathW(MAX_PATH + 1, dir);
    if (dn == 0 || dn > MAX_PATH) { kama__os_fail(GetLastError(), ENOENT); return -1; }
    for (int attempt = 0; attempt < 8; ++attempt) {
        wchar_t pathW[MAX_PATH + 64];
        _snwprintf(pathW, sizeof pathW / sizeof pathW[0], L"%lskama-pair-%lu-%ld.sock", dir,
                   (unsigned long)GetCurrentProcessId(), (long)InterlockedIncrement(&seq));
        pathW[sizeof pathW / sizeof pathW[0] - 1] = 0;
        char path[sizeof(((struct sockaddr_un*)0)->sun_path)];
        const int pn = WideCharToMultiByte(CP_UTF8, 0, pathW, -1, path, (int)sizeof path, NULL, NULL);
        if (pn <= 1) { kama__os_fail(ERROR_FILENAME_EXCED_RANGE, ENAMETOOLONG); return -1; }
        const size_t n = (size_t)pn - 1;
        const ptrdiff_t l = kama_socket_unix(0);
        if (l < 0) return -1;
        if (kama_bind_unix(l, (const uint8_t*)path, n, 1) != 0) {
            const int busy = errno == EADDRINUSE;
            (void)kama_close_socket(l);
            if (busy) continue;   // a stale file of a crashed process with this pid and counter: take the next name
            return -1;
        }
        ptrdiff_t c = -1, s = -1;
        int ok = kama_listen(l, 1) == 0 && (c = kama_socket_unix(0)) >= 0
              && kama_connect_unix(c, (const uint8_t*)path, n, 1) == 0;
        (void)DeleteFileW(pathW);   // the connection is queued (or failed); the name is not needed either way
        if (ok) ok = (s = kama_accept(l)) >= 0;
        (void)kama_close_socket(l);
        int32_t ps = 0, pc = 0;
        if (ok && (kama_unix_peer_pid(s, &ps) != 0 || kama_unix_peer_pid(c, &pc) != 0)) ok = 0;
        else if (ok && (ps != kama_getpid() || pc != kama_getpid())) { ok = 0; kama__os_fail(ERROR_ACCESS_DENIED, EACCES); }
        if (!ok) {
            if (c >= 0) (void)kama_close_socket(c);
            if (s >= 0) (void)kama_close_socket(s);
            return -1;
        }
        *a = c; *b = s;
        return 0;
    }
    kama__os_fail(WSAEADDRINUSE, EADDRINUSE);
    return -1;
}
#else
static inline int32_t kama_unix_pair(int32_t datagram, ptrdiff_t* a, ptrdiff_t* b) {
    int fds[2];
    const int type = datagram ? SOCK_DGRAM : SOCK_STREAM;
#if defined(__linux__)
    if (socketpair(AF_UNIX, type | SOCK_CLOEXEC, 0, fds) != 0) return -1;
#elif defined(__EMSCRIPTEN__)
    if (socketpair(AF_UNIX, type, 0, fds) != 0) return -1;
#else
    kama__cloexec_enter();
    if (socketpair(AF_UNIX, type, 0, fds) != 0) { kama__cloexec_leave(); return -1; }
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        const int e = errno; close(fds[0]); close(fds[1]); kama__cloexec_leave(); errno = e; return -1;
    }
    kama__cloexec_leave();
#endif
    kama__nosigpipe(fds[0]); kama__nosigpipe(fds[1]);
    *a = (ptrdiff_t)fds[0]; *b = (ptrdiff_t)fds[1];
    return 0;
}
#endif
// The inverse, for what getsockname/getpeername/recvfrom hand back: *kind is 0 for an unnamed socket, 1 for a
// path, 2 for an abstract name; the name's bytes (no terminator) go into out[cap]; returns their length.
static inline ptrdiff_t kama__sun_read(const struct sockaddr_un* a, socklen_t len, int32_t* kind, uint8_t* out, size_t cap) {
    size_t base = offsetof(struct sockaddr_un, sun_path);
    size_t room = len > (socklen_t)base ? (size_t)len - base : 0;
    if (room > sizeof a->sun_path) room = sizeof a->sun_path;
    size_t n = 0, from = 0;
    *kind = 0;
    if (room > 0 && a->sun_path[0] != 0) {
        *kind = 1;
        while (n < room && a->sun_path[n] != 0) ++n;
    }
#if defined(__linux__)
    // Only Linux has the abstract namespace. Elsewhere a leading NUL is an UNNAMED socket: macOS reports an
    // unbound client as a whole zeroed sun_path, which read as an "abstract name" of 103 NULs.
    else if (room > 1) { *kind = 2; from = 1; n = room - 1; }
#endif
    memcpy(out, a->sun_path + from, n < cap ? n : cap);
    return (ptrdiff_t)n;
}
static inline ptrdiff_t kama_unix_name(ptrdiff_t fd, int32_t peer, int32_t* kind, uint8_t* out, size_t cap) {
    struct sockaddr_un a; memset(&a, 0, sizeof a);
    socklen_t len = (socklen_t)sizeof a;
    int rc = peer ? getpeername((kama__sock)fd, (struct sockaddr*)&a, &len)
                  : getsockname((kama__sock)fd, (struct sockaddr*)&a, &len);
    if (rc != 0) return kama__sock_fail();
    return kama__sun_read(&a, len, kind, out, cap);
}

// One datagram to a named Unix socket, and one received with its sender's name (UnixDatagram — Linux, macOS).
static inline ptrdiff_t kama_sendto_unix(ptrdiff_t fd, const uint8_t* buf, size_t n, const uint8_t* p, size_t pn, int32_t kind, int32_t mode) {
    struct sockaddr_un a; socklen_t len = kama__sun_fill(&a, p, pn, kind);
    ptrdiff_t r = (ptrdiff_t)sendto((kama__sock)fd, (const char*)buf, (int)n, KAMA__NET_DONTWAIT(mode), (struct sockaddr*)&a, len);
    if (r < 0) return kama__sock_fail();
    return r;
}
static inline ptrdiff_t kama_recvfrom_unix(ptrdiff_t fd, uint8_t* buf, size_t n, int32_t* kind, uint8_t* name, size_t cap,
                                           ptrdiff_t* nameLen, int32_t mode) {
    struct sockaddr_un a; memset(&a, 0, sizeof a);
    socklen_t len = (socklen_t)sizeof a;
    ptrdiff_t r = (ptrdiff_t)recvfrom((kama__sock)fd, (char*)buf, (int)n, KAMA__NET_DONTWAIT(mode), (struct sockaddr*)&a, &len);
    if (r < 0) return kama__sock_fail();
    *nameLen = kama__sun_read(&a, len, kind, name, cap);
    return r;
}

// ---- TCP keepalive, user timeout, half-close (KR-105) -------------------------------------------------
// How a client notices a peer that vanished without a FIN — a NAT that forgot the flow, a failed-over
// primary. Each knob is ONE option on every stack, and the three keepalive knobs take whole seconds on all
// of them (Linux `TCP_KEEPIDLE`; macOS spells the idle time `TCP_KEEPALIVE`; Windows 10 1709+ has all three
// under the Linux names, and `TCP_KEEPIDLE` IS its `TCP_KEEPALIVE`). The caller has already refused a
// non-positive value; a stack that lacks a knob says ENOPROTOOPT rather than silently doing nothing.
static inline int32_t kama__sockopt_int(ptrdiff_t fd, int level, int opt, int v) {
    if (setsockopt((kama__sock)fd, level, opt, (const char*)&v, (socklen_t)sizeof v) != 0) return kama__sock_fail();
    return 0;
}
static inline int32_t kama__no_sockopt(void) { errno = ENOPROTOOPT; return -1; }
static inline int32_t kama_set_keepalive(ptrdiff_t fd, int32_t on) {
    return kama__sockopt_int(fd, SOL_SOCKET, SO_KEEPALIVE, on ? 1 : 0);
}
static inline int32_t kama_set_keepalive_idle(ptrdiff_t fd, int32_t secs) {
#if defined(TCP_KEEPIDLE)
    return kama__sockopt_int(fd, IPPROTO_TCP, TCP_KEEPIDLE, secs);
#elif defined(TCP_KEEPALIVE)
    return kama__sockopt_int(fd, IPPROTO_TCP, TCP_KEEPALIVE, secs);
#else
    (void)fd; (void)secs; return kama__no_sockopt();
#endif
}
static inline int32_t kama_set_keepalive_interval(ptrdiff_t fd, int32_t secs) {
#if defined(TCP_KEEPINTVL)
    return kama__sockopt_int(fd, IPPROTO_TCP, TCP_KEEPINTVL, secs);
#else
    (void)fd; (void)secs; return kama__no_sockopt();
#endif
}
static inline int32_t kama_set_keepalive_count(ptrdiff_t fd, int32_t count) {
#if defined(TCP_KEEPCNT)
    return kama__sockopt_int(fd, IPPROTO_TCP, TCP_KEEPCNT, count);
#else
    (void)fd; (void)count; return kama__no_sockopt();
#endif
}
// How long written data may go unacknowledged before the connection is dropped. Linux measures it in
// milliseconds (`TCP_USER_TIMEOUT`); macOS (`TCP_RXT_CONNDROPTIME`) and Windows (`TCP_MAXRT`) in seconds,
// so the millisecond count is rounded UP there — a timeout never fires earlier than asked. The three stacks
// differ at the edge (Linux also bounds the keepalive probes by it), which SPEC states.
static inline int32_t kama_set_user_timeout(ptrdiff_t fd, int32_t millis) {
#if defined(TCP_USER_TIMEOUT)
    return kama__sockopt_int(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, millis);
#elif defined(TCP_RXT_CONNDROPTIME)
    return kama__sockopt_int(fd, IPPROTO_TCP, TCP_RXT_CONNDROPTIME, (int)((millis + 999) / 1000));
#elif defined(TCP_MAXRT)
    return kama__sockopt_int(fd, IPPROTO_TCP, TCP_MAXRT, (int)((millis + 999) / 1000));
#else
    (void)fd; (void)millis; return kama__no_sockopt();
#endif
}
// A half-close: 0 stops reading, 1 sends a FIN (the peer reads EOF; a later write here is BrokenPipe),
// 2 both. Winsock spells the three SD_*, which are the same three numbers.
static inline int32_t kama_shutdown(ptrdiff_t fd, int32_t how) {
#if defined(_WIN32)
    int h = how == 0 ? SD_RECEIVE : how == 1 ? SD_SEND : SD_BOTH;
#else
    int h = how == 0 ? SHUT_RD : how == 1 ? SHUT_WR : SHUT_RDWR;
#endif
    if (shutdown((kama__sock)fd, h) != 0) return kama__sock_fail();
    return 0;
}

// The family a socket was created with — the per-family options below have a V4 and a V6 spelling, and the
// socket is the only thing that knows which applies. 0 when it cannot say.
static inline int32_t kama__sock_family(ptrdiff_t fd) {
    struct sockaddr_storage ss; memset(&ss, 0, sizeof ss);
    socklen_t len = (socklen_t)sizeof ss;
    if (getsockname((kama__sock)fd, (struct sockaddr*)&ss, &len) != 0) return 0;
    return ss.ss_family == AF_INET6 ? 6 : 4;
}
// The unicast hop limit: IP_TTL on a V4 socket, IPV6_UNICAST_HOPS on a V6 one (where IP_TTL is refused).
// Both take a 4-byte integer, a DWORD on Winsock.
static inline int32_t kama_set_ttl(ptrdiff_t fd, uint32_t ttl) {
    int v = (int)ttl;
    int rc = kama__sock_family(fd) == 6
        ? setsockopt((kama__sock)fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, (const char*)&v, (socklen_t)sizeof v)
        : setsockopt((kama__sock)fd, IPPROTO_IP, IP_TTL, (const char*)&v, (socklen_t)sizeof v);
    if (rc != 0) return kama__sock_fail();
    return 0;
}

// ---- multicast -----------------------------------------------------------------
// Membership is per interface, and the two families name one differently, which is why kama has a V4 and a V6
// spelling rather than one that hides a lookup: IP_ADD_MEMBERSHIP takes the interface's ADDRESS (0.0.0.0 =
// the OS's choice), IPV6_JOIN_GROUP its INDEX (0 = the OS's choice). `join` is 1 to join, 0 to leave. The
// group and interface bytes are network order, as every address crossing here is.
#if defined(__EMSCRIPTEN__)
// emscripten's <netinet/in.h> declares no `struct ip_mreq` (everything else here it has — measured), and a wasm
// program has no raw sockets to join a group on in any case: std::net's native half is not a wasm feature.
static inline int32_t kama_multicast_v4(ptrdiff_t fd, const uint8_t* group, const uint8_t* iface, int32_t join) {
    (void)fd; (void)group; (void)iface; (void)join;
    errno = ENOPROTOOPT; return -1;
}
#else
static inline int32_t kama_multicast_v4(ptrdiff_t fd, const uint8_t* group, const uint8_t* iface, int32_t join) {
    struct ip_mreq m;
    memset(&m, 0, sizeof m);
    memcpy(&m.imr_multiaddr, group, 4);
    memcpy(&m.imr_interface, iface, 4);
    if (setsockopt((kama__sock)fd, IPPROTO_IP, join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP,
                   (const char*)&m, (socklen_t)sizeof m) != 0) return kama__sock_fail();
    return 0;
}
#endif
// Linux spells the V6 pair IPV6_ADD/DROP_MEMBERSHIP (and aliases JOIN/LEAVE); macOS and Winsock spell JOIN/LEAVE.
#if !defined(IPV6_JOIN_GROUP)
#  define IPV6_JOIN_GROUP  IPV6_ADD_MEMBERSHIP
#  define IPV6_LEAVE_GROUP IPV6_DROP_MEMBERSHIP
#endif
static inline int32_t kama_multicast_v6(ptrdiff_t fd, const uint8_t* group, uint32_t index, int32_t join) {
    struct ipv6_mreq m;
    memset(&m, 0, sizeof m);
    memcpy(&m.ipv6mr_multiaddr, group, 16);
    m.ipv6mr_interface = index;
    if (setsockopt((kama__sock)fd, IPPROTO_IPV6, join ? IPV6_JOIN_GROUP : IPV6_LEAVE_GROUP,
                   (const char*)&m, (socklen_t)sizeof m) != 0) return kama__sock_fail();
    return 0;
}
// The outgoing interface for this socket's multicast sends. Without it the group routes by the table, so a host
// with a default route sends a loopback-bound socket's datagram out a real interface and fails (measured on
// macOS: EADDRNOTAVAIL), and a multi-homed host picks for the caller.
static inline int32_t kama_multicast_if_v4(ptrdiff_t fd, const uint8_t* iface) {
    struct in_addr a;
    memcpy(&a, iface, 4);
    if (setsockopt((kama__sock)fd, IPPROTO_IP, IP_MULTICAST_IF, (const char*)&a, (socklen_t)sizeof a) != 0)
        return kama__sock_fail();
    return 0;
}
static inline int32_t kama_multicast_if_v6(ptrdiff_t fd, uint32_t index) {
    unsigned int v = (unsigned int)index;
    if (setsockopt((kama__sock)fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, (const char*)&v, (socklen_t)sizeof v) != 0)
        return kama__sock_fail();
    return 0;
}
// Loopback and hop limit of multicast sends, by the socket's family. The V6 options take an int everywhere. The
// V4 ones are the historical `u_char`: macOS and Linux accept a byte or an int (measured), OpenBSD accepts only
// the byte, and Winsock documents a DWORD — so a byte on POSIX and a DWORD on Windows.
static inline int32_t kama_multicast_opt(ptrdiff_t fd, int32_t hops, uint32_t value) {
    int rc;
    if (kama__sock_family(fd) == 6) {
        int v = (int)value;
        rc = setsockopt((kama__sock)fd, IPPROTO_IPV6, hops ? IPV6_MULTICAST_HOPS : IPV6_MULTICAST_LOOP,
                        (const char*)&v, (socklen_t)sizeof v);
    } else {
#if defined(_WIN32)
        DWORD v = (DWORD)value;
#else
        unsigned char v = (unsigned char)value;
#endif
        rc = setsockopt((kama__sock)fd, IPPROTO_IP, hops ? IP_MULTICAST_TTL : IP_MULTICAST_LOOP,
                        (const char*)&v, (socklen_t)sizeof v);
    }
    if (rc != 0) return kama__sock_fail();
    return 0;
}
// An interface's index from its name (`lo0`, `eth0`; on Windows the NDIS name, e.g. `ethernet_32769`, not the
// friendly "Ethernet"). 0 with errno ENOENT when there is no such interface — 0 is never a real index.
static inline uint32_t kama_interface_index(const char* name) {
    unsigned int i = (name && *name) ? if_nametoindex(name) : 0u;
    if (i == 0) kama__os_fail(0, ENOENT);
    return (uint32_t)i;
}

// ---- a socket's wait (KR-3 step 5, docs/design/fibers.md decisions 7, 11 and 13) ----------------------------------
// Every blocking std socket call runs one protocol around its system call (a stream's read and write two steps more):
//   kama_net_ready  before it. A deadline already passed fails the call at once, even with data queued (Go's rule).
//                   On an isolate that runs fibers the socket is made non-blocking, as kama's own and not the
//                   program's, and registered with the scheduler; a registration another isolate made is released
//                   first (decision 13 as corrected: nothing runs at a hand-off, so the next user does it).
//   kama_net_retry  after it failed: 1 to try again — EINTR, or a wait after which it may be ready (a wake is a hint)
//                   — and 0 to return the error, which is then in errno: the call's own, WouldBlock for a socket the
//                   program made non-blocking, or TimedOut once the deadline passed.
//   kama_net_drained  a stream's read or write, after kama_net_ready: parks first when the last call in its direction
//                   came back short, so the socket is known drained (or full) until the scheduler reports otherwise.
//   kama_net_short  a stream's read or write, after it succeeded: records a short one (KR-251).
//   kama_net_read   a stream's read, the whole protocol in one call. It is the one std calls, so that a scheduler on
//                   io_uring can hand the kernel the read itself, into the caller's buffer (KR-253).
//   kama_net_write  a stream's write, the same way: on io_uring every write on x86-64, and elsewhere one that would
//                   block, is handed to the kernel.
// A socket's state is what std keeps beside its descriptor: the registration (`io`, NULL on a thread), the mode bits,
// and a deadline per direction (kama_now_mono_ns times, the clock `Instant` holds; 0 for none).
//   1  the program made it non-blocking: a would-block answers WouldBlock, as before fibers
//   2  kama made it non-blocking, to park on it (a fiber) or to wait out a deadline (a thread's poll)
//   4  a deadline is set, so a thread keeps it non-blocking rather than flipping it back for one call
// A socket with no deadline on a thread is left blocking, so its call costs the one system call it always did.

#if defined(KAMA_FIBERS) && !defined(__EMSCRIPTEN__)
// A program that runs fibers: the scheduler's half, defined in kama_sched.h, which this header includes at its end.
#define KAMA__OS_FIBERS 1
static inline int     kama__net_here(void);                                        // this isolate runs a scheduler
static inline int     kama__net_mine(void* io);                                    // io is this isolate's registration
static inline void*   kama__net_open(ptrdiff_t fd);                                // register; NULL with errno set
static inline int32_t kama__net_park(void* io, int32_t interest, uint64_t by);     // 1 may be ready, 0 the deadline
static inline void    kama__net_drop(void* io);                                    // off the queue, from any isolate
static inline void    kama__net_short(void* io, int32_t interest);                 // a call came back short
static inline int     kama__net_drained(void* io, int32_t interest);               // ...so park first: 1 once
static inline int     kama__net_ring(void* io);                                    // its scheduler runs io_uring
static inline ptrdiff_t kama__net_recv(void* io, uint8_t* buf, size_t n, uint64_t by);   // a read through the ring
static inline ptrdiff_t kama__net_send(void* io, const uint8_t* buf, size_t n, uint64_t by);   // a write through it
static inline int     kama__file_wait(ptrdiff_t fd, int32_t interest);             // one wait, no lasting record: 0 refused
static inline int     kama__proc_park(int pid);                                    // until a child may have exited: -1 cannot
static inline int     kama__net_ending(void);                                      // the isolate's landing ends this fiber's waits (KR-502)
static inline void    kama__net_leave(void);                                       // ...and the fiber ends here, holding nothing
static inline int     kama__handle_park(void* h, uint64_t by);                     // Windows: until a handle is signaled (0) or `by` (1); -1 cannot
static inline void*   kama__net_openPoller(ptrdiff_t fd);                          // ...a Poller's own descriptor
static inline void*   kama__net_homeOf(void* io);                                  // its scheduler
static inline int     kama__net_isHere(void* sched);                               // that scheduler is this thread's
static inline int     kama__net_unpark(void* io);                                  // ready its reader: 0 it was ready already
static inline void*   kama_pipe_self(void);                                        // an in-memory stream's wait: below
static inline void    kama_pipe_park(uint64_t by);
static inline void    kama_pipe_wake(void* fiber);
#else
// An in-memory stream's wait (lib/std/net/memory.kama, KR-264), for the two ends of a pair, which never leave one
// isolate. `kama_pipe_self` is the running fiber, the root included, and NULL where this isolate runs no scheduler: no
// other code here could ever write, so the end answers WouldBlock. `kama_pipe_park` waits for a wake or for `by`, the
// clock's nanoseconds, 0 for none. `kama_pipe_wake` makes a parked fiber ready, on this isolate only, so it takes no
// lock and no atomic. A program with no fibers carries no scheduler, and never gets past the first.
static inline void* kama_pipe_self(void) { return NULL; }
static inline void  kama_pipe_park(uint64_t by) { (void)by; }
static inline void  kama_pipe_wake(void* fiber) { (void)fiber; }
static inline int   kama__net_ending(void) { return 0; }
static inline void  kama__net_leave(void) { }
#endif

// A split socket's cell (KR-244): a count, and then the socket, which its two halves share. Neither half leaves its
// isolate, so the count is a plain one, and 16 bytes ahead of the socket keeps it at any alignment a socket has.
static inline void* kama_net_cell_new(size_t size) {
    int64_t* c = (int64_t*)kama_alloc(16 + size, 16);
    if (!c) kama_panic(kama_string_lit("std::net: out of memory splitting a socket", 42));
    c[0] = 2;
    return (char*)c + 16;
}
static inline int32_t kama_net_cell_leave(void* socket) { return --*(int64_t*)((char*)socket - 16) == 0; }
static inline void kama_net_cell_free(void* socket, size_t size) { kama_free((char*)socket - 16, 16 + size, 16); }

static inline void kama__net_fail(int e) {
#if defined(_WIN32)
    kama__os_fail(0, e);
#else
    errno = e;
#endif
}

// Wait on a thread until `fd` may be ready for `interest` (1 read, 2 write) or `by` passes: 1 to retry the call, 0
// with errno set. poll(2) on POSIX; select on Windows, whose WSAPoll misses a failed connect before Windows 10 2004.
static inline int32_t kama__net_poll(ptrdiff_t fd, int32_t interest, uint64_t by) {
    for (;;) {
        int64_t leftNs = -1;
        if (by) {
            const uint64_t now = kama_now_mono_ns();
            if (now >= by) { kama__net_fail(ETIMEDOUT); return 0; }
            leftNs = (int64_t)(by - now);
        }
#if defined(_WIN32)
        fd_set r, w, x;
        FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&x);
        if (interest & 1) FD_SET((SOCKET)fd, &r); else { FD_SET((SOCKET)fd, &w); FD_SET((SOCKET)fd, &x); }
        struct timeval tv, *ptv = NULL;
        if (leftNs >= 0) {
            const int64_t us = (leftNs + 999) / 1000;                       // rounded up: never early
            tv.tv_sec = (long)(us / 1000000); tv.tv_usec = (long)(us % 1000000); ptv = &tv;
        }
        const int n = select(0, &r, &w, &x, ptv);
        if (n > 0) return 1;
        if (n == SOCKET_ERROR) { kama__capture_wsa(); return 0; }
#else
        struct pollfd p; p.fd = (int)fd; p.events = (short)((interest & 1) ? POLLIN : POLLOUT); p.revents = 0;
        int ms = -1;
        if (leftNs >= 0) { const int64_t m = (leftNs + 999999) / 1000000; ms = m > 0x7fffffff ? 0x7fffffff : (int)m; }
        const int n = poll(&p, 1, ms);
        if (n > 0) return 1;                                                // ready, or the error the retry meets
        if (n < 0 && errno != EINTR) return 0;
#endif
    }
}
// Wait until `fd` may be ready: parked, on a fiber that registered it, or in the poll on a thread. At the isolate's
// landing (KR-502 step 2 item 3) a park answers as its deadline would, its registration already taken back, and
// kama__net_wait's fiber then ends where it waited; kama__net_await returns that answer instead, to a caller that holds
// what it must release before its fiber ends.
static inline int32_t kama__net_await(ptrdiff_t fd, void* io, int32_t interest, uint64_t by) {
#if defined(KAMA__OS_FIBERS)
    if (io) { if (kama__net_park(io, interest, by)) return 1; kama__net_fail(ETIMEDOUT); return 0; }
#endif
    (void)io;
    return kama__net_poll(fd, interest, by);
}
static inline int32_t kama__net_wait(ptrdiff_t fd, void* io, int32_t interest, uint64_t by) {
    const int32_t r = kama__net_await(fd, io, interest, by);
    kama__net_leave();
    return r;
}

// Before a blocking call on `fd`: 0 to make it, -1 with errno set (TimedOut: its deadline `by` already passed).
static inline int32_t kama_net_ready(ptrdiff_t fd, void** io, int32_t* mode, uint64_t by) {
    if (by && kama_now_mono_ns() >= by) { kama__net_fail(ETIMEDOUT); return -1; }
#if defined(KAMA__OS_FIBERS)
    if (*io && !kama__net_mine(*io)) { kama__net_drop(*io); *io = NULL; }    // it moved here from another isolate
    if (*io) return 0;
    if (kama__net_here() && !(*mode & KAMA_NET_PROGRAM_NB)) {
        if (!(*mode & KAMA_NET_KAMA_NB)) {
            if (kama_set_nonblocking(fd, 1) != 0) return -1;
            *mode |= KAMA_NET_KAMA_NB;
        }
        *io = kama__net_open(fd);
        return *io ? 0 : -1;
    }
#endif
    (void)io;
    const int32_t m = *mode;
    if ((m & KAMA_NET_KAMA_NB) && !(m & KAMA_NET_DEADLINE)) {           // off a fiber with no deadline: blocking again
        if (kama_set_nonblocking(fd, 0) != 0) return -1;
        *mode = m & ~KAMA_NET_KAMA_NB;
    } else if ((m & KAMA_NET_DEADLINE) && !(m & (KAMA_NET_PROGRAM_NB | KAMA_NET_KAMA_NB))) {
        if (kama_set_nonblocking(fd, 1) != 0) return -1;                  // a deadline on a thread: waited out in a poll
        *mode = m | KAMA_NET_KAMA_NB;
    }
    return 0;
}
// After a blocking call on `fd` failed: 1 to make it again, 0 to return the error now in errno. `interest` is what
// the call needs (1 read, 2 write) and `by` its direction's deadline.
static inline int32_t kama_net_retry(ptrdiff_t fd, void* io, int32_t mode, int32_t interest, uint64_t by) {
    const int e = errno;
    if (e == EINTR) return 1;
    // WouldBlock is the answer for a socket the program made non-blocking, and for one kama never made so: then
    // something else did (SO_RCVTIMEO through rawHandle), and waiting here would break what it asked for.
    if (e != EAGAIN || (mode & KAMA_NET_PROGRAM_NB) || !(mode & KAMA_NET_KAMA_NB)) return 0;
    return kama__net_wait(fd, io, interest, by);
}
// After a stream read or write moved `got` of the `asked` bytes. Fewer than asked, and more than none, means the socket's
// buffer was drained (a read) or filled (a write) just now. An edge-triggered queue reports again when that changes, so
// the next call in that direction parks first (kama_net_drained) instead of making a system call that could only fail
// with EAGAIN: tokio's rule (tokio#5866), and on a request and its reply one system call in three (KR-251).
static inline void kama_net_short(void* io, int32_t interest, ptrdiff_t got, ptrdiff_t asked) {
#if defined(KAMA__OS_FIBERS)
    if (io && got > 0 && got < asked) kama__net_short(io, interest);
#endif
    (void)io; (void)interest; (void)got; (void)asked;
}
// Before a stream read or write, after kama_net_ready: when the last call in this direction came back short, park until
// the socket may be ready again, or `by` passes. 0 to make the call, -1 with errno set (TimedOut). A socket the program
// made non-blocking never parks here: its call answers WouldBlock, as before.
static inline int32_t kama_net_drained(void* io, int32_t mode, int32_t interest, uint64_t by) {
#if defined(KAMA__OS_FIBERS)
    if (io && !(mode & KAMA_NET_PROGRAM_NB) && kama__net_drained(io, interest)) {
        const int32_t woke = kama__net_park(io, interest, by);
        kama__net_leave();
        if (!woke) { kama__net_fail(ETIMEDOUT); return -1; }
    }
#endif
    (void)io; (void)mode; (void)interest; (void)by;
    return 0;
}
// A stream's read: up to `n` bytes into `buf`. Returns the count, 0 when the peer closed, or -1 with errno set. On a
// fiber whose scheduler runs io_uring, a read that would block, or that follows a short one so the socket is known
// drained, is handed to the kernel as a RECV into `buf`. Its completion carries the data, so the fiber does not wake
// to make the system call again (KR-253). Everywhere else it is the readiness protocol above.
static inline ptrdiff_t kama_net_read(ptrdiff_t fd, void** io, int32_t* mode, uint64_t by, uint8_t* buf, size_t n) {
    if (kama_net_ready(fd, io, mode, by) != 0) return -1;
#if defined(KAMA__OS_FIBERS)
    if (*io && !(*mode & KAMA_NET_PROGRAM_NB) && kama__net_ring(*io)) {
        if (!kama__net_drained(*io, 1)) {
            for (;;) {
                const ptrdiff_t got = kama_recv(fd, buf, n, *mode);
                if (got >= 0) { kama_net_short(*io, 1, got, (ptrdiff_t)n); return got; }
                if (errno != EINTR) break;
            }
            if (errno != EAGAIN) return -1;
        }
        return kama__net_recv(*io, buf, n, by);
    }
#endif
    if (kama_net_drained(*io, *mode, 1, by) != 0) return -1;
    for (;;) {
        const ptrdiff_t got = kama_recv(fd, buf, n, *mode);
        if (got >= 0) { kama_net_short(*io, 1, got, (ptrdiff_t)n); return got; }
        if (!kama_net_retry(fd, *io, *mode, 1, by)) return -1;
    }
}
// A stream's write: up to `n` bytes from `buf`, possibly fewer. Returns the count, or -1 with errno set. On a fiber
// whose scheduler runs io_uring, a write is handed to the kernel as a SEND from `buf`, parked on until it completes,
// and the turn's one io_uring_enter carries every write of the turn (KR-253). The rule differs by architecture, as a
// measured delta (docs/benchmarks/servers.md, io_uring):
//   - On x86-64 every write is a SEND. Parking on it there costs less than the send it saves: the ring served
//     1.22x and 1.08x epoll's requests at 1,000 and 10,000 connections, where making the system call first gave 1.09x
//     and 1.00x.
//   - Elsewhere a write makes its system call first, as a read does, and is a SEND only when it would block or
//     follows a short one, so the socket is known full. On aarch64, every write a SEND cost a second switch into a
//     fiber whose stack had gone cold, about 0.3 us at 10,000 connections against the 0.25 us send it saved
//     (docs/benchmarks/ring-profile-aarch64.txt). It costs the M4 1-2% CPU per request against epoll up to 1,000
//     connections and saves 5-6% at 10,000. An architecture neither machine measured takes this rule. Colouring
//     the stacks (0.9.767) left both rules where they were on the M4, so the split stays; KR-254's smaller
//     per-connection footprint is when it is measured again.
// Everywhere else it is the readiness protocol above.
static inline ptrdiff_t kama_net_write(ptrdiff_t fd, void** io, int32_t* mode, uint64_t by, const uint8_t* buf, size_t n) {
    if (kama_net_ready(fd, io, mode, by) != 0) return -1;
#if defined(KAMA__OS_FIBERS)
    if (*io && !(*mode & KAMA_NET_PROGRAM_NB) && kama__net_ring(*io)) {
#if !defined(__x86_64__)
        if (!kama__net_drained(*io, 2)) {
            for (;;) {
                const ptrdiff_t put = kama_send(fd, buf, n, *mode);
                if (put >= 0) { kama_net_short(*io, 2, put, (ptrdiff_t)n); return put; }
                if (errno != EINTR) break;
            }
            if (errno != EAGAIN) return -1;
        }
#endif
        return kama__net_send(*io, buf, n, by);
    }
#endif
    if (kama_net_drained(*io, *mode, 2, by) != 0) return -1;
    for (;;) {
        const ptrdiff_t put = kama_send(fd, buf, n, *mode);
        if (put >= 0) { kama_net_short(*io, 2, put, (ptrdiff_t)n); return put; }
        if (!kama_net_retry(fd, *io, *mode, 2, by)) return -1;
    }
}
// After `connect` failed on a socket kama made non-blocking: wait until it resolves, as a blocking connect would, or
// `by` passes. 0 connected, -1 with errno set. A wake is a hint, and an unconnected socket can report writable before
// its connect resolves (epoll reports EPOLLOUT|EPOLLHUP at registration), so a clean SO_ERROR is confirmed by
// getpeername, as Go confirms it.
static inline int32_t kama_net_connected(ptrdiff_t fd, void* io, int32_t mode, uint64_t by) {
    if (errno != EINPROGRESS || (mode & KAMA_NET_PROGRAM_NB) || !(mode & KAMA_NET_KAMA_NB)) return -1;
    for (;;) {
        if (!kama__net_wait(fd, io, 2, by)) return -1;
        if (kama_socket_error(fd) != 0) return -1;
        struct sockaddr_storage ss; socklen_t len = (socklen_t)sizeof ss;
        if (getpeername((kama__sock)fd, (struct sockaddr*)&ss, &len) == 0) return 0;
        (void)kama__sock_fail();
        if (errno != ENOTCONN) return -1;
    }
}
// A Linux Unix-socket connect that met a full accept queue (EAGAIN: no connection was started, so readiness has
// nothing to report) is made again after a pause, as a blocking connect waits: 1 to connect again, 0 once `by`
// passed. The pause doubles from 1 ms to 64 ms and never runs past the deadline.
static inline int32_t kama_net_backoff(void* io, int32_t mode, int32_t attempt, uint64_t by) {
    if (errno != EAGAIN || (mode & KAMA_NET_PROGRAM_NB) || !(mode & KAMA_NET_KAMA_NB)) return 0;
    uint64_t ns = (uint64_t)1000000 << (attempt < 6 ? attempt : 6);
    if (by) {
        const uint64_t now = kama_now_mono_ns();
        if (now >= by) { kama__net_fail(ETIMEDOUT); return 0; }
        if (by - now < ns) ns = by - now;
    }
    (void)io;
    kama_sleep_ns(ns);                                                     // on a fiber, parks it
    return 1;
}
// Release `io` from whichever isolate holds it now (decision 13): its own closes it, another takes it off that queue.
static inline void kama_net_release(void* io) {
#if defined(KAMA__OS_FIBERS)
    if (io) kama__net_drop(io);
#endif
    (void)io;
}
// A socket's close: off the scheduler first — epoll watches the open file, so a duplicate would keep a closed
// descriptor's registration alive (decision 13) — then the descriptor.
static inline int32_t kama_net_close(ptrdiff_t fd, void* io) {
    kama_net_release(io);
    return kama_close_socket(fd);
}
// A descriptor leaving its socket (`intoDescriptor`): released, and back in the mode the program asked for.
static inline void kama_net_settle(ptrdiff_t fd, void* io, int32_t mode) {
    kama_net_release(io);
    if ((mode & KAMA_NET_KAMA_NB) && !(mode & KAMA_NET_PROGRAM_NB)) (void)kama_set_nonblocking(fd, 0);
}
// `setNonBlocking(on)`: the program's choice, kept so a fiber or a deadline never overrides it; kama's own
// non-blocking stays in force underneath while the socket is registered or has a deadline.
static inline int32_t kama_net_set_mode(ptrdiff_t fd, void* io, int32_t* mode, int32_t on) {
    const int32_t m = *mode;
    if (on) {
        if (!(m & KAMA_NET_KAMA_NB) && kama_set_nonblocking(fd, 1) != 0) return -1;
        *mode = (m | KAMA_NET_PROGRAM_NB) & ~KAMA_NET_KAMA_NB;
        return 0;
    }
    if (io || (m & KAMA_NET_DEADLINE)) {                                   // still kama's to wait on
        if (!(m & (KAMA_NET_PROGRAM_NB | KAMA_NET_KAMA_NB)) && kama_set_nonblocking(fd, 1) != 0) return -1;
        *mode = (m & ~KAMA_NET_PROGRAM_NB) | KAMA_NET_KAMA_NB;
        return 0;
    }
    if (kama_set_nonblocking(fd, 0) != 0) return -1;
    *mode = m & ~(KAMA_NET_PROGRAM_NB | KAMA_NET_KAMA_NB);
    return 0;
}
// An adopted descriptor arrives in its maker's mode. POSIX reads it back; Windows cannot read FIONBIO, so a socket
// adopted there is taken as blocking, and a program that made it non-blocking says so with `setNonBlocking(true)`.
static inline int32_t kama_net_adopt_mode(ptrdiff_t fd) {
#if defined(_WIN32)
    (void)fd;
    return 0;
#else
    const int fl = fcntl((int)fd, F_GETFL, 0);
    return (fl >= 0 && (fl & O_NONBLOCK)) ? KAMA_NET_PROGRAM_NB : 0;
#endif
}
// The descriptor a Poller waits on, where it has one a fiber can park on (Poller.wait, fibers.md decision 7): the
// epoll set or the kqueue. -1 for AFD and poll(2), which have none — their wait goes to the offload pool (step 7).
static inline ptrdiff_t kama_poller_fd(void* ph) {
#if defined(_WIN32)
    (void)ph; return -1;
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
    return (ptrdiff_t)((kama__poller*)ph)->epfd;
#elif defined(__APPLE__) || defined(__FreeBSD__)
    return (ptrdiff_t)((kama__poller*)ph)->kq;
#else
    (void)ph; return -1;
#endif
}

// `Poller.wait` (fibers.md decision 7): on a fiber, a wait that would block parks the fiber on the Poller's own
// descriptor — an epoll set or a kqueue, which nest in the scheduler's — and looks again once it may be ready (a wake
// is a hint). `io` is that registration, released as a socket's is. AFD and poll(2) have no descriptor to park on, so
// there the wait blocks the thread until step 7's offload pool takes it. At the isolate's landing (KR-502) the park
// answers as the deadline would, and the fiber ends there; kama__poller_wait_parked returns instead, to a caller that
// holds what it must release first.
#if defined(KAMA__OS_FIBERS)
// A wake from the thread whose fiber is parked in this waker's Poller: marked, and the fiber readied. 1 when it was.
static inline int kama__waker_here(kama__waker* w) {
    void* const home = __atomic_load_n(&w->home, __ATOMIC_RELAXED);      // set and cleared on the parked fiber's thread
    if (!home || !kama__net_isHere(home)) return 0;
    w->here = 1;
    // A reader readied by something else first has left no trace on the record, so the next wait asks the kernel.
    if (w->of->marks++ == 0 && !kama__net_unpark(w->of->io)) w->of->quiet = 0;
    return 1;
}
static inline void kama__wakers_open(kama__wakers* ws, void* io, void* home) {
    ws->io = io;
    for (int i = 0; i < ws->n; i++) __atomic_store_n(&ws->v[i]->home, home, __ATOMIC_RELAXED);
}
// The park is over: what was marked, as events. What does not fit the list, or comes as the isolate lands, is signaled
// instead, and the next wait reports it.
static inline int32_t kama__wakers_close(kama__wakers* ws, kama__poll_events* e) {
    int32_t n = 0;
    for (int i = 0; i < ws->n; i++) {
        kama__waker* w = ws->v[i];
        __atomic_store_n(&w->home, (void*)0, __ATOMIC_RELAXED);
        if (!w->here) continue;
        w->here = 0;
        if (n == e->kama_cap || kama__net_ending()) { (void)kama__waker_send(w); continue; }
        kama__waker_seen(w);
        e->out[n].token = w->token; e->out[n].bits = 1; n++;
    }
    if (!ws->marks) ws->quiet = 0;      // readiness, the deadline or a hint: any of them wants a look
    ws->marks = 0;
    return n;
}
static inline int kama__wakers_signaled(const kama__wakers* ws) {
    for (int i = 0; i < ws->n; i++) if (__atomic_load_n(&ws->v[i]->pending, __ATOMIC_RELAXED)) return 1;
    return 0;
}
#else
static inline int kama__waker_here(kama__waker* w) { (void)w; return 0; }
#endif
static inline int32_t kama__poller_wait_parked(void* ph, void* eh, int32_t timeoutMs, void** io) {
#if defined(KAMA__OS_FIBERS)
    if (*io && !kama__net_mine(*io)) { kama__net_drop(*io); *io = NULL; }   // it moved here from another isolate
    const ptrdiff_t pfd = kama_poller_fd(ph);
    if (timeoutMs != 0 && pfd >= 0 && kama__net_here()) {
        kama__wakers* const ws = &((kama__poller*)ph)->wk;
        if (!*io) { if (!(*io = kama__net_openPoller(pfd))) return -1; ws->quiet = 0; }
        const uint64_t by = timeoutMs > 0 ? kama_now_mono_ns() + (uint64_t)timeoutMs * 1000000ull : 0;
        void* const home = kama__net_homeOf(*io);
        for (;;) {
            if (!ws->quiet || kama__wakers_signaled(ws)) {
                const int32_t n = kama_poller_wait(ph, eh, 0);
                if (n != 0) return n;                                      // events, or an error
            }
            kama__wakers_open(ws, *io, home);
            const int32_t woke = kama__net_park(*io, 1, by);
            const int32_t n = kama__wakers_close(ws, (kama__poll_events*)eh);
            if (n != 0 || !woke) return n;                                 // woken from here, or the time ran out
        }
    }
#endif
    (void)io;
    return kama_poller_wait(ph, eh, timeoutMs);
}
static inline int32_t kama_poller_wait_parked(void* ph, void* eh, int32_t timeoutMs, void** io) {
    kama__net_leave();   // entered after the landing began: not entered at all (Windows' wait would block the thread)
    const int32_t n = kama__poller_wait_parked(ph, eh, timeoutMs, io);
    kama__net_leave();
    return n;
}

// ---- name resolution (DNS) -------------------------------------------------
// Resolves a host NAME to its addresses of BOTH families, each as the socket-address calls above take one:
// `outFamily[i]` (4 or 6), sixteen bytes at `outIps + 16*i`, `outScope[i]`. They come back in the RESOLVER's
// order, which is the answer to a question the caller did not ask twice: the system resolver already applies
// RFC 6724 destination-address selection (which is why `localhost` is `::1` FIRST on macOS), and re-sorting
// or filtering them here would throw that away. Returns the count written (1..max), or -1 with errno set.
//
// Each OS's own resolver, never one of kama's (KR-202 D1): the C library is where the rest of name lookup lives (a
// system's hosts, mDNS and per-link resolvers), and a second resolver would disagree with it.
//   POSIX    `getaddrinfo`. It BLOCKS, possibly for seconds, and takes no timeout, so on a fiber it holds the isolate's
//            core until KR-3 step 7 runs it on the offload pool (D6).
//   Windows  `GetAddrInfoExW`, Windows' own lookup (Windows 8 and later), which can be left pending. On a fiber it gets
//            an OVERLAPPED whose event the fiber parks on (kama__win_await), so the isolate's other fibers run while it
//            is out: it answers pending for every name, `localhost` and the host's own name included (1,000 of 1,000
//            each, measured 2026-12-13); only a numeric host comes back at once, and `parseIp` answers those before
//            here. On a thread it runs inline, as `getaddrinfo` did (D2: nothing else could run there), since leaving
//            costs a thread: ws2_32 runs a pending lookup on a thread of its own pool, 245 µs a `localhost` lookup
//            against 154 inline (medians, the same day).
//            NS_DNS, not NS_ALL (.NET's choice): the DNS namespace is the provider that answers a host name, and it gave
//            the same addresses as `getaddrinfo`, in the same order, for `localhost` and the host's own name. NS_ALL
//            also asks the e-mail, Active Directory, network-location and Bluetooth providers, at three times the
//            cost (376 µs against 119, the same day). The wide call reads the name as UTF-8, as every W call here
//            does; `getaddrinfo` read it in the ANSI code page.
// The answer is walked once, for both: ADDRINFOEXW and addrinfo share the fields read here.
#if defined(_WIN32)
// mingw's ws2_32 exports it and its headers declare it nowhere; the SDK declares it from `_WIN32_WINNT` 0x0602, and
// the same declaration again is no conflict. The SAME one, linkage included: without `WINSOCK_API_LINKAGE`
// (dllimport, in both SDKs) clang warns that the SDK's dllimport is dropped, and every MSVC-ABI build carried the
// warning (0.9.1143–0.9.1146).
WINSOCK_API_LINKAGE INT WSAAPI GetAddrInfoExOverlappedResult(LPOVERLAPPED lpOverlapped);
static inline int kama__win_await(HANDLE ev, uint64_t by);   // the pipes' wait, below
#endif
static inline int32_t kama__eai_errno(int rc) {
    // EAI_* codes are their own space (on Windows they are Winsock's codes, which GetAddrInfoExW returns too), so map
    // them onto the errno set `lastError()` classifies. "No such name" is NotFound (the name does not exist — the same
    // shape as a missing file), a temporary resolver failure is TimedOut (a retry may work; WouldBlock would be a lie
    // about a blocking call), and anything else is HostUnreachable rather than an `Other` carrying a code from the
    // wrong number space.
    if (rc == EAI_NONAME) return (int32_t)ENOENT;
#if defined(EAI_NODATA)
    if (rc == EAI_NODATA) return (int32_t)ENOENT;
#endif
    if (rc == EAI_AGAIN)  return (int32_t)ETIMEDOUT;
    if (rc == EAI_MEMORY) return (int32_t)ENOMEM;
#if defined(EAI_SYSTEM)
    if (rc == EAI_SYSTEM) return (int32_t)errno;   // getaddrinfo already set it
#endif
    return (int32_t)EHOSTUNREACH;
}
static inline int32_t kama_resolve_host(const char* host, int32_t* outFamily, uint8_t* outIps, uint32_t* outScope, int32_t max) {
    int32_t n = 0;
    int rc;
    if (!host || !*host || !outFamily || !outIps || !outScope || max <= 0) { kama__os_fail(0, ENOENT); return -1; }
    // ⚠️ The lookup is a WINSOCK call, so it needs WSAStartup like every socket here does — and this
    // is the one entry point that reaches it without creating a socket first. Without this, a resolve
    // performed before the program's first `bind`/`connect` failed with WSANOTINITIALISED (carried out
    // as HostUnreachable), while the same call AFTER one succeeded: `tests/net_resolve` scored 111 of
    // 127 on Windows, missing exactly the `resolve("localhost")` that ran before its listener bound.
    // No-op on POSIX, where kama_net_init() returns 0.
    if (kama_net_init() != 0) return -1;
#if defined(_WIN32)
    ADDRINFOEXW hints;
    ADDRINFOEXW* res = NULL;
    ADDRINFOEXW* it;
    OVERLAPPED ov;
    wchar_t* w = kama__wide(host, -1);
    if (!w) return -1;
    memset(&hints, 0, sizeof hints);
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;   // one entry per address, not one per (address, socket type)
    memset(&ov, 0, sizeof ov);
#if defined(KAMA__OS_FIBERS)
    if (kama__net_here() && !(ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL))) {
        kama__os_fail(GetLastError(), ENOMEM); kama__wfree(w); return -1;
    }
#endif
    rc = GetAddrInfoExW(w, NULL, NS_DNS, NULL, &hints, &res, NULL, ov.hEvent ? &ov : NULL, NULL, NULL);
    if (rc == WSA_IO_PENDING) { (void)kama__win_await(ov.hEvent, 0); rc = GetAddrInfoExOverlappedResult(&ov); }
    if (ov.hEvent) CloseHandle(ov.hEvent);
    kama__wfree(w);
#else
    struct addrinfo hints;
    struct addrinfo* res = (struct addrinfo*)0;
    struct addrinfo* it;
    memset(&hints, 0, sizeof hints);
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;   // one entry per address, not one per (address, socket type)
    rc = getaddrinfo(host, (const char*)0, &hints, &res);
#endif
    if (rc != 0) { errno = kama__eai_errno(rc); return -1; }
    for (it = res; it && n < max; it = it->ai_next) {
        struct sockaddr_storage ss;
        uint16_t port;
        if (!it->ai_addr || (it->ai_family != AF_INET && it->ai_family != AF_INET6)) continue;
        if ((size_t)it->ai_addrlen > sizeof ss) continue;
        memset(&ss, 0, sizeof ss);
        memcpy(&ss, it->ai_addr, (size_t)it->ai_addrlen);
        kama__sa_read(&ss, &outFamily[n], outIps + 16 * n, &port, &outScope[n]);
        n++;
    }
#if defined(_WIN32)
    FreeAddrInfoExW(res);
#else
    freeaddrinfo(res);
#endif
    // A success that yielded nothing is a failure to the caller, not an empty list: every answer was of a
    // family no socket here speaks.
    if (n == 0) { errno = EHOSTUNREACH; return -1; }
    return n;
}

// ---- files and children on a fiber (KR-7) -----------------------------------------------------------------------
// A `File`'s read and write. Off a fiber the plain system call, but for Windows' pipe ends below. On a fiber:
//   - a pipe end kama made (`Command`'s piped ends, KAMA_FILE_OURS) parks as a socket does, by the protocol above:
//     kama makes it non-blocking and registers it at its first wait. Its other end is the child's own open file, so
//     the child never sees the mode. No ring branch: the ring's RECV and SEND are a socket's (ENOTSOCK on a pipe), and
//     its wait is already a POLL_ADD.
//   - any other pipe, FIFO, socket or terminal (stdin, an adopted descriptor, an end handed out) is never switched,
//     since its mode belongs to every process sharing it (Node's libuv switched inherited stdio and left the parent
//     shell's terminal non-blocking). Its call waits for readiness on a record that lasts the one wait, and is then
//     made blocking, which readiness makes safe for one reader. A write then takes at most PIPE_BUF bytes, which a
//     ready pipe takes whole.
//   - a regular file is the plain system call (KR-3 step 7's pool will take it).
// A descriptor the OS will not watch (/dev/null: epoll EPERM, kqueue EINVAL) is the plain call too, never an error.
// Both return the count, or -1 with errno set; EINTR is retried here.
#if defined(KAMA__OS_FIBERS) && !defined(_WIN32)
static inline int kama__file_stream(int32_t fd, int32_t* mode) {
    if (!(*mode & KAMA_FILE_SEEN)) {
        struct stat st;
        *mode |= KAMA_FILE_SEEN;
        if (fstat((int)fd, &st) == 0 && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode) || S_ISCHR(st.st_mode)))
            *mode |= KAMA_FILE_STREAM;
    }
    return (*mode & KAMA_FILE_STREAM) != 0;
}
// An inherited stream's turn: now when a level check says so (the registration is edge-triggered, and a read that left
// data behind gets no new edge), else after a park. macOS's poll answers POLLNVAL for a terminal, so only a real
// answer skips the park, and kqueue then watches the terminal.
static inline void kama__file_await(int32_t fd, int32_t interest) {
    struct pollfd p; p.fd = (int)fd; p.events = (short)(interest == 1 ? POLLIN : POLLOUT); p.revents = 0;
    if (poll(&p, 1, 0) > 0 && !(p.revents & POLLNVAL)) return;
    (void)kama__file_wait(fd, interest);
    kama__net_leave();                                 // the isolate's landing: the fiber ends here (KR-502)
}
#endif
// A descriptor kama never owns the mode of: the inherited half alone, which never registers for good and so never
// allocates. std's standard streams call it directly, so a `@noheap` body may still read stdin in a program that runs
// fibers; a `File` reaches it for every descriptor but a pipe end kama made.
static inline ptrdiff_t kama_stream_read(int32_t fd, int32_t* mode, uint8_t* buf, size_t n) {
    kama__net_leave();   // after the isolate's landing began (KR-502) not entered at all: on Windows it blocks the thread
#if defined(KAMA__OS_FIBERS) && !defined(_WIN32)
    if (kama__net_here() && kama__file_stream(fd, mode)) kama__file_await(fd, 1);
#endif
    (void)mode;
    for (;;) { const ptrdiff_t got = kama_read(fd, buf, n); if (got >= 0 || errno != EINTR) return got; }
}
static inline ptrdiff_t kama_stream_write(int32_t fd, int32_t* mode, const uint8_t* buf, size_t n) {
    kama__net_leave();
#if defined(KAMA__OS_FIBERS) && !defined(_WIN32)
    if (kama__net_here() && kama__file_stream(fd, mode)) {
        kama__file_await(fd, 2);
        if (n > PIPE_BUF) n = PIPE_BUF;
    }
#endif
    (void)mode;
    for (;;) { const ptrdiff_t put = kama_write(fd, buf, n); if (put >= 0 || errno != EINTR) return put; }
}
#if defined(_WIN32)
// Windows (KR-3 step 8, C3 and C5): a pipe end kama made is the overlapped end of a named pipe (kama_pipe), read and
// written by an operation whose OVERLAPPED lives on this frame and whose event is the end's own — `*io`, made at its
// first operation and closed with the File — so a call makes nothing, on a thread or on a fiber. One that pends parks
// the fiber on that event (a wait record, kama__handle_park), and off a fiber, or where nothing can watch it, waits on
// the event; the kernel owns the buffer until the completion, so either way the call returns after it. Nothing is
// bound to a completion port, so an end handed to another isolate completes wherever it is waited on. A thread loses
// nothing: an overlapped pipe waited on its event ran within noise of a blocking anonymous pipe (bench/winio/complete.c,
// `thread` against `blocking`). End of file is the child's end closing (ERROR_BROKEN_PIPE), as the CRT reports it, and a
// write to a child that closed its end is EPIPE.
// The wait itself, until `by` (0: none): 0 once `ev` is signaled, 1 when `by` came first.
static inline int kama__win_await(HANDLE ev, uint64_t by) {
#if defined(KAMA__OS_FIBERS)
    if (kama__net_here()) { const int r = kama__handle_park((void*)ev, by); if (r >= 0) return r; }
#endif
    while (by) {                                       // a wait's own timeout is in whole ticks: look at the clock again
        const uint64_t now = kama_now_mono_ns();
        if (now >= by) return WaitForSingleObject(ev, 0) == WAIT_OBJECT_0 ? 0 : 1;
        const uint64_t ms = (by - now + 999999) / 1000000;
        if (WaitForSingleObject(ev, ms > 0x7FFFFFFFu ? 0x7FFFFFFFu : (DWORD)ms) == WAIT_OBJECT_0) return 0;
    }
    WaitForSingleObject(ev, INFINITE);
    return 0;
}

// ---- a file watcher (std::fs's Watcher, KR-330) ---------------------------------------------------------------------
// Each root is a directory handle with one overlapped ReadDirectoryChangesExW outstanding into a 64 KiB buffer of its own
// (the most a network share accepts), and every root's read signals ONE manual-reset event, the Watcher's, as Command's
// capture shares one (kama__capture_win): a fiber parks on it through a wait packet (step 8's C3), a thread waits on it,
// and nothing is bound to a port, so a Watcher may move between isolates. A root is allocated on its own, never in an
// array that grows, since the kernel holds its OVERLAPPED and buffer while a read is outstanding. Only the OS calls are
// here: what an entry means (a rename's pairing, a file root's filter, Rescan and RootGone) is watch.kama's.
typedef struct kama__watch_ext {          // FILE_NOTIFY_EXTENDED_INFORMATION, which the SDK hides below Windows 10 1709
    DWORD kama_next, kama_action;
    LONGLONG kama_created, kama_modified, kama_changed, kama_accessed, kama_allocated, kama_size;
    DWORD kama_attributes, kama_reparseTag;
    LONGLONG kama_id, kama_parentId;
    DWORD kama_nameBytes;
    WCHAR kama_name[1];
} kama__watch_ext;
typedef BOOL (WINAPI *kama__rdcwex_t)(HANDLE, LPVOID, DWORD, BOOL, DWORD, LPDWORD, LPOVERLAPPED,
                                      LPOVERLAPPED_COMPLETION_ROUTINE, int);
#define KAMA__WATCH_BUF (64 * 1024)
#define KAMA__WATCH_FILTER (FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES \
                            | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION    \
                            | FILE_NOTIFY_CHANGE_SECURITY)
typedef struct kama__watch_root {
    HANDLE kama_dir;
    OVERLAPPED kama_ov;
    void* kama_buf;          // the kernel's until the read completes
    wchar_t* kama_path;      // the directory's final path when its watch began: a move is told by its change
    BOOL kama_subtree;
    int kama_pending;
} kama__watch_root;
typedef struct kama__watch { HANDLE kama_ev; kama__watch_root** kama_roots; int32_t kama_n, kama_cap, kama_turn; } kama__watch;
// Looked up once, by name, as GetTempPath2W is: the extended form is Windows 10 1709's, and the SDK declares it only
// for a target that says so.
static inline kama__rdcwex_t kama__rdcwex(void) {
    static kama__rdcwex_t f;
    kama__rdcwex_t g = __atomic_load_n(&f, __ATOMIC_ACQUIRE);
    if (!g) {
        g = (kama__rdcwex_t)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ReadDirectoryChangesExW");
        __atomic_store_n(&f, g, __ATOMIC_RELEASE);
    }
    return g;
}
// A handle's final path, NUL-terminated, as a sized block (kama__wfree), or NULL.
static inline wchar_t* kama__watch_final(HANDLE h) {
    const DWORD n = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);   // counts the NUL
    wchar_t* w = n ? (wchar_t*)kama__sized_alloc((size_t)n * sizeof(wchar_t)) : NULL;
    if (w) {
        const DWORD got = GetFinalPathNameByHandleW(h, w, n, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (!got || got >= n) { kama__wfree(w); w = NULL; }
    }
    return w;
}
// Issue a root's next read: 0, or -1 with GetLastError's.
static inline int kama__watch_arm(kama__watch* w, kama__watch_root* r) {
    memset(&r->kama_ov, 0, sizeof r->kama_ov);
    r->kama_ov.hEvent = w->kama_ev;
    if (!kama__rdcwex()(r->kama_dir, r->kama_buf, KAMA__WATCH_BUF, r->kama_subtree, KAMA__WATCH_FILTER, NULL, &r->kama_ov,
                        NULL, 2 /* ReadDirectoryNotifyExtendedInformation */)
        && GetLastError() != ERROR_IO_PENDING) return -1;
    r->kama_pending = 1;
    return 0;
}
static inline void kama__watch_free(kama__watch_root* r) {
    CloseHandle(r->kama_dir);
    if (r->kama_buf) kama_free(r->kama_buf, KAMA__WATCH_BUF, 8);
    if (r->kama_path) kama__wfree(r->kama_path);
    kama_free(r, sizeof *r, _Alignof(kama__watch_root));
}
// Stop watching the root in `slot` (every root at -1): each read outstanding is cancelled and then waited for, since the
// kernel owns its OVERLAPPED and buffer until it completes, and only a read that IS outstanding is waited for (the
// probe, bench/watch/rdcw.c, hung on one never issued). The capture's drain: reset, look, wait, so another root's
// completion that wakes the wait is simply looked past.
static inline void kama__watch_stop(kama__watch* w, int32_t slot) {
    for (int32_t i = 0; i < w->kama_n; ++i) {
        kama__watch_root* r = w->kama_roots[i];
        if (r && (slot < 0 || i == slot) && r->kama_pending) CancelIoEx(r->kama_dir, &r->kama_ov);
    }
    for (;;) {
        int left = 0;
        ResetEvent(w->kama_ev);
        for (int32_t i = 0; i < w->kama_n; ++i) {
            kama__watch_root* r = w->kama_roots[i];
            if (!r || (slot >= 0 && i != slot) || !r->kama_pending) continue;
            if (HasOverlappedIoCompleted(&r->kama_ov)) r->kama_pending = 0; else left = 1;
        }
        if (!left) break;
        WaitForSingleObject(w->kama_ev, INFINITE);
    }
    for (int32_t i = 0; i < w->kama_n; ++i) {
        kama__watch_root* r = w->kama_roots[i];
        if (r && (slot < 0 || i == slot)) { kama__watch_free(r); w->kama_roots[i] = NULL; }
    }
}
static inline void* kama_watch_win_open(void) {
    if (!kama__rdcwex()) { kama__os_fail(ERROR_CALL_NOT_IMPLEMENTED, ENOSYS); return NULL; }
    kama__watch* w = (kama__watch*)kama_alloc(sizeof *w, _Alignof(kama__watch));
    if (!w) { kama__os_fail(0, ENOMEM); return NULL; }
    memset(w, 0, sizeof *w);
    w->kama_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!w->kama_ev) { const DWORD e = GetLastError(); kama_free(w, sizeof *w, _Alignof(kama__watch)); kama__os_fail(e, ENOMEM); return NULL; }
    return w;
}
static inline void kama_watch_win_close(void* p) {
    kama__watch* w = (kama__watch*)p;
    if (!w) return;
    kama__watch_stop(w, -1);
    CloseHandle(w->kama_ev);
    if (w->kama_roots) kama_free(w->kama_roots, (size_t)w->kama_cap * sizeof *w->kama_roots, _Alignof(kama__watch_root*));
    kama_free(w, sizeof *w, _Alignof(kama__watch));
}
// Watch the directory `path`, and its subtree with `subtree`: its slot, or -1 with errno. The first read is issued here,
// so the watch records from the moment this returns; a change before it is never reported. The handle is opened
// for listing only and shares everything, so the files under it stay free to change, but its directory's parent cannot
// be renamed while it is open (measured; docs/platforms/windows.md).
KAMA_NOINLINE static int32_t kama_watch_win_add(void* p, const char* path, int32_t subtree) {
    kama__watch* w = (kama__watch*)p;
    kama__wpathbuf b; wchar_t* wp = kama__wpath(path, &b); if (!wp) return -1;
    HANDLE h = CreateFileW(wp, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) { const DWORD e = GetLastError(); kama__os_fail(e, kama__win_path_errno(e)); return -1; }
    int32_t i = 0;
    while (i < w->kama_n && w->kama_roots[i]) ++i;
    if (i == w->kama_cap) {
        const int32_t cap = w->kama_cap ? w->kama_cap * 2 : 4;
        kama__watch_root** a = (kama__watch_root**)kama_alloc((size_t)cap * sizeof *a, _Alignof(kama__watch_root*));
        if (!a) { CloseHandle(h); kama__os_fail(0, ENOMEM); return -1; }
        memset(a, 0, (size_t)cap * sizeof *a);
        if (w->kama_roots) {
            memcpy(a, w->kama_roots, (size_t)w->kama_n * sizeof *a);
            kama_free(w->kama_roots, (size_t)w->kama_cap * sizeof *a, _Alignof(kama__watch_root*));
        }
        w->kama_roots = a; w->kama_cap = cap;
    }
    kama__watch_root* r = (kama__watch_root*)kama_alloc(sizeof *r, _Alignof(kama__watch_root));
    if (!r) { CloseHandle(h); kama__os_fail(0, ENOMEM); return -1; }
    memset(r, 0, sizeof *r);
    r->kama_dir = h; r->kama_subtree = subtree != 0;
    r->kama_buf = kama_alloc(KAMA__WATCH_BUF, 8);
    r->kama_path = kama__watch_final(h);
    DWORD e = 0;
    if (!r->kama_buf || !r->kama_path) e = r->kama_buf ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
    else if (kama__watch_arm(w, r) != 0) e = GetLastError();
    if (e) { kama__watch_free(r); kama__os_fail(e, e == ERROR_NOT_ENOUGH_MEMORY ? ENOMEM : kama__win_path_errno(e)); return -1; }
    w->kama_roots[i] = r;
    if (i == w->kama_n) w->kama_n = i + 1;
    return i;
}
static inline void kama_watch_win_remove(void* p, int32_t slot) { kama__watch_stop((kama__watch*)p, slot); }
// Wait for a root's read to complete, until `by` (0: none). Answers the bytes its buffer holds, with its slot in *slot:
// 0 when the changes overflowed the buffer (every entry discarded) or the OS says to enumerate (ERROR_NOTIFY_ENUM_DIR);
// -2 when the read failed with ERROR_ACCESS_DENIED, which is the watched directory removed (measured); -1 with errno,
// TimedOut at `by`. The capture's protocol: reset, then look, then wait, so a completion is either seen by the look or
// sets the event again, and none is missed. The look starts after the root last reported, so a busy one starves none.
static inline ptrdiff_t kama_watch_win_wait(void* p, uint64_t by, int32_t* slot) {
    kama__watch* w = (kama__watch*)p;
    for (;;) {
        ResetEvent(w->kama_ev);
        for (int32_t k = 0; k < w->kama_n; ++k) {
            const int32_t i = (w->kama_turn + 1 + k) % w->kama_n;
            kama__watch_root* r = w->kama_roots[i];
            if (!r || !r->kama_pending || !HasOverlappedIoCompleted(&r->kama_ov)) continue;
            DWORD got = 0;
            r->kama_pending = 0; w->kama_turn = i; *slot = i;
            if (GetOverlappedResult(r->kama_dir, &r->kama_ov, &got, FALSE)) return (ptrdiff_t)got;
            const DWORD e = GetLastError();
            if (e == ERROR_NOTIFY_ENUM_DIR) return 0;
            if (e == ERROR_ACCESS_DENIED) return -2;
            kama__os_fail(e, EIO);
            return -1;
        }
        if (kama__win_await(w->kama_ev, by)) { kama__os_fail(ERROR_TIMEOUT, ETIMEDOUT); return -1; }
    }
}
// The entry at offset `at` of the root's completed read: its action (FILE_ACTION_*: 1 added, 2 removed, 3 modified,
// 4 old name, 5 new name) and whether it names a directory (a symbolic link or a junction does not); answers the
// offset of the next, or -1 after the last.
static inline int32_t kama_watch_win_entry(void* p, int32_t slot, int32_t at, int32_t* action, int32_t* dir) {
    const kama__watch_ext* e = (const kama__watch_ext*)((const uint8_t*)((kama__watch*)p)->kama_roots[slot]->kama_buf + at);
    const int link = (e->kama_attributes & FILE_ATTRIBUTE_REPARSE_POINT)
                     && (e->kama_reparseTag == IO_REPARSE_TAG_SYMLINK || e->kama_reparseTag == IO_REPARSE_TAG_MOUNT_POINT);
    *action = (int32_t)e->kama_action;
    *dir = (e->kama_attributes & FILE_ATTRIBUTE_DIRECTORY) && !link;
    return e->kama_next ? at + (int32_t)e->kama_next : -1;
}
// That entry's name, relative to the root (`sub\f.txt` under a subtree), in UTF-8.
static inline kama_string kama_watch_win_name(void* p, int32_t slot, int32_t at) {
    const kama__watch_ext* e = (const kama__watch_ext*)((const uint8_t*)((kama__watch*)p)->kama_roots[slot]->kama_buf + at);
    kama_string r; r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0;
    const int wn = (int)(e->kama_nameBytes / sizeof(WCHAR));
    const int n = wn ? WideCharToMultiByte(CP_UTF8, 0, e->kama_name, wn, NULL, 0, NULL, NULL) : 0;
    if (n <= 0) return r;
    char* s = (char*)kama_alloc((size_t)n + 1, 1);
    if (!s) return r;
    WideCharToMultiByte(CP_UTF8, 0, e->kama_name, wn, s, n, NULL, NULL);
    s[n] = 0;
    r.kama_data = s; r.kama_len = n; r.kama_cap = n + 1;
    return r;
}
// After a root's read was taken apart: 0 once its next read is issued, 1 when its directory has gone, -1 with errno.
// Gone is removed, or MOVED: Windows says nothing for a move and the watch keeps reporting from the new place (measured),
// so the handle's final path is compared with the one it had.
static inline int32_t kama_watch_win_rearm(void* p, int32_t slot) {
    kama__watch* w = (kama__watch*)p;
    kama__watch_root* r = w->kama_roots[slot];
    wchar_t* now = kama__watch_final(r->kama_dir);
    const int moved = !now || wcscmp(now, r->kama_path) != 0;
    if (now) kama__wfree(now);
    if (moved) return 1;
    if (kama__watch_arm(w, r) != 0) {
        const DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED) return 1;
        kama__os_fail(e, EIO);
        return -1;
    }
    return 0;
}

static inline ptrdiff_t kama__win_pipe_io(int32_t fd, void** io, void* buf, size_t n, int write) {
    const HANDLE h = (HANDLE)_get_osfhandle((int)fd);
    if (h == INVALID_HANDLE_VALUE) return -1;                                       // errno: the CRT's EBADF
    if (!*io && !(*io = (void*)CreateEventW(NULL, TRUE, FALSE, NULL))) { kama__os_fail(GetLastError(), ENOMEM); return -1; }
    OVERLAPPED ov; memset(&ov, 0, sizeof ov); ov.hEvent = (HANDLE)*io;
    const BOOL ok = write ? WriteFile(h, buf, kama__io_count(n), NULL, &ov) : ReadFile(h, buf, kama__io_count(n), NULL, &ov);
    DWORD e = ok ? 0 : GetLastError(), got = 0;
    if (e == ERROR_IO_PENDING) { (void)kama__win_await(ov.hEvent, 0); e = 0; }
    if (!e && !GetOverlappedResult(h, &ov, &got, FALSE)) e = GetLastError();
    if (!e) return (ptrdiff_t)got;
    if (!write && e == ERROR_BROKEN_PIPE) return 0;                                 // the child closed its end
    kama__os_fail(e, (e == ERROR_BROKEN_PIPE || e == ERROR_NO_DATA) ? EPIPE : EIO);
    return -1;
}

// `TcpStream.sendFile` (KR-207; KR-229 and KR-3 step 8's C4): an overlapped TransmitFile, from the file's pages to the
// socket with no copy through the program, on a SERVER edition. Everywhere it should not run this answers ENOSYS, and
// the kama side copies through a buffer (`sendFileCopy`):
//   - a client edition, which runs two TransmitFiles at a time across the whole machine ("the third request will wait
//     until one of the previous requests is completed", its documentation; measured: two of four moving after 300 ms,
//     and two of eight), so two peers that stop reading would stall every sendFile on the machine, other programs'
//     too. Go stopped using it there in 2025 for that (golang#73746). CI's Windows runner is a server edition;
//   - a socket the program made non-blocking, whose sendFile answers WouldBlock as its `write` does;
//   - a socket made without WSA_FLAG_OVERLAPPED (its FileModeInformation is synchronous), whose TransmitFile measured
//     holding the thread for the whole count even when given an OVERLAPPED. A duplicate keeps its original's mode,
//     made with the flag or without (measured), so kama's own sockets and their duplicates all take the zero-copy path;
//   - a handle that is not a disk file.
// The operation waits on its event — parked on a fiber, the event's wait on a thread — until the write deadline; past
// it, CancelIoEx, then the completion, since the kernel owns the OVERLAPPED until it comes, and the answer is TimedOut.
// A TransmitFile cancelled so leaves the socket refusing every later send (WSAECONNABORTED, measured): fit only to
// close, which is what a server does after a timeout anyway. TransmitFile moves the file's position, and refuses
// (WSAEINVAL) a range its position has passed and one running past the end of the file (measured), so the position is
// set to `offset` first and put back after, as Go seeks; the count stops at the end of the file; and one call sends at
// most 2,147,483,646 bytes, TransmitFile's limit.
typedef BOOL (PASCAL *kama__TransmitFile)(SOCKET, HANDLE, DWORD, DWORD, LPOVERLAPPED, void*, DWORD);
typedef kama__ntstatus (NTAPI *kama__NtQueryInformationFile)(HANDLE, kama__iosb*, PVOID, ULONG, ULONG);
static inline int kama__win_server(void) {             // IsWindowsServer(), <versionhelpers.h>'s, asked once
#if KAMA__WIN_DESKTOP
    static int v;                                     // 0 not asked yet, 1 a server edition, -1 a client
    int x = __atomic_load_n(&v, __ATOMIC_RELAXED);
    if (!x) {
        OSVERSIONINFOEXW o; memset(&o, 0, sizeof o);
        o.dwOSVersionInfoSize = sizeof o; o.wProductType = VER_NT_WORKSTATION;
        x = VerifyVersionInfoW(&o, VER_PRODUCT_TYPE, VerSetConditionMask(0, VER_PRODUCT_TYPE, VER_EQUAL)) ? -1 : 1;
        __atomic_store_n(&v, x, __ATOMIC_RELAXED);
    }
    return x == 1;
#else
    return 0;                                         // the console is no server edition, and its Win32 cannot ask
#endif
}
static inline int kama__sock_overlapped(SOCKET s) {   // FileModeInformation (16) has no FILE_SYNCHRONOUS_IO_* bit
    static void* q;
    void* g = __atomic_load_n(&q, __ATOMIC_ACQUIRE);
    if (!g) {
        g = (void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationFile");
        if (!g) return 0;
        __atomic_store_n(&q, g, __ATOMIC_RELEASE);
    }
    kama__iosb io; ULONG m = 0;
    return ((kama__NtQueryInformationFile)g)((HANDLE)s, &io, &m, (ULONG)sizeof m, 16) == 0 && (m & 0x30) == 0;
}
// The zero-copy send itself, whatever the edition: kama_send_file's checks are above it, and fiber_sched's checks 45-47
// call it directly, so a client edition tests it too.
static inline ptrdiff_t kama__transmit(SOCKET s, HANDLE f, uint64_t offset, uint64_t count, uint64_t by) {
    LARGE_INTEGER size;
    if (!GetFileSizeEx(f, &size)) { kama__os_fail(GetLastError(), EIO); return -1; }
    if (offset >= (uint64_t)size.QuadPart) return 0;
    uint64_t n = (uint64_t)size.QuadPart - offset;
    if (n > count) n = count;
    if (n > 0x7FFFFFFEu) n = 0x7FFFFFFEu;
    static const GUID id = { 0xb5367df0, 0xcbac, 0x11cf, { 0x95, 0xca, 0x00, 0x80, 0x5f, 0x48, 0xa1, 0x92 } };   // WSAID_TRANSMITFILE
    kama__TransmitFile tf = NULL; DWORD len = 0;
    if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, (void*)&id, sizeof id, &tf, sizeof tf, &len, NULL, NULL) != 0 || !tf) {
        kama__capture_wsa(); return -1;
    }
    const HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ev) { kama__os_fail(GetLastError(), ENOMEM); return -1; }
    LARGE_INTEGER zero, was, at; zero.QuadPart = 0; at.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx(f, zero, &was, FILE_CURRENT) || !SetFilePointerEx(f, at, NULL, FILE_BEGIN)) {
        kama__os_fail(GetLastError(), EIO); CloseHandle(ev); return -1;
    }
    OVERLAPPED ov; memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)offset; ov.OffsetHigh = (DWORD)(offset >> 32); ov.hEvent = ev;
    int e = tf(s, f, (DWORD)n, 0, &ov, NULL, 0) ? 0 : WSAGetLastError(), late = 0;
    if (e == WSA_IO_PENDING) {
        e = 0;
        if (kama__win_await(ev, by)) { late = 1; CancelIoEx((HANDLE)s, &ov); (void)kama__win_await(ev, 0); }
    }
    DWORD sent = 0, flags = 0;
    if (!e && !WSAGetOverlappedResult(s, &ov, &sent, FALSE, &flags)) e = WSAGetLastError();
    (void)SetFilePointerEx(f, was, NULL, FILE_BEGIN);
    CloseHandle(ev);
    if (!e) return (ptrdiff_t)sent;                    // it may have finished as the deadline came: then it counts
    if (late) kama__os_fail(0, ETIMEDOUT); else kama__os_fail((unsigned long)e, kama__wsa_errno(e));
    return -1;
}
static inline ptrdiff_t kama_send_file(ptrdiff_t sock, int32_t fd, uint64_t offset, uint64_t count, int32_t mode, uint64_t by) {
    const HANDLE f = (HANDLE)_get_osfhandle((int)fd);
    if (!kama__win_server() || (mode & KAMA_NET_PROGRAM_NB) || f == INVALID_HANDLE_VALUE || GetFileType(f) != FILE_TYPE_DISK
        || !kama__sock_overlapped((SOCKET)sock)) { kama__os_fail(0, ENOSYS); return -1; }
    return kama__transmit((SOCKET)sock, f, offset, count, by);
}
#endif
static inline ptrdiff_t kama_file_read(int32_t fd, void** io, int32_t* mode, uint8_t* buf, size_t n) {
#if defined(_WIN32)
    if (*mode & KAMA_FILE_OURS) return kama__win_pipe_io(fd, io, buf, n, 0);
#endif
#if defined(KAMA__OS_FIBERS) && !defined(_WIN32)
    if (*mode & KAMA_FILE_OURS) {
        if (kama_net_ready(fd, io, mode, 0) != 0 || kama_net_drained(*io, *mode, 1, 0) != 0) return -1;
        for (;;) {
            const ptrdiff_t got = kama_read(fd, buf, n);
            if (got >= 0) { kama_net_short(*io, 1, got, (ptrdiff_t)n); return got; }
            if (!kama_net_retry(fd, *io, *mode, 1, 0)) return -1;
        }
    }
#endif
    (void)io;
    return kama_stream_read(fd, mode, buf, n);
}
static inline ptrdiff_t kama_file_write(int32_t fd, void** io, int32_t* mode, const uint8_t* buf, size_t n) {
#if defined(_WIN32)
    if (*mode & KAMA_FILE_OURS) return kama__win_pipe_io(fd, io, (void*)buf, n, 1);
#endif
#if defined(KAMA__OS_FIBERS) && !defined(_WIN32)
    if (*mode & KAMA_FILE_OURS) {
        if (kama_net_ready(fd, io, mode, 0) != 0 || kama_net_drained(*io, *mode, 2, 0) != 0) return -1;
        for (;;) {
            const ptrdiff_t put = kama_write(fd, buf, n);
            if (put >= 0) { kama_net_short(*io, 2, put, (ptrdiff_t)n); return put; }
            if (!kama_net_retry(fd, *io, *mode, 2, 0)) return -1;
        }
    }
#endif
    (void)io;
    return kama_stream_write(fd, mode, buf, n);
}
// A `File`'s close: off the scheduler first (decision 13), then the descriptor. On Windows `io` is a pipe end's event.
static inline int32_t kama_file_close(int32_t fd, void* io) {
#if defined(_WIN32)
    if (io) CloseHandle((HANDLE)io);
#else
    kama_net_release(io);
#endif
    return kama_close_fd(fd);
}
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
// ---- a file watcher (std::fs's Watcher, KR-330) ---------------------------------------------------------------------
// One inotify descriptor per Watcher, waited on as a socket is: on a fiber the isolate's Poller parks it, on a thread
// under a deadline a poll waits it out, and with neither the read blocks. inotify does not recurse, so a watch is one
// directory's and watch.kama walks the tree. Only the OS calls are here: the walk, a rename's pairing, a file root's
// filter, Rescan and RootGone are watch.kama's. CLOSE_WRITE is not asked for, having no counterpart on Windows or
// macOS; a write is MODIFY.
#define KAMA__WATCH_MASK (IN_CREATE | IN_DELETE | IN_MODIFY | IN_ATTRIB | IN_MOVED_FROM | IN_MOVED_TO \
                          | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR)
static inline int32_t kama_watch_open(void) { return inotify_init1(IN_CLOEXEC); }
// A directory's watch: its descriptor (the one it already has, for a directory watched twice); -2 once
// `fs.inotify.max_user_watches` is used up (ENOSPC), which watch.kama names; -3 when `path` is no directory now (gone, or
// replaced by a file, since a walk read it); else -1 with errno.
static inline int32_t kama_watch_add(int32_t fd, const char* path) {
    const int wd = inotify_add_watch(fd, path, KAMA__WATCH_MASK);
    if (wd >= 0) return wd;
    return errno == ENOSPC ? -2 : errno == ENOENT || errno == ENOTDIR ? -3 : -1;
}
static inline int32_t kama_watch_rm(int32_t fd, int32_t wd) { return inotify_rm_watch(fd, wd); }
// One read of the queue, whole events, until `by` (0: none). Not a pipe's read: a read that fills less than the buffer
// can still leave events queued (the next one did not fit), and under the edge-triggered Poller no new edge would come
// for them, so the read is always tried before anything waits (kama_net_short's shortcut is not taken).
static inline ptrdiff_t kama_watch_read(int32_t fd, void** io, int32_t* mode, uint64_t by, uint8_t* buf, size_t n) {
    if (kama_net_ready(fd, io, mode, by) != 0) return -1;
    for (;;) {
        const ptrdiff_t got = kama_read(fd, buf, n);
        if (got >= 0) return got;
        if (!kama_net_retry(fd, *io, *mode, 1, by)) return -1;
    }
}
// The event at offset `at` of a read: its watch, mask and cookie, and where its name starts and how many bytes it has
// (0: the event is the watched directory's own). Answers the offset of the next. Read with memcpy, since the buffer is
// kama's and need not be aligned for `struct inotify_event`.
static inline int32_t kama_watch_entry(const uint8_t* buf, int32_t at, int32_t* wd, uint32_t* mask, uint32_t* cookie,
                                       int32_t* nameAt, int32_t* nameLen) {
    struct inotify_event e;
    memcpy(&e, buf + at, sizeof e);
    *wd = e.wd; *mask = e.mask; *cookie = e.cookie;
    *nameAt = at + (int32_t)sizeof e;
    *nameLen = (int32_t)(e.len ? strnlen((const char*)buf + *nameAt, e.len) : 0);   // the name is padded with NULs
    return at + (int32_t)(sizeof e + e.len);
}
// 1 when the file system holding `path` is one inotify accepts and that then reports nothing, not even this process's own
// writes: 9p, WSL's `/mnt/c` (measured). 0 otherwise, -1 with errno. NFS and SMB report what this machine does, so
// they are not refused (inotify(7) excludes only another machine's changes).
static inline int32_t kama_watch_unreported(const char* path) {
    struct statfs s;
    if (statfs(path, &s) != 0) return -1;
    return s.f_type == 0x01021997 ? 1 : 0;            // V9FS_MAGIC
}
#endif
#if defined(__APPLE__)
// ---- a file watcher on iOS (std::fs's Watcher, KR-281 decision 15) --------------------------------------------------
// iOS has no FSEvents, so the watcher is kqueue's: one kqueue per Watcher, itself waited on as a socket is (a kqueue is
// readable while it holds an event, so on a fiber it sits in the isolate's Poller), and an EVFILT_VNODE filter on one
// open descriptor per watched entry. A note names no entry, so watch.kama reads a directory again on its WRITE and
// names what changed from the inodes (`kama_watch_kq_dirnext`). Only the OS calls are here. macOS keeps FSEvents
// (KR-393); this compiles there unused.
static inline int32_t kama_watch_kq_open(void) {
    const int kq = kqueue();
    if (kq >= 0) fcntl(kq, F_SETFD, FD_CLOEXEC);
    return kq;
}
// An entry's descriptor, with `notes` asked of it and `stamp` carried back by each of its events: a descriptor closed
// and reused within one read is then not taken for the one before. O_EVTONLY listens only, so it never keeps a volume
// from unmounting; O_NONBLOCK keeps the open of a FIFO from waiting for a writer. -2 when the process has no descriptor
// left (EMFILE, ENFILE), which watch.kama names; -3 when `path` is gone; else -1 with errno.
static inline int32_t kama_watch_kq_add(int32_t kq, const char* path, uint32_t notes, uint64_t stamp) {
    const int fd = open(path, O_EVTONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == EMFILE || errno == ENFILE ? -2 : errno == ENOENT || errno == ENOTDIR ? -3 : -1;
    kama__kev ev;
    KAMA__KEV_SET(&ev, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, notes, 0, stamp);
    if (kama__kevent(kq, &ev, 1, NULL, 0, NULL) < 0) { const int e = errno; close(fd); errno = e; return -1; }
    return fd;
}
// Closing a descriptor takes its filter off the kqueue.
static inline void kama_watch_kq_rm(int32_t fd) { close(fd); }
// One read of the kqueue: the events it holds, at most `n` bytes of them, until `by` (0: none). Answers how many, or -1
// with errno (TimedOut). A kqueue cannot be made non-blocking (F_SETFL answers ENOTTY, measured on macOS and the iOS
// simulator), so it waits as `Poller.wait` does: a fiber parks on its registration in the isolate's Poller and looks
// again with no wait, a thread under a deadline polls it, and a thread with none blocks in the read itself.
static inline ptrdiff_t kama_watch_kq_read(int32_t kq, void** io, uint64_t by, uint8_t* buf, size_t n) {
    kama__kev ev[64];
    const int most = (int)(n / sizeof ev[0]) < 64 ? (int)(n / sizeof ev[0]) : 64;
    const struct timespec none = { 0, 0 };
    for (;;) {
        if (by && kama_now_mono_ns() >= by) { kama__net_fail(ETIMEDOUT); return -1; }
        int parks = 0;
#if defined(KAMA__OS_FIBERS)
        if (*io && !kama__net_mine(*io)) { kama__net_drop(*io); *io = NULL; }   // it moved here from another isolate
        if (!*io && kama__net_here() && !(*io = kama__net_open(kq))) return -1;
        parks = *io != NULL;
#endif
        const int got = kama__kevent(kq, NULL, 0, ev, most, parks || by ? &none : NULL);
        if (got > 0) { memcpy(buf, ev, (size_t)got * sizeof ev[0]); return got; }
        if (got < 0 && errno != EINTR) return -1;
        if (got == 0 && !kama__net_wait(kq, parks ? *io : NULL, 1, by)) return -1;
    }
}
// The `i`th event of a read: its descriptor, its notes and its stamp.
static inline void kama_watch_kq_entry(const uint8_t* buf, int32_t i, int32_t* fd, uint32_t* notes, uint64_t* stamp) {
    kama__kev e;
    memcpy(&e, buf + (size_t)i * sizeof e, sizeof e);
    *fd = (int32_t)e.ident; *notes = (uint32_t)e.fflags; *stamp = (uint64_t)e.udata;
}
// A directory's next entry, as kama_dirnext, with its inode and its kind (0 a file, 1 a directory, 2 anything else:
// a link, a FIFO, a socket, a device), read from the entry itself; a file system that leaves the type out is asked.
static inline kama_string kama_watch_kq_dirnext(void* dirp, uint64_t* ino, int32_t* kind) {
    struct dirent* e = readdir((DIR*)dirp);
    if (!e) { kama_string r; r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0; return r; }
    unsigned type = e->d_type;
    if (type == DT_UNKNOWN) {
        struct stat st;
        type = fstatat(dirfd((DIR*)dirp), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ? DT_UNKNOWN
             : S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_UNKNOWN;
    }
    *ino = (uint64_t)e->d_ino;
    *kind = type == DT_REG ? 0 : type == DT_DIR ? 1 : 2;
    return kama_string_from_raw((const uint8_t*)e->d_name, 0, (int32_t)strlen(e->d_name));
}
#endif
#if defined(_WIN32)
// Windows (KR-3 step 8, C6): an overlapped pipe end cannot be made synchronous (ReOpenFile and FileModeInformation are
// both refused on a pipe, measured), and ReadFile's documentation calls such a handle broken under a reader that passes
// no OVERLAPPED once two operations share it. So a handed-out end goes through a relay, as Rust's always does
// (`spawn_pipe_relay`, rust#95759): an anonymous pipe takes the end's place under the SAME descriptor number, which a
// saved `rawFd()` keeps naming, and a thread copies between it and the overlapped end until either side ends, then
// closes both, so end of file and a broken pipe pass through. Measured 3.5–5.3 GB/s, half a direct pipe and far past
// what a child takes. Where the relay cannot be made (no memory, no thread) the overlapped end is handed on as it is,
// which every measured reader handled (a C library's, findstr), since `intoDescriptor()` cannot fail.
#define KAMA__RELAY_BUF 65536
typedef struct kama__relay { HANDLE named, anon, ev; int toNamed, stop; uint8_t buf[KAMA__RELAY_BUF]; } kama__relay;
static inline BOOL kama__relay_op(HANDLE h, HANDLE ev, uint8_t* buf, DWORD n, int write, DWORD* done) {
    if (!ev) return write ? WriteFile(h, buf, n, done, NULL) : ReadFile(h, buf, n, done, NULL);   // the anonymous end
    OVERLAPPED ov; memset(&ov, 0, sizeof ov); ov.hEvent = ev;
    if (!(write ? WriteFile(h, buf, n, NULL, &ov) : ReadFile(h, buf, n, NULL, &ov)) && GetLastError() != ERROR_IO_PENDING)
        return FALSE;
    return GetOverlappedResult(h, &ov, done, TRUE);
}
static inline DWORD WINAPI kama__relay_run(LPVOID arg) {
    kama__relay* r = (kama__relay*)arg;
    const HANDLE from = r->toNamed ? r->anon : r->named, to = r->toNamed ? r->named : r->anon;
    const HANDLE fromEv = r->toNamed ? NULL : r->ev, toEv = r->toNamed ? r->ev : NULL;
    for (DWORD got = 0; !r->stop && kama__relay_op(from, fromEv, r->buf, KAMA__RELAY_BUF, 0, &got) && got > 0;) {
        DWORD put = 0;
        for (DWORD off = 0; off < got; off += put)
            if (!kama__relay_op(to, toEv, r->buf + off, got - off, 1, &put)) { r->stop = 1; break; }
    }
    CloseHandle(r->named); CloseHandle(r->anon); CloseHandle(r->ev);
    kama_free(r, sizeof *r, _Alignof(kama__relay));
    return 0;
}
static inline void kama__win_relay(int32_t fd, int parentWrites) {
    kama__relay* r = (kama__relay*)kama_alloc(sizeof *r, _Alignof(kama__relay));
    HANDLE rd = NULL, wr = NULL, named = NULL, ev = NULL;
    if (!r || !CreatePipe(&rd, &wr, NULL, KAMA__RELAY_BUF)
        || !DuplicateHandle(GetCurrentProcess(), (HANDLE)_get_osfhandle((int)fd), GetCurrentProcess(), &named, 0, FALSE,
                            DUPLICATE_SAME_ACCESS)
        || !(ev = CreateEventW(NULL, TRUE, FALSE, NULL))) {
        if (rd) CloseHandle(rd);
        if (wr) CloseHandle(wr);
        if (named) CloseHandle(named);
        if (r) kama_free(r, sizeof *r, _Alignof(kama__relay));
        return;
    }
    const HANDLE keep = parentWrites ? wr : rd;            // the anonymous end facing the program; the relay has the other
    r->named = named; r->anon = parentWrites ? rd : wr; r->ev = ev; r->toNamed = parentWrites; r->stop = 0;
    const int k = _open_osfhandle((intptr_t)keep, _O_BINARY | _O_NOINHERIT);
    const HANDLE th = k < 0 ? NULL : CreateThread(NULL, 64 << 10, kama__relay_run, r, CREATE_SUSPENDED | STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!th) {
        if (k >= 0) _close(k); else CloseHandle(keep);
        CloseHandle(named); CloseHandle(r->anon); CloseHandle(ev);
        kama_free(r, sizeof *r, _Alignof(kama__relay));
        return;
    }
    if (_dup2(k, (int)fd) == 0) (void)SetHandleInformation((HANDLE)_get_osfhandle((int)fd), HANDLE_FLAG_INHERIT, 0);   // KR-174
    else r->stop = 1;                                      // the end stays the overlapped one: the relay only cleans up
    _close(k);
    ResumeThread(th);
    CloseHandle(th);
}
#endif
// A pipe end kama made, handed out (`intoDescriptor`, `duplicateDescriptor`): released, blocking again, and never
// switched again, so a child handed it, or the duplicate, reads a blocking stream. Go's `File.Fd()` does the same, and
// tokio's `ChildStdout` into a `Stdio`. The `File`'s own later calls on a fiber wait as an inherited stream's do, so it
// still parks; a read socket has `MSG_DONTWAIT` for this instead, and a pipe's `read` has no such flag. On Windows the
// end goes through a relay instead (above), and the `File`'s later calls are an anonymous pipe's, which hold the thread.
static inline void kama_file_settle(int32_t fd, void** io, int32_t* mode) {
#if !defined(_WIN32)
    kama_net_settle(fd, *io, *mode);
#else
    if (*mode & KAMA_FILE_OURS) kama__win_relay(fd, (*mode & KAMA_FILE_WRITES) != 0);
    if (*io) CloseHandle((HANDLE)*io);                     // the end's event: its operations are the relay's now
#endif
    *io = NULL;
    *mode &= ~(KAMA_FILE_OURS | KAMA_FILE_WRITES | KAMA_NET_KAMA_NB);
}

// `Process.wait()`: on a fiber the wait parks on the child's exit, a pidfd on Linux and EVFILT_PROC on macOS and the
// BSDs; where neither can watch it (an older kernel, a seccomp filter, any other target) it looks again after a pause
// that doubles from 1 ms to 64 ms. Nothing process-wide is installed: no SIGCHLD handler for a host or a library to
// collide with. On Windows the fiber parks on the process handle itself, through a wait completion packet into its
// scheduler's port (KR-3 step 8, C7), and the reap after it finds the child gone. Off a fiber, the blocking wait.
// kama_proc_wait's answers, the child's CPU time included.
static inline int32_t kama_proc_wait_parked(ptrdiff_t handle, int32_t* outStatus, int64_t* outUser, int64_t* outSys) {
#if defined(KAMA__OS_FIBERS) && !defined(_WIN32)
    if (kama__net_here()) {
        for (int32_t attempt = 0;; attempt++) {
            const int32_t r = kama_proc_wait(handle, outStatus, WNOHANG, outUser, outSys);
            if (r != 0) return r;
            if (kama__proc_park((int)handle) != 0) kama_sleep_ns((uint64_t)1000000 << (attempt < 6 ? attempt : 6));
        }
    }
#elif defined(KAMA__OS_FIBERS)
    if (kama__net_here()) (void)kama__handle_park((void*)handle, 0);   // -1: nothing here can watch it, so the wait blocks
#endif
    return kama_proc_wait(handle, outStatus, 0, outUser, outSys);
}

#if defined(_WIN32)
// `Command.run()`'s capture on Windows (KR-3 step 8, C7), with no thread for stderr: both pipes are kama's overlapped ends
// (kama_pipe), read by operations that share one manual-reset event, so a thread and a fiber run this same loop and only
// the wait differs (kama__win_await: parked on a fiber, the event's own wait on a thread). Before a wait the event is
// reset and then both operations are looked at, so a completion is either seen by the look or sets the event again:
// none is missed and no wait wakes on a stale signal. A read the kernel still owns is cancelled and waited out before
// any buffer is freed. Each stream fills its own buffer, 64 KiB doubling, the caller freeing it with the capacity.
static inline int32_t kama__capture_win(int32_t outFd, int32_t errFd,
                                        uint8_t** outBuf, size_t* outLen, size_t* outCap,
                                        uint8_t** errBuf, size_t* errLen, size_t* errCap) {
    const HANDLE h[2] = { outFd >= 0 ? (HANDLE)_get_osfhandle((int)outFd) : INVALID_HANDLE_VALUE,
                          errFd >= 0 ? (HANDLE)_get_osfhandle((int)errFd) : INVALID_HANDLE_VALUE };
    uint8_t* buf[2] = { NULL, NULL };
    size_t len[2] = { 0, 0 }, cap[2] = { 0, 0 };
    int done[2] = { outFd < 0, errFd < 0 }, pending[2] = { 0, 0 };   // a stream not captured (KR-171) is done at once
    OVERLAPPED ov[2];
    DWORD err = 0;
    const HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ev) { kama__os_fail(GetLastError(), ENOMEM); return -1; }
    while (!err && (!done[0] || !done[1])) {
        for (int i = 0; i < 2 && !err; i++) {
            if (done[i] || pending[i]) continue;
            if (len[i] == cap[i]) {
                const size_t nc = cap[i] ? cap[i] * 2 : 65536;
                uint8_t* nb = (uint8_t*)kama_alloc(nc, 1);
                if (!nb) { err = ERROR_NOT_ENOUGH_MEMORY; break; }
                if (len[i]) kama_copy(nb, buf[i], len[i]);
                if (buf[i]) kama_free(buf[i], cap[i], 1);
                buf[i] = nb; cap[i] = nc;
            }
            memset(&ov[i], 0, sizeof ov[i]); ov[i].hEvent = ev;
            if (ReadFile(h[i], buf[i] + len[i], kama__io_count(cap[i] - len[i]), NULL, &ov[i])) pending[i] = 1;
            else { const DWORD e = GetLastError(); if (e == ERROR_IO_PENDING) pending[i] = 1; else if (e == ERROR_BROKEN_PIPE) done[i] = 1; else err = e; }
        }
        if (err) break;
        ResetEvent(ev);
        int seen = 0;
        for (int i = 0; i < 2 && !err; i++) {
            if (!pending[i] || !HasOverlappedIoCompleted(&ov[i])) continue;
            DWORD got = 0;
            pending[i] = 0; seen = 1;
            if (GetOverlappedResult(h[i], &ov[i], &got, FALSE)) { if (got) len[i] += got; else done[i] = 1; }
            else if (GetLastError() == ERROR_BROKEN_PIPE) done[i] = 1;      // the child closed this end: end of file
            else err = GetLastError();
        }
        if (!err && !seen && (pending[0] || pending[1])) (void)kama__win_await(ev, 0);
    }
    for (int i = 0; i < 2; i++) if (pending[i]) CancelIoEx(h[i], &ov[i]);
    while (pending[0] || pending[1]) {
        ResetEvent(ev);
        for (int i = 0; i < 2; i++) if (pending[i] && HasOverlappedIoCompleted(&ov[i])) pending[i] = 0;
        if (pending[0] || pending[1]) WaitForSingleObject(ev, INFINITE);
    }
    CloseHandle(ev);
    if (err) {
        for (int i = 0; i < 2; i++) if (buf[i]) kama_free(buf[i], cap[i], 1);
        kama__os_fail(err, err == ERROR_NOT_ENOUGH_MEMORY ? ENOMEM : EIO);
        return -1;
    }
    *outBuf = buf[0]; *outLen = len[0]; *outCap = cap[0];
    *errBuf = buf[1]; *errLen = len[1]; *errCap = cap[1];
    return 0;
}
#endif
// `Command.run()`'s capture: on a fiber both pipes are read as they fill, and the wait between parks on a Poller of
// the two, nested in the scheduler's queue as `Poller.wait` is. Off a fiber, kama_capture2. Windows: above.
static inline int32_t kama_capture2_parked(int32_t outFd, int32_t errFd,
                                           uint8_t** outBuf, size_t* outLen, size_t* outCap,
                                           uint8_t** errBuf, size_t* errLen, size_t* errCap) {
#if defined(_WIN32)
    return kama__capture_win(outFd, errFd, outBuf, outLen, outCap, errBuf, errLen, errCap);
#else
#if defined(KAMA__OS_FIBERS)
    if (kama__net_here()) {
        const int fds[2] = { (int)outFd, (int)errFd };
        uint8_t* buf[2] = { NULL, NULL };
        size_t len[2] = { 0, 0 }, cap[2] = { 0, 0 };
        int done[2] = { outFd < 0, errFd < 0 };
        void* ph = kama_poller_create();
        void* eh = kama_poll_events_new(2);
        void* io = NULL;
        int err = (ph && eh) ? 0 : ENOMEM;
        for (int i = 0; !err && i < 2; i++)
            if (!done[i] && (kama_set_nonblocking(fds[i], 1) != 0 || kama_poller_add(ph, fds[i], 1, (uint64_t)i + 1) != 0)) err = errno;
        while (!err && (!done[0] || !done[1])) {
            for (int i = 0; !err && i < 2; i++)
                while (!done[i]) {
                    const ptrdiff_t r = kama__capture_read(fds[i], &buf[i], &len[i], &cap[i]);
                    if (r == 0) done[i] = 1;                                    // EOF: the child closed this end
                    else if (r < 0 && errno != EINTR) { if (errno != EAGAIN) err = errno; break; }
                }
            if (!err && (!done[0] || !done[1]) && kama__poller_wait_parked(ph, eh, -1, &io) < 0 && errno != EINTR) err = errno;
            if (!err && kama__net_ending()) err = ECANCELED;   // the isolate's landing (KR-502): released below first
        }
        kama_net_release(io);
        if (ph) kama_poller_free(ph);
        if (eh) kama_poll_events_free(eh);
        for (int i = 0; i < 2; i++) if (fds[i] >= 0) (void)kama_set_nonblocking(fds[i], 0);
        if (err) {
            for (int i = 0; i < 2; i++) if (buf[i]) kama_free(buf[i], cap[i], 1);
            kama__net_leave();
            errno = err;
            return -1;
        }
        *outBuf = buf[0]; *outLen = len[0]; *outCap = cap[0];
        *errBuf = buf[1]; *errLen = len[1]; *errCap = cap[1];
        return 0;
    }
#endif
    return kama_capture2(outFd, errFd, outBuf, outLen, outCap, errBuf, errLen, errCap);
#endif
}

// ---- the secure heap (std::memory::SecureHeap, KR-522) --------------------------------------------------------------
// One process-wide pool of pages that are LOCKED, so the OS never writes them to swap, and EXCLUDED from core dumps,
// cut into blocks by a buddy allocator under one lock (OpenSSL's secure heap has the same shape).
//   - A chunk is max(16 KiB, page): one mapping with a guard page at each end, locked and excluded when it is made,
//     and kept for the life of the process. The first one is made on first use, so a program that holds no secret
//     locks nothing. A block larger than a chunk gets a locked, excluded mapping of its own, unmapped when freed.
//   - A lock the OS refuses is retried once after raising the limit as far as an unprivileged process may: the soft
//     RLIMIT_MEMLOCK up to the hard one on POSIX, the working set's minimum and maximum on Windows. Past that, and on
//     any exclusion the OS refuses, the chunk is not made and the allocation answers NULL: a block is never handed
//     out unlocked.
//   - Exclusion: MADV_DONTDUMP (and MADV_DONTFORK: a child kama forks execs at once) on Linux and Android,
//     MAP_NOCORE on FreeBSD, MAP_CONCEAL on OpenBSD, WerRegisterExcludedMemoryBlock on Windows (512 blocks a process,
//     so one per chunk, never one per secret). macOS and iOS have no exclusion; SPEC says so.
//   - Every block is wiped before it goes back to the pool, and a block on a free list is zero but for its two link
//     words, which are cleared as it leaves the list: every block is handed out zeroed.
// Not on wasm (nothing there can lock: std refuses SecureHeap by name), on bare metal (nothing pages or dumps there:
// std's SecureHeap is the wiped heap) or in the console's Win32, whose partition has no VirtualLock.
#if !defined(__EMSCRIPTEN__) && !defined(KAMA_TARGET_EMBEDDED) && (!defined(_WIN32) || KAMA__WIN_DESKTOP)
#define KAMA__SECURE 1
#if defined(_WIN32)
#include <werapi.h>       // WerRegisterExcludedMemoryBlock
#define KAMA__SECURE_LOCK_T    SRWLOCK
#define KAMA__SECURE_LOCK_INIT SRWLOCK_INIT
#else
#include <sys/mman.h>     // mmap, mprotect, mlock, madvise
#include <pthread.h>      // the pool's lock
#include <unistd.h>       // sysconf(_SC_PAGESIZE)
#define KAMA__SECURE_LOCK_T    pthread_mutex_t
#define KAMA__SECURE_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#endif
#define KAMA__SECURE_MIN    16   // the smallest block: room for its two link words while it is free
#define KAMA__SECURE_ORDERS 16   // block sizes 16 B .. 512 KiB, so a chunk fits any page up to 512 KiB
typedef struct kama__secure_link { struct kama__secure_link* next; struct kama__secure_link* prev; } kama__secure_link;
typedef struct kama__secure_chunk {
    struct kama__secure_chunk* next;
    unsigned char* base;
    unsigned char free[];         // one bit per node of the chunk's buddy tree, set while that block is on a free list
} kama__secure_chunk;
typedef struct kama__secure_pool {
    KAMA__SECURE_LOCK_T lock;
    size_t page, chunk;           // 0 until first use
    unsigned top;                 // a whole chunk's order
    kama__secure_chunk* chunks;
    kama__secure_link* lists[KAMA__SECURE_ORDERS];
} kama__secure_pool;
#define KAMA__SECURE_POOL_INIT { KAMA__SECURE_LOCK_INIT, 0, 0, 0, NULL, { NULL } }
// One definition, in the entry TU (kama.cemit.cpp emits it), as the reaper's park.
extern kama__secure_pool kama__secure;

#if defined(_WIN32)
static inline void kama__secure_take(void) { AcquireSRWLockExclusive(&kama__secure.lock); }
static inline void kama__secure_drop(void) { ReleaseSRWLockExclusive(&kama__secure.lock); }
static inline size_t kama__secure_page(void) { SYSTEM_INFO si; GetSystemInfo(&si); return (size_t)si.dwPageSize; }
// Raise the working set's minimum and maximum by `len`, Microsoft's documented way to lock more: an unprivileged
// process raised it to 200 MiB (measured 2026-12-13; 44 pages lock by default).
static inline int kama__secure_raise(size_t len) {
    SIZE_T mn = 0, mx = 0;
    if (!GetProcessWorkingSetSize(GetCurrentProcess(), &mn, &mx)) return 0;
    return SetProcessWorkingSetSize(GetCurrentProcess(), mn + len, mx + len) != 0;
}
#else
#if defined(__linux__)
#  if !defined(MADV_DONTDUMP)
#    define MADV_DONTDUMP 16
#  endif
#  if !defined(MADV_DONTFORK)
#    define MADV_DONTFORK 10
#  endif
#endif
static inline void kama__secure_take(void) { pthread_mutex_lock(&kama__secure.lock); }
static inline void kama__secure_drop(void) { pthread_mutex_unlock(&kama__secure.lock); }
static inline size_t kama__secure_page(void) { return (size_t)sysconf(_SC_PAGESIZE); }
// Raise the soft RLIMIT_MEMLOCK to the hard one, all an unprivileged process may (Botan does the same). 0 when there
// is nothing to raise: soft = hard is the default on Linux (64 MiB) and on Android (64 KiB for every app).
static inline int kama__secure_raise(size_t len) {
    (void)len;
    struct rlimit r;
    if (getrlimit(RLIMIT_MEMLOCK, &r) != 0 || r.rlim_cur == r.rlim_max) return 0;
    r.rlim_cur = r.rlim_max;
    return setrlimit(RLIMIT_MEMLOCK, &r) == 0;
}
#endif
// `len` bytes between two guard pages, kept out of core dumps and locked; NULL if the OS refuses any of it. One body
// with an arm per OS, so a no-heap refusal names every arm's mapping call (the scan reads them all).
static inline unsigned char* kama__secure_map(size_t len) {
    const size_t page = kama__secure.page;
#if defined(_WIN32)
    unsigned char* r = (unsigned char*)VirtualAlloc(NULL, len + 2 * page, MEM_RESERVE, PAGE_NOACCESS);
    if (!r) return NULL;
    unsigned char* p = r + page;  // the guard pages stay reserved and never committed: a touch faults
    if (!VirtualAlloc(p, len, MEM_COMMIT, PAGE_READWRITE)) { VirtualFree(r, 0, MEM_RELEASE); return NULL; }
    if (FAILED(WerRegisterExcludedMemoryBlock(p, (DWORD)len))) { VirtualFree(r, 0, MEM_RELEASE); return NULL; }
    if (!VirtualLock(p, len)
        && (GetLastError() != ERROR_WORKING_SET_QUOTA || !kama__secure_raise(len) || !VirtualLock(p, len))) {
        WerUnregisterExcludedMemoryBlock(p);
        VirtualFree(r, 0, MEM_RELEASE);
        return NULL;
    }
    return p;
#else
    int flags = MAP_PRIVATE | MAP_ANON;
#if defined(MAP_CONCEAL)
    flags |= MAP_CONCEAL;         // OpenBSD: out of core dumps
#elif defined(MAP_NOCORE)
    flags |= MAP_NOCORE;          // FreeBSD: the same
#endif
    unsigned char* r = (unsigned char*)mmap(NULL, len + 2 * page, PROT_NONE, flags, -1, 0);
    if (r == (unsigned char*)MAP_FAILED) return NULL;
    unsigned char* p = r + page;  // the guard pages stay PROT_NONE
    int bad = mprotect(p, len, PROT_READ | PROT_WRITE) != 0;
#if defined(__linux__)
    bad = bad || madvise(p, len, MADV_DONTDUMP) != 0 || madvise(r, len + 2 * page, MADV_DONTFORK) != 0;
#endif
    bad = bad || (mlock(p, len) != 0 && (!kama__secure_raise(len) || mlock(p, len) != 0));
    if (bad) { munmap(r, len + 2 * page); return NULL; }
    return p;
#endif
}
static inline void kama__secure_unmap(unsigned char* p, size_t len) {
    kama_wipe(p, len);
#if defined(_WIN32)
    VirtualUnlock(p, len);
    WerUnregisterExcludedMemoryBlock(p);
    VirtualFree(p - kama__secure.page, 0, MEM_RELEASE);
#else
    munlock(p, len);
    munmap(p - kama__secure.page, len + 2 * kama__secure.page);
#endif
}

// The block size for a request no larger than a chunk, a power of two of at least KAMA__SECURE_MIN; a buddy block is
// aligned to its size within a page-aligned chunk, so any `align` up to the page is met.
static inline size_t kama__secure_size(size_t bytes, size_t align) {
    size_t need = bytes > align ? bytes : align, s = KAMA__SECURE_MIN;
    while (s < need) s <<= 1;
    return s;
}
static inline unsigned kama__secure_order(size_t size) { unsigned k = 0; while (((size_t)KAMA__SECURE_MIN << k) < size) k++; return k; }
static inline kama__secure_chunk* kama__secure_owner(const unsigned char* p) {
    for (kama__secure_chunk* c = kama__secure.chunks; c; c = c->next)
        if (p >= c->base && p < c->base + kama__secure.chunk) return c;
    return NULL;
}
static inline size_t kama__secure_bit(unsigned k, size_t off) {
    return ((size_t)1 << (kama__secure.top - k)) - 1 + (off >> (k + 4));
}
static inline int kama__secure_is_free(kama__secure_chunk* c, unsigned k, size_t off) {
    const size_t b = kama__secure_bit(k, off);
    return (c->free[b >> 3] >> (b & 7)) & 1;
}
static inline void kama__secure_push(kama__secure_chunk* c, unsigned k, size_t off) {
    kama__secure_link* l = (kama__secure_link*)(c->base + off);
    l->prev = NULL;
    l->next = kama__secure.lists[k];
    if (l->next) l->next->prev = l;
    kama__secure.lists[k] = l;
    const size_t b = kama__secure_bit(k, off);
    c->free[b >> 3] = (unsigned char)(c->free[b >> 3] | (1u << (b & 7)));
}
static inline void kama__secure_unlink(kama__secure_chunk* c, unsigned k, size_t off) {
    kama__secure_link* l = (kama__secure_link*)(c->base + off);
    if (l->prev) l->prev->next = l->next; else kama__secure.lists[k] = l->next;
    if (l->next) l->next->prev = l->prev;
    l->next = NULL; l->prev = NULL;   // the block is now zero throughout
    const size_t b = kama__secure_bit(k, off);
    c->free[b >> 3] = (unsigned char)(c->free[b >> 3] & ~(1u << (b & 7)));
}
// A new chunk, pushed whole onto the top list. 0 when the OS refuses it.
static inline int kama__secure_grow(void) {
    const size_t bits = (size_t)2 << kama__secure.top;            // nodes in the tree, rounded up
    kama__secure_chunk* c = (kama__secure_chunk*)kama_alloc(sizeof(kama__secure_chunk) + bits / 8, _Alignof(kama__secure_chunk));
    if (!c) return 0;
    c->base = kama__secure_map(kama__secure.chunk);
    if (!c->base) { kama_free(c, sizeof(kama__secure_chunk) + bits / 8, _Alignof(kama__secure_chunk)); return 0; }
    for (size_t i = 0; i < bits / 8; i++) c->free[i] = 0;
    c->next = kama__secure.chunks;
    kama__secure.chunks = c;
    kama__secure_push(c, kama__secure.top, 0);
    return 1;
}
static inline void* kama_secure_alloc(size_t bytes, size_t align) {
    void* out = NULL;
    kama__secure_take();
    if (!kama__secure.page) {
        kama__secure.page = kama__secure_page();
        kama__secure.chunk = kama__secure.page > 16384 ? kama__secure.page : 16384;
        kama__secure.top = kama__secure_order(kama__secure.chunk);
    }
    if (align > kama__secure.page || kama__secure.top >= KAMA__SECURE_ORDERS || bytes > (size_t)-1 / 2) {
        // refused: a page-aligned block is all a pool of pages can promise
    } else if (bytes > kama__secure.chunk) {
        out = kama__secure_map((bytes + kama__secure.page - 1) / kama__secure.page * kama__secure.page);
    } else {
        const unsigned k = kama__secure_order(kama__secure_size(bytes, align));
        unsigned j = k;
        while (j <= kama__secure.top && !kama__secure.lists[j]) j++;
        if (j > kama__secure.top && kama__secure_grow()) j = kama__secure.top;
        if (j <= kama__secure.top) {
            unsigned char* b = (unsigned char*)kama__secure.lists[j];
            kama__secure_chunk* c = kama__secure_owner(b);
            const size_t off = (size_t)(b - c->base);
            kama__secure_unlink(c, j, off);
            while (j > k) { j--; kama__secure_push(c, j, off + ((size_t)KAMA__SECURE_MIN << j)); }
            out = b;
        }
    }
    kama__secure_drop();
    return out;
}
static inline void kama_secure_free(void* p, size_t bytes, size_t align) {
    if (!p) return;
    kama__secure_take();
    if (bytes > kama__secure.chunk) {
        kama__secure_unmap((unsigned char*)p, (bytes + kama__secure.page - 1) / kama__secure.page * kama__secure.page);
    } else {
        const size_t size = kama__secure_size(bytes, align);
        kama_wipe(p, size);
        kama__secure_chunk* c = kama__secure_owner((unsigned char*)p);
        unsigned k = kama__secure_order(size);
        size_t off = (size_t)((unsigned char*)p - c->base);
        while (k < kama__secure.top) {   // merge with a free buddy of the same size, as far as it goes
            const size_t buddy = off ^ ((size_t)KAMA__SECURE_MIN << k);
            if (!kama__secure_is_free(c, k, buddy)) break;
            kama__secure_unlink(c, k, buddy);
            if (buddy < off) off = buddy;
            k++;
        }
        kama__secure_push(c, k, off);
    }
    kama__secure_drop();
}
#endif  // the secure heap

#if defined(KAMA__OS_FIBERS)
#include "kama_sched.h"
#endif

#endif  // KAMA_OS_H
