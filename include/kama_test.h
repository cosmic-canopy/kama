#ifndef KAMA_TEST_H
#define KAMA_TEST_H

// The program's side of `kama test` (KR-747). The command builds one program that holds every test, and starts it once
// for each, with one word ahead of the program's own arguments: `--kama-test=<token>:<n>[,<n>…]`. `main` takes the word
// out before anything reads the arguments, runs the tests it names, and says where it is with lines of its own among
// what the test prints: a 0x1E byte, the token, and `begin <n>`, `ok <n>` or `failed <n> <why>`. The token is new on each
// run, so no text a test prints is taken for one, and a test that ends the program halfway has a `begin` with no `ok`.
//
// Only a test build includes this. The system headers come before kama_runtime.h, which declares what it uses of them
// itself, for the reason kama_log.h gives.
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#include "kama_runtime.h"

typedef struct kama_test_state {
    const char* token;     // not terminated: `tokenLen` bytes
    size_t      tokenLen;
    const char* rest;      // the numbers not reached yet
    int         at;        // the test that is running, -1 before the first and after the last
    int         failed;    // ...and whether it has said it failed
    int         fd;        // where the reports go: a copy, so a test that moves its own output does not move them
} kama_test_state;
extern kama_test_state kama__test;   // one per program, beside `main`

static inline void kama__test_say(const char* what, const char* why, size_t whyLen) {
    char b[1024]; size_t p = 0;
    b[p++] = 0x1E;
    for (size_t i = 0; i < kama__test.tokenLen && p < 64; ++i) b[p++] = kama__test.token[i];
    p += (size_t)snprintf(b + p, 40, " %s %d", what, kama__test.at);
    if (why) {
        b[p++] = ' ';
        for (size_t i = 0; i < whyLen && p < sizeof b - 1; ++i) b[p++] = why[i] == '\n' || why[i] == '\r' ? ' ' : why[i];
    }
    b[p++] = '\n';
    (void)kama_raw_write(kama__test.fd, b, p);
}

#if defined(_WIN32)
// `args()` reads the OS's own command line, not `argv` (kama__argv_ensure), so the word leaves that too: it is the first
// after the program's name, and holds no quote and no space.
static inline void kama__test_drop_word(void) {
    extern wchar_t* __stdcall GetCommandLineW(void);
    wchar_t* w = GetCommandLineW();
    if (!w) return;
    if (*w == L'"') { ++w; while (*w && *w != L'"') ++w; if (*w) ++w; }
    else while (*w && *w != L' ' && *w != L'\t') ++w;
    wchar_t* from = w;
    while (*from == L' ' || *from == L'\t') ++from;
    while (*from && *from != L' ' && *from != L'\t') ++from;
    while ((*w++ = *from++)) { }
}
#endif

// Before anything else in `main`: the word, out of the arguments.
static inline void kama_test_init(int* argc, char** argv) {
    static const char lead[] = "--kama-test=";
    kama__test.at = -1; kama__test.fd = 2; kama__test.rest = "";
    if (*argc < 2 || strncmp(argv[1], lead, sizeof lead - 1) != 0) return;
    kama__test.token = argv[1] + sizeof lead - 1;
    kama__test.tokenLen = strcspn(kama__test.token, ":");
    kama__test.rest = kama__test.token + kama__test.tokenLen;
    if (*kama__test.rest) ++kama__test.rest;
    for (int i = 1; i + 1 < *argc; ++i) argv[i] = argv[i + 1];
    argv[--*argc] = 0;
#if defined(_WIN32)
    kama__test_drop_word();
    const int copy = _dup(2);
    if (copy >= 0) { (void)_setmode(copy, 0x8000); kama__test.fd = copy; }   // _O_BINARY, as `main` sets the others
    (void)setvbuf(stdout, 0, _IONBF, 0);
#else
    const int copy = fcntl(2, F_DUPFD_CLOEXEC, 64);   // high, so the first descriptor a test opens is the one it would be
    if (copy >= 0) kama__test.fd = copy;
    // C code's `printf` into a file waits for a full buffer, which a test that aborts never writes.
    (void)setvbuf(stdout, 0, _IOLBF, BUFSIZ);
#endif
}

// The next test to run, or -1: the one before it ended well unless it said otherwise.
static inline int32_t kama_test_next(void) {
    if (kama__test.at >= 0 && !kama__test.failed) { (void)fflush(stdout); kama__test_say("ok", 0, 0); }
    kama__test.at = -1; kama__test.failed = 0;
    const char* s = kama__test.rest;
    if (*s < '0' || *s > '9') return -1;
    int n = 0;
    while (*s >= '0' && *s <= '9') n = n * 10 + (*s++ - '0');
    if (*s == ',') ++s;
    kama__test.rest = s;
    kama__test.at = n;
    kama__test_say("begin", 0, 0);
    return n;
}

// The test that is running answered an `Err`: `why` is what the error says of itself.
static inline void kama_test_failed(const kama_string* why) {
    (void)fflush(stdout);
    kama__test.failed = 1;
    kama__test_say("failed", why->kama_data ? why->kama_data : "", why->kama_len);
}
// ...in a program that may not allocate, where the error cannot say it.
static inline void kama_test_failed_unsaid(void) {
    (void)fflush(stdout);
    kama__test.failed = 1;
    kama__test_say("failed", "", 0);
}
#endif
