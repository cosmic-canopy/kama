#ifndef KAMA_TEST_H
#define KAMA_TEST_H

// The program's side of `kama test` (KR-747). The command builds one program that holds every test, and starts it once
// for each, with one word ahead of the program's own arguments: `--kama-test=<n>[,<n>…]:<file>`. It names more than one
// test when they share a fixture's value, and a number behind a `+` is one whose `unless:` an earlier process asked. `main`
// takes the word out before anything reads the arguments, runs the tests it names, and says where it is in the file. That
// file is the runner's and not what the tests print to, so no text of a test's is taken for a report, and none is lost with
// what a process the test started does to its output. A report is a line, `<word> <test> <ms> <at> <length>`: the
// milliseconds since the program began, how much the tests had printed by then, and how many bytes of the word's own text
// follow the line. In a page there is no such file, and the page's script takes each report to the runner, which counts what
// was printed (src/webrun/test.js). The words, in the order a test meets them:
//   ask            its `unless:` function is asked, before any value is made
//   skip <why>     ...and gave a reason: the test does not run
//   make           its fixture is called
//   unmade <why>   ...and returned an `Err`: none of the tests runs
//   begin          the test itself
//   failed <why>   ...returned an `Err`: the tests after it are left for another process
//   drop           the last one that had the value is over, and the value goes
//   ok             it ended, and what was made for it alone is gone
// A test that ends the program halfway has a `begin` with no `ok`. A panic that no `@onPanic` region recovers says so
// itself, at any of them:
//   panic <why>    its message
//   place <where>  ...and `file:line`, when the build has locations
//
// Only a test build includes this. The system headers come before kama_runtime.h, which declares what it uses of them
// itself, for the reason kama_log.h gives.
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten.h>
#else
#include <time.h>
#include <unistd.h>
#endif
#include "kama_runtime.h"

typedef struct kama_test_state {
    char*       rest;      // the numbers not reached yet, in the argument itself: a skipped one is struck out there
    char*       asked;     // ...and how far the `unless:` functions have been asked
    int         at;        // the test the reports are about, -1 before the first
    int         failed;    // ...and whether it, or its fixture, has said it failed
    int         say;       // where the reports go, -1 in a program started by hand
    int         out;       // what the tests print to: a copy, so a test that moves its own output does not move this
    int         busy;      // one report at a time: an isolate's panic can come beside one
    int         panicked;
    uint64_t    began;     // the program, in milliseconds by the monotonic clock
} kama_test_state;
extern kama_test_state kama__test;   // one per program, beside `main`

static inline uint64_t kama__test_ms(void) {
#if defined(_WIN32)
    extern unsigned long long __stdcall GetTickCount64(void);
    return GetTickCount64();
#elif defined(__EMSCRIPTEN__)
    return (uint64_t)emscripten_get_now();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
#endif
}
#if defined(__EMSCRIPTEN__)
extern void kama_test_page_say(const char* head, const char* text, size_t len);
static inline void kama__test_say(const char* what, const char* why, size_t whyLen) {
    char b[64];
    if (kama__test.say < 0) return;
    // No turn is waited for, as below: the page runs one report at a time, and waiting for a worker's here would stop it.
    (void)snprintf(b, sizeof b, "%s %d %llu", what, kama__test.at, (unsigned long long)(kama__test_ms() - kama__test.began));
    kama_test_page_say(b, why ? why : "", whyLen);
}
#else
static inline unsigned long long kama__test_printed(void) {
#if defined(_WIN32)
    const long long n = _filelengthi64(kama__test.out);
    return n < 0 ? 0 : (unsigned long long)n;
#else
    struct stat st;
    return fstat(kama__test.out, &st) == 0 && st.st_size > 0 ? (unsigned long long)st.st_size : 0;
#endif
}
static inline void kama__test_say(const char* what, const char* why, size_t whyLen) {
    char b[128];
    if (kama__test.say < 0) return;
    while (__atomic_exchange_n(&kama__test.busy, 1, __ATOMIC_ACQUIRE)) { }
    const int n = snprintf(b, sizeof b, "%s %d %llu %llu %llu\n", what, kama__test.at,
                           (unsigned long long)(kama__test_ms() - kama__test.began), kama__test_printed(),
                           (unsigned long long)whyLen);
    (void)kama_raw_write(kama__test.say, b, (size_t)n);
    if (whyLen) (void)kama_raw_write(kama__test.say, why, whyLen);
    __atomic_store_n(&kama__test.busy, 0, __ATOMIC_RELEASE);
}
#endif
// From the runtime, once no region recovers a panic: the first one is what ends the program.
static inline void kama_test_panicked(const kama_panic_info* i) {
    if (__atomic_exchange_n(&kama__test.panicked, 1, __ATOMIC_ACQ_REL)) return;
    kama__test_say("panic", i->kama_msg, i->kama_len);
    if (!i->kama_file || !*i->kama_file) return;
    char b[1024];
    const int n = snprintf(b, sizeof b, "%s:%d", i->kama_file, (int)i->kama_line);
    kama__test_say("place", b, n < (int)sizeof b ? (size_t)n : sizeof b - 1);
}

// Before anything else in `main`: the word, out of the arguments.
static inline void kama_test_init(int* argc, char** argv) {
    static const char lead[] = "--kama-test=";
    static char none[1];
    kama__test.at = kama__test.say = -1; kama__test.out = 2; kama__test.rest = kama__test.asked = none;
    kama__test.began = kama__test_ms();
    if (*argc < 2 || strncmp(argv[1], lead, sizeof lead - 1) != 0) return;
    kama__test.rest = kama__test.asked = argv[1] + sizeof lead - 1;
    char* file = strchr(kama__test.rest, ':');
    if (file) *file++ = 0;
    for (int i = 1; i + 1 < *argc; ++i) argv[i] = argv[i + 1];
    argv[--*argc] = 0;
#if defined(__EMSCRIPTEN__)
    kama__test.say = file ? 1 : -1;
#elif defined(_WIN32)
    // `args()` reads the OS's own command line, not `argv` (kama__argv_ensure), so the word leaves that too: it is the
    // first after the program's name, in quotes. The file's name is read there as well, since `argv` has it in the ANSI
    // code page.
    extern wchar_t* __stdcall GetCommandLineW(void);
    wchar_t* w = GetCommandLineW();
    if (*w == L'"') { ++w; while (*w && *w != L'"') ++w; if (*w) ++w; }
    else while (*w && *w != L' ' && *w != L'\t') ++w;
    wchar_t* from = w;
    while (*from && *from != L'"') ++from;
    if (*from) ++from;
    while (*from && *from != L':') ++from;
    if (*from) ++from;
    wchar_t* end = from;
    while (*end && *end != L'"') ++end;
    if (*end) *end++ = 0;
    kama__test.say = _wopen(from, _O_WRONLY | _O_APPEND | _O_CREAT | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
    while ((*w++ = *end++)) { }
    const int copy = _dup(2);
    if (copy >= 0) kama__test.out = copy;
    (void)setvbuf(stdout, 0, _IONBF, 0);
#else
    // High, so the first descriptor a test opens is the one it would be.
    const int say = file ? open(file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600) : -1;
    if (say >= 0) {
        kama__test.say = fcntl(say, F_DUPFD_CLOEXEC, 64);
        if (kama__test.say < 0) kama__test.say = say; else (void)close(say);
    }
    const int copy = fcntl(2, F_DUPFD_CLOEXEC, 64);
    if (copy >= 0) kama__test.out = copy;
    // C code's `printf` into a file waits for a full buffer, which a test that aborts never writes.
    (void)setvbuf(stdout, 0, _IOLBF, BUFSIZ);
#endif
}

// The next number at `*from`, which moves past it, or -1.
static inline int32_t kama__test_number(char** from) {
    char* s = *from;
    while (*s && (*s < '0' || *s > '9')) ++s;
    if (!*s) { *from = s; return -1; }
    int32_t n = 0;
    while (*s >= '0' && *s <= '9') n = n * 10 + (*s++ - '0');
    *from = s;
    return n;
}
// Before any test: each one in turn, for `main` to call its `unless:` function, or -1 when all have been asked.
static inline int32_t kama_test_asking(void) {
    for (;;) {
        const int asked = *kama__test.asked == ',' ? kama__test.asked[1] == '+' : *kama__test.asked == '+';
        const int32_t n = kama__test_number(&kama__test.asked);
        if (!asked) return kama__test.at = n;
    }
}
static inline void kama_test_ask(void) { kama__test_say("ask", 0, 0); }
static inline void kama_test_skip(const kama_string* why) {
    (void)fflush(stdout);
    kama__test_say("skip", why->kama_data ? why->kama_data : "", why->kama_len);
    for (char* s = kama__test.asked; s > kama__test.rest && s[-1] != ','; ) *--s = '-';
}
// The next test to run, or -1: at the end, or after one that failed. The one before it ended well.
static inline int32_t kama_test_next(void) {
    if (kama__test.failed) return -1;
    const int32_t n = kama__test_number(&kama__test.rest);
    if (n < 0) return -1;
    if (kama__test.at >= 0) { (void)fflush(stdout); kama__test_say("ok", 0, 0); }
    return kama__test.at = n;
}
static inline void kama_test_making(void) { kama__test_say("make", 0, 0); }
static inline void kama_test_begin(void) { kama__test_say("begin", 0, 0); }
static inline void kama_test_dropping(void) { (void)fflush(stdout); kama__test_say("drop", 0, 0); }
// ...and after everything: the last one's `ok`, held back until its fixture's value was gone.
static inline void kama_test_end(void) {
    if (kama__test.at < 0 || kama__test.failed) return;
    (void)fflush(stdout);
    kama__test_say("ok", 0, 0);
}

static inline void kama__test_err(const char* what, const kama_string* why) {
    (void)fflush(stdout);
    kama__test.failed = 1;
    kama__test_say(what, why && why->kama_data ? why->kama_data : "", why ? why->kama_len : 0);
}
// The test that is running answered an `Err`, or its fixture did: `why` is what the error says of itself.
static inline void kama_test_failed(const kama_string* why) { kama__test_err("failed", why); }
static inline void kama_test_unmade(const kama_string* why) { kama__test_err("unmade", why); }
// ...in a program that may not allocate, where the error cannot say it.
static inline void kama_test_failed_unsaid(void) { kama__test_err("failed", 0); }
static inline void kama_test_unmade_unsaid(void) { kama__test_err("unmade", 0); }

// ---- what the two sides of a failed `assert` were ---------------------------------------------------------------------
// A line each, `got = 7`, ahead of the failure's own, on the standard error stream that one goes to. A string is quoted and
// escaped, so a space or a newline at its end is there to see. Nothing here allocates: an `assert` may be anywhere.
static inline void kama__test_side(const char* side, const char* v, size_t n, char quote) {
    char b[512]; size_t p = 0;
    (void)fflush(stdout);
#define KAMA__TEST_PUT(c) do { if (p == sizeof b) { (void)kama_raw_write(2, b, p); p = 0; } b[p++] = (c); } while (0)
    for (; *side; ++side) KAMA__TEST_PUT(*side == '\n' ? ' ' : *side);
    KAMA__TEST_PUT(' '); KAMA__TEST_PUT('='); KAMA__TEST_PUT(' ');
    if (quote) KAMA__TEST_PUT(quote);
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)v[i];
        if (quote && (c == (unsigned char)quote || c == '\\' || c == '\n' || c == '\r' || c == '\t')) {
            KAMA__TEST_PUT('\\'); KAMA__TEST_PUT(c == '\n' ? 'n' : c == '\r' ? 'r' : c == '\t' ? 't' : (char)c);
        } else if (quote && (c < 0x20 || c == 0x7F)) {
            char u[8]; const int k = snprintf(u, sizeof u, "\\u{%x}", (unsigned)c);
            for (int j = 0; j < k; ++j) KAMA__TEST_PUT(u[j]);
        } else KAMA__TEST_PUT((char)c);
    }
    if (quote) KAMA__TEST_PUT(quote);
    KAMA__TEST_PUT('\n');
#undef KAMA__TEST_PUT
    (void)kama_raw_write(2, b, p);
}
static inline void kama__test_i64(const char* side, int64_t v) {
    char b[24]; kama__test_side(side, b, (size_t)snprintf(b, sizeof b, "%lld", (long long)v), 0);
}
static inline void kama__test_u64(const char* side, uint64_t v) {
    char b[24]; kama__test_side(side, b, (size_t)snprintf(b, sizeof b, "%llu", (unsigned long long)v), 0);
}
static inline void kama__test_f64(const char* side, double v) {
    char b[64]; kama__test_side(side, b, (size_t)kama__fmt_float_shortest(b, (int)sizeof b, v, 0), 0);
}
static inline void kama__test_f32(const char* side, float v) {
    char b[64]; kama__test_side(side, b, (size_t)kama__fmt_float_shortest(b, (int)sizeof b, (double)v, 1), 0);
}
static inline void kama__test_bool(const char* side, bool v) { kama__test_side(side, v ? "true" : "false", v ? 4 : 5, 0); }
#define kama_test_show_scalar(side, v) _Generic((v), bool: kama__test_bool, float: kama__test_f32, double: kama__test_f64, \
    unsigned int: kama__test_u64, unsigned long: kama__test_u64, unsigned long long: kama__test_u64, default: kama__test_i64)(side, v)
static inline void kama_test_show_char(const char* side, uint32_t c) {
    char b[4]; size_t n = 0;
    if (c < 0x80) b[n++] = (char)c;
    else {
        if (c < 0x800) b[n++] = (char)(0xC0 | (c >> 6));
        else {
            if (c < 0x10000) b[n++] = (char)(0xE0 | (c >> 12));
            else { b[n++] = (char)(0xF0 | (c >> 18)); b[n++] = (char)(0x80 | ((c >> 12) & 0x3F)); }
            b[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
        }
        b[n++] = (char)(0x80 | (c & 0x3F));
    }
    kama__test_side(side, b, n, '\'');
}
static inline void kama_test_show_string(const char* side, const kama_string* v) {
    kama__test_side(side, v->kama_data ? v->kama_data : "", v->kama_len, '"');
}
static inline void kama_test_show_text(const char* side, const kama_string* v) {   // what a `Formattable` says of itself
    kama__test_side(side, v->kama_data ? v->kama_data : "", v->kama_len, 0);
}
#endif
