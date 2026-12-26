#ifndef KAMA_ISOLATE_H
#define KAMA_ISOLATE_H

// The native isolate seam — spawn a top-level fn on a fresh OS thread with a MOVED-in argument
// bundle, and join it. Shared-nothing by construction: the entry takes ownership of the bundle, so
// no memory is aliased across the thread boundary (the whole M2 concurrency model in one header).
//
// A dedicated pay-for-what-you-use header (like kama_os.h / kama_app.h), pulled in only by a program
// that `extern "kama_isolate.h";`'s — NOT folded into kama_runtime.h, which must stay usable on the
// freestanding/MCU path where <pthread.h> does not exist. (And pthread_t is not void* on glibc, so
// the block-scoped-extern trick kama_runtime.h uses elsewhere would be unsafe here.)

#if defined(KAMA_TARGET_EMBEDDED)
// Bare metal (KR-341): one core is one isolate, since a module `static` is one plain C global there. The compiler
// refuses every form that would start a second (`spawn`, `parallel_spawn`, `parallel_for`) and `Isolate` is gated to
// hosted targets, so all this header keeps is `cpuCount()`, which is 1, and none of the thread machinery below.
static inline int kama_parfor_workers(void) { return 1; }
#else

// Windows threads are Win32's own on both ABIs (KR-462 decision 4), as Rust's std, Go and libuv start theirs: winpthreads
// is mingw's alone, so the MSVC ABI has none, and on mingw it committed an isolate's whole stated stack (64 idle isolates
// held 514.6 MB of private memory, and 4.4 MB once the size is a reservation). `_beginthreadex` is the CRT's start,
// which Microsoft names for a thread that calls the CRT.
#if defined(_WIN32)
#include <process.h>       /* _beginthreadex */
#else
#include <pthread.h>
#endif
#include <limits.h>        /* PTHREAD_STACK_MIN, UINT_MAX */
#include "kama_runtime.h"   /* kama_panic, kama_string_lit */
#include "kama_fiber.h"     /* the stack-overflow handler an isolate's thread arms as it starts; on Windows, CloseHandle */

#if defined(_WIN32)
// Declared rather than included, as below: <windows.h> belongs to kama_os.h. It matches its <windows.h> declaration.
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void* handle, unsigned long ms);
__declspec(dllimport) unsigned long __stdcall GetThreadId(void* thread);
__declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);
// Start `run(arg)` on a new thread whose stack RESERVES `stack` bytes (STACK_SIZE_PARAM_IS_A_RESERVATION): without the
// flag the size is what the thread commits up front. The thread's handle, or NULL when it could not start.
static inline void* kama__thread_start(unsigned (__stdcall *run)(void*), void* arg, size_t stack) {
    return (void*)_beginthreadex(NULL, (unsigned)stack, run, arg, 0x10000u /* STACK_SIZE_PARAM_IS_A_RESERVATION */, NULL);
}
#endif

// A spawned isolate: its thread, what the thread runs, and how its end reaches a fiber parked in its join (KR-3 step 6).
// The spawn allocates it and the join frees it, so its address is the handle — a held `Isolate` keeps it as its
// `UnsafePtr` — and the thread reads it to its last instruction, which is safe because the join frees it only once
// it has seen the thread exit.
typedef struct kama__isolate {
#if defined(_WIN32)
    void*     th;        /* the thread's HANDLE */
#else
    pthread_t th;
#endif
    void*   (*entry)(void*);
    void*     arg;
    size_t    stack;
    int32_t   done;      /* the entry has returned and its scheduler is gone: set by the thread, read by a parked join */
    void*     joiner;    /* the fiber parked in the join, or NULL */
    int32_t   waited;    /* the thread has been joined; the record below is final */
    int32_t   taken;     /* `joinResult()` has handed the panic out, so the handle's drop raises nothing (KR-502 D5) */
#if defined(KAMA_ONPANIC)
    kama_panic_end* end; /* how it ended, when its entry is its boundary (the record below), else NULL (kama_runtime.h) */
#endif
} kama__isolate;
typedef kama__isolate* kama_isolate_t;
#if defined(KAMA_ONPANIC)
// A boundary's handle and the record of the panic that ended it, in one block. Only a boundary keeps the record: at about
// 1.6 KiB it would be every isolate's, and through 0.9.1197 it was, so a pool whose blocks are 1 KiB started no isolate.
typedef struct { kama__isolate c; kama_panic_end end; } kama__isolate_bound;
#endif
// A handle's block, taken and given back with the same size and alignment, which a pool's `deallocate` is told.
static inline kama__isolate* kama__isolate_new(int bound) {
#if defined(KAMA_ONPANIC)
    if (bound) {
        kama__isolate_bound* b = (kama__isolate_bound*)kama_alloc(sizeof *b, _Alignof(kama__isolate_bound));
        if (!b) return NULL;
        b->end.seq = 0;   /* the record is fresh memory */
        b->c.end = &b->end;
        return &b->c;
    }
#endif
    (void)bound;
    kama__isolate* c = (kama__isolate*)kama_alloc(sizeof *c, _Alignof(kama__isolate));
#if defined(KAMA_ONPANIC)
    if (c) c->end = NULL;
#endif
    return c;
}
static inline void kama__isolate_free(kama__isolate* c) {
#if defined(KAMA_ONPANIC)
    if (c->end) { kama_free(c, sizeof(kama__isolate_bound), _Alignof(kama__isolate_bound)); return; }
#endif
    kama_free(c, sizeof *c, _Alignof(kama__isolate));
}

// The fiber half (KR-3 step 6, fibers.md decision 8): in a program that runs fibers, a join on an isolate with a
// scheduler parks the joining fiber — the root included, whose park runs the others — until the isolate has ended,
// instead of blocking the thread in `pthread_join`. The scheduler's half is defined in kama_sched.h, which this header
// includes at its end.
#if defined(KAMA_FIBERS) && !defined(__EMSCRIPTEN__)
#define KAMA__ISOLATE_FIBERS 1
static inline void kama__isolate_park(kama__isolate* c);    // on an isolate with a scheduler, park until `c` has ended
static inline void kama__isolate_ended(kama__isolate* c);   // `c`'s thread is done: wake a fiber parked in its join
#endif

// An isolate's stack is STATED, not the OS's. Left to `pthread_create(&t, NULL, …)` it was 512 KiB on
// macOS, 8 MiB with glibc and 128 KiB with musl — three answers to "how deep may this recursion go", so a
// program that worked on its main thread crashed in an isolate on two of them. It is the main thread's own
// size. Natively that is 8 MiB on a 64-bit target (Linux's and macOS's main thread; kama links Windows' up from
// 1 MiB to match) and 2 MiB on a 32-bit one, whose address space would not hold many 8 MiB reservations — and it
// is RESERVED, not committed: an isolate that never recurses deeply touches a few pages of it. On wasm it is
// whatever the main thread has, which is what an unsized pthread gets there (emscripten's `STACK_SIZE`, with
// `DEFAULT_PTHREAD_STACK_SIZE` unset): kama states 256 KiB, and a project that raises it in `emSettings` raises
// both. It stays small because every stack is carved out of the module's one fixed linear memory.
#if !defined(__EMSCRIPTEN__)
#if UINTPTR_MAX > 0xFFFFFFFFu
#define KAMA_ISOLATE_STACK ((size_t)8 << 20)
#else
#define KAMA_ISOLATE_STACK ((size_t)2 << 20)
#endif
#endif

// What a new isolate's thread is handed: its entry and bundle, and the stack it was given, which an overflow names.
// The thread arms the overflow handler (kama_fiber.h) before it runs any kama, so a recursion that outgrows the
// stack says "isolate stack overflow (8 MiB; `spawn(stack: …)` to raise it)" rather than dying of a bare SIGSEGV.
// wasm's stacks are emscripten's, so there the overflow handler is not armed. In a program with a boundary the thread
// also names its record, which the entry's boundary fills if a panic ends the isolate (KR-502 step 2).
static void* kama__isolate_run(void* p) {
    kama__isolate* c = (kama__isolate*)p;
#if defined(KAMA_ONPANIC)
    kama_isolate_end = c->end;
#endif
#if !defined(__EMSCRIPTEN__)
    kama__stack_isolate(c->stack);
#endif
    void* r = c->entry(c->arg);
#if !defined(__EMSCRIPTEN__)
    if (kama__fibers.schedEnd) kama__fibers.schedEnd();   // an isolate that ran fibers frees its scheduler and poller
#endif
#if defined(KAMA__ISOLATE_FIBERS)
    kama__isolate_ended(c);
#endif
    return r;
}
#if defined(_WIN32)
static unsigned __stdcall kama__isolate_run_win(void* p) { (void)kama__isolate_run(p); return 0; }
#endif

// The stack a `stack`-byte request is given: rounded up to a multiple of 64 KiB, the largest page any target uses (macOS
// refuses a size that is not a page multiple, and it is Windows' allocation granularity), and never below the platform's
// own thread minimum — 128 KiB on Linux arm64, where glibc's `PTHREAD_STACK_MIN` is larger than one 64 KiB unit and a
// smaller size is refused. 0 when the request is too large to round.
static inline size_t kama__isolate_size(size_t stack) {
    const size_t unit = (size_t)64 << 10;
    size_t least = unit;
#if defined(PTHREAD_STACK_MIN)
    if ((size_t)PTHREAD_STACK_MIN > least) least = (size_t)PTHREAD_STACK_MIN;   /* a sysconf call on newer glibc */
#endif
    size_t want = stack < least ? least : stack;
    return want > (size_t)-1 - (unit - 1) ? 0 : (want + unit - 1) & ~(unit - 1);
}

// Start `entry` on a new thread with `arg` (the moved bundle pointer), with a `stack`-byte stack when `sized`, rounded
// as above. Panics on failure — spawn is not a recoverable condition in the M2 surface (no channel to report back over
// yet).
#if defined(_WIN32)
static inline kama_isolate_t kama__isolate_start(void* (*entry)(void*), void* arg, int sized, size_t stack, int bound) {
    static const char big[] = "isolate spawn failed: the stack size was refused";
    (void)sized;   /* always sized off wasm */
    const size_t given = kama__isolate_size(stack);
    if (!given || given > UINT_MAX) kama_panic(kama_string_lit(big, sizeof big - 1));   /* the start takes 32 bits */
    kama__isolate* c = kama__isolate_new(bound);
    if (!c) kama_panic(kama_string_lit("isolate spawn failed", 20));
    c->entry = entry; c->arg = arg; c->stack = given; c->done = 0; c->joiner = NULL; c->waited = 0; c->taken = 0;
    c->th = kama__thread_start(kama__isolate_run_win, c, given);
    if (!c->th) { kama__isolate_free(c); kama_panic(kama_string_lit("isolate spawn failed", 20)); }
    return c;
}
#else
static inline kama_isolate_t kama__isolate_start(void* (*entry)(void*), void* arg, int sized, size_t stack, int bound) {
    static const char big[] = "isolate spawn failed: the stack size was refused";
    size_t given = stack;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) kama_panic(kama_string_lit("isolate spawn failed", 20));
    if (sized) {
        given = kama__isolate_size(stack);
        if (!given || pthread_attr_setstacksize(&attr, given) != 0) {
            pthread_attr_destroy(&attr);
            kama_panic(kama_string_lit(big, sizeof big - 1));
        }
    }
    kama__isolate* c = kama__isolate_new(bound);
    if (!c) { pthread_attr_destroy(&attr); kama_panic(kama_string_lit("isolate spawn failed", 20)); }
    c->entry = entry; c->arg = arg; c->stack = given; c->done = 0; c->joiner = NULL; c->waited = 0; c->taken = 0;
    const int rc = pthread_create(&c->th, &attr, kama__isolate_run, c);
    pthread_attr_destroy(&attr);
    if (rc != 0) { kama__isolate_free(c); kama_panic(kama_string_lit("isolate spawn failed", 20)); }
    return c;
}
#endif

// The stated size (above). Its own entry rather than a reserved value of `stack`, so no size a program can write —
// a `stack:` expression that comes to 0 at run time included — means "the default". `bound`: the entry is the isolate's
// boundary, whose handle keeps the record of the panic that ended it.
static inline kama_isolate_t kama_isolate_spawn(void* (*entry)(void*), void* arg, int bound) {
#if defined(__EMSCRIPTEN__)
    return kama__isolate_start(entry, arg, 0, 0, bound);
#else
    return kama__isolate_start(entry, arg, 1, KAMA_ISOLATE_STACK, bound);
#endif
}
// `spawn(stack: n)` — what the spawn site asked for.
static inline kama_isolate_t kama_isolate_spawn_sized(void* (*entry)(void*), void* arg, size_t stack, int bound) {
    return kama__isolate_start(entry, arg, 1, stack, bound);
}

// Wait until the isolate finishes. Its result is dropped inside the trampoline, so there is nothing to hand back; the
// join is the RAII/structured-lifetime barrier. On an isolate that runs fibers the joining fiber parks until the isolate
// has ended, and the thread's join after it is then the thread's last instructions. Once only: the record stays readable
// after it, until the handle is freed.
//
// An isolate handed its own handle (over a channel) that joins it would wait for its own end forever. Through 0.9.1187
// `pthread_join` refused it (EDEADLK), the refusal went unread, and the join returned at once: the handle was freed under
// a thread still running, which read it to its last instruction, and whose boundary would then record a panic into
// freed memory. On Windows the wait never returns. It is a panic, at the join when its place is known.
static inline void kama__isolate_wait(kama__isolate* c, const char* file, int32_t line) {
    static const char self[] = "an isolate joined itself, and would wait for its own end forever";
    if (c->waited) return;
#if defined(_WIN32)
    if (GetThreadId(c->th) == GetCurrentThreadId())
#else
    if (pthread_equal(c->th, pthread_self()))
#endif
    {
        if (file) kama_panic_at(kama_string_lit(self, sizeof self - 1), file, line);
        kama_panic(kama_string_lit(self, sizeof self - 1));
    }
#if defined(KAMA__ISOLATE_FIBERS)
    kama__isolate_park(c);
#endif
#if defined(_WIN32)
    (void)WaitForSingleObject(c->th, 0xFFFFFFFFul /* INFINITE */);
    CloseHandle(c->th);
#else
    pthread_join(c->th, NULL);
#endif
    c->waited = 1;
}
// A `scope`'s join of a child whose entry is not its boundary, and a job thread's: wait, and free the handle.
static inline void kama_isolate_join(kama_isolate_t h) {
    kama__isolate_wait(h, 0, 0);
    kama__isolate_free(h);
}

// The handle of the RAII `Isolate` type (`Isolate h = spawn worker(...);`), which kama holds as an opaque `UnsafePtr`.
// A handle is already a pointer to what the join frees, so it is its own box. The `Isolate` owns the join, so dropping
// it (scope exit) joins — a forgotten join can't orphan the thread.
static inline void* kama_isolate_spawn_boxed(void* (*entry)(void*), void* arg, int bound) {
    return kama_isolate_spawn(entry, arg, bound);
}
static inline void* kama_isolate_spawn_boxed_sized(void* (*entry)(void*), void* arg, size_t stack, int bound) {
    return kama_isolate_spawn_sized(entry, arg, stack, bound);
}

// KR-502 D5. A panic that ended an isolate is raised again in whoever joins it: `join()` at its own place, the handle's
// drop (inside a destructor, so it ends the process, D10), and a `scope`'s brace once every child has joined (S5). A
// program with no boundary records nothing, so its joins only wait. The handle is freed by its drop alone, so a raise
// that a boundary recovers leaves it to that drop.
// `give h.join()` (@trackCaller: `file`/`line` are the join's).
static inline void kama_isolate_join_raise(void* h, const char* file, int32_t line) {
    kama__isolate* c = (kama__isolate*)h;
    kama__isolate_wait(c, file, line);
#if defined(KAMA_ONPANIC)
    if (c->end && c->end->seq && !c->taken) {
        c->taken = 1;
        kama_panic_end e = *c->end;
        kama__raise_again(&e, ", raised again by the join", file, line);
    }
#else
    (void)file; (void)line;
#endif
}
// `joinResult()`: wait, and answer whether a panic ended the isolate, which is then the caller's to read (below) and
// no longer the drop's to raise.
static inline bool kama_isolate_join_take(void* h) {
    kama__isolate* c = (kama__isolate*)h;
    kama__isolate_wait(c, 0, 0);
#if defined(KAMA_ONPANIC)
    if (c->end && c->end->seq && !c->taken) { c->taken = 1; return true; }
#endif
    return false;
}
// A joined isolate's panic record, which kama_runtime.h's `kama_panic_end_*` read (KR-502 D5).
#if defined(KAMA_ONPANIC)
static inline void* kama_isolate_end_of(void* h) { return ((kama__isolate*)h)->end; }
#else
static inline void* kama_isolate_end_of(void* h) { (void)h; return NULL; }
#endif
// `~Isolate`: the join the handle owns, then its free. A panic no join took is raised here, after the free, unless this
// isolate's own boundary is landing, whose record is filled before its frames drop: it keeps its own panic, and the
// child's was written to stderr where it happened (a `scope`'s children are joined the same way, kama_runtime.h). Rust's
// `thread::scope` resumes its closure's panic and not a thread's; raised here, inside a drop, it would end the process.
static inline void kama_isolate_drop(void* h) {
    kama__isolate* c = (kama__isolate*)h;
    kama__isolate_wait(c, 0, 0);
#if defined(KAMA_ONPANIC)
    if (c->end && c->end->seq && !c->taken && !(kama_isolate_end && kama_isolate_end->seq)) {
        kama_panic_end e = *c->end;
        kama__isolate_free(c);
        kama__raise_again(&e, ", raised again when its `Isolate` was dropped", 0, 0);
    }
#endif
    kama__isolate_free(c);
}
#if defined(KAMA_ONPANIC)
// A `scope`'s join of a child whose entry is its boundary: wait, keep in `first` the panic recorded first among the
// children joined so far, and free the handle. Once every child has joined, the brace raises it (S5): the others were
// each written to stderr where they happened.
static inline void kama_isolate_join_first(kama_isolate_t h, kama_panic_end* first) {
    kama__isolate_wait(h, 0, 0);
    if (h->end && h->end->seq && (!first->seq || h->end->seq < first->seq)) *first = *h->end;
    kama__isolate_free(h);
}
static inline void kama_isolate_raise_first(const kama_panic_end* first, const char* file, int32_t line) {
    if (first->seq) kama__raise_again(first, ", raised again by the `scope`", file, line);
}
#endif

// The default worker count for `parallel_for` (M6.3) when no build-time override is set: the CPUs this
// process may use, which is not always the machine's count (below). Because a parallel_for's slices are disjoint and joined at a barrier, this only
// affects speed, never the result — the call site caps it at the collection length. Reached from kama as
// `std::concurrent::cpuCount()`, which is what a `parallel_for (…, chunks: cpuCount())` calls.
#if defined(__EMSCRIPTEN__)
#include <emscripten/threading.h>
static inline int kama_parfor_workers(void) { int n = emscripten_num_logical_cores(); return n > 0 ? n : 1; }
#elif defined(_WIN32)
// How many CPUs this process may use: its affinity mask, and a job object's hard CPU rate cap, which is what a
// Windows container's `--cpus` sets. Measured on 20 CPUs: under an affinity of 2, winpthreads'
// `pthread_num_processors_np` (the mask's popcount) said 2, Go 2 and Rust's `available_parallelism` 20; under a cap
// of 2 CPUs' worth, all three said 20. A cap rounds up, as Linux's quota does. Only the process's own job is read:
// a cap on an enclosing job binds too, and Windows does not name it.
//
// Past 64 CPUs (more than one processor group, reasoned from the documentation; no box here has one) the mask is
// the primary group's, and it reads 0 once the process's threads span groups, as they may from Windows 11 on.
// `pthread_num_processors_np` answered 1 then; this answers every processor instead.
//
// Declared rather than included: headers are emitted in name order, and <windows.h> belongs to kama_os.h (as in
// kama_fiber.h). Each matches its <windows.h> declaration, so a unit that sees both compiles. The job's class is the
// enum `JOBOBJECTINFOCLASS` there, which is compatible with its own integer: an `int` on the MSVC ABI, an `unsigned int`
// under GCC's rules on mingw's, since no value is negative (KR-462). Naming the enum by its tag instead, as
// kama_locked.h names `struct _RTL_SRWLOCK`, is refused on mingw (a cast to an incomplete type) and warned on MSVC.
#if defined(_MSC_VER)
typedef int kama__job_class;
#else
typedef unsigned int kama__job_class;
#endif
__declspec(dllimport) void* __stdcall GetCurrentProcess(void);
__declspec(dllimport) int __stdcall GetProcessAffinityMask(void* process, kama__win_size* mask, kama__win_size* system);
__declspec(dllimport) unsigned long __stdcall GetActiveProcessorCount(unsigned short group);
__declspec(dllimport) int __stdcall QueryInformationJobObject(void* job, kama__job_class cls, void* info, unsigned long size,
                                                              unsigned long* got);
static inline int kama__usableCpus(void) {
    long all = (long)GetActiveProcessorCount(0xffff);               /* ALL_PROCESSOR_GROUPS */
    long n = all;
    kama__win_size mask = 0, sys = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &mask, &sys) && mask) n = __builtin_popcountll(mask);
    struct { unsigned long flags; unsigned long rate; } cap = {0, 0};   /* JOBOBJECT_CPU_RATE_CONTROL_INFORMATION */
    if (QueryInformationJobObject(0, 15 /* JobObjectCpuRateControlInformation */, &cap, sizeof cap, 0) && (cap.flags & 1)) {
        unsigned long rate = (cap.flags & 4) ? cap.rate                /* HARD_CAP: a share of every processor, in 1/10000 */
                           : (cap.flags & 0x10) ? (cap.rate >> 16) : 0; /* MIN_MAX_RATE: its MaxRate, the same unit */
        long quota = rate ? (long)((rate * (unsigned long long)all + 9999) / 10000) : 0;
        if (quota > 0 && quota < n) n = quota;
    }
    return n > 0 ? (int)n : 1;
}
#elif defined(__linux__)
// How many CPUs this process may use, which is not how many the machine has: `sysconf` sees neither an affinity mask nor a
// cgroup's quota, so under `taskset -c 0,1` on 6 CPUs it said 6 where Rust's `available_parallelism` and Go's `GOMAXPROCS`
// say 2, and a pool sized by it on a large host in a small container spins against the quota. A quota rounds up, as Go's and
// Java's do, since 1.5 CPUs can run two threads. Raw `open` and `read`, since `cpuCount()` may sit in `@noheap` code and
// `fopen` allocates.
#include <unistd.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
extern long syscall(long, ...);   // <unistd.h> declares it only under a feature set this TU may have read it without

static inline int kama__readSmall(const char* path, char* into, int cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    long got = read(fd, into, (size_t)cap - 1);
    close(fd);
    if (got <= 0) return 0;
    into[got] = 0;
    return 1;
}
static inline long kama__quotaCpus(long quota, long period) {
    return (quota > 0 && period > 0) ? (quota + period - 1) / period : 0;
}
// The quota set on one cgroup directory: v2's `cpu.max` ("max 100000", "200000 100000") or v1's two files. 0 = none, or no file.
static inline long kama__cgroupDirCpus(const char* dir, int v1) {
    char path[4200], text[64];
    if (!v1) {
        snprintf(path, sizeof path, "%s/cpu.max", dir);
        if (!kama__readSmall(path, text, sizeof text) || text[0] == 'm') return 0;
        char* rest;
        long quota = strtol(text, &rest, 10);
        return kama__quotaCpus(quota, strtol(rest, NULL, 10));
    }
    snprintf(path, sizeof path, "%s/cpu.cfs_quota_us", dir);
    if (!kama__readSmall(path, text, sizeof text)) return 0;
    long quota = strtol(text, NULL, 10);
    snprintf(path, sizeof path, "%s/cpu.cfs_period_us", dir);
    if (!kama__readSmall(path, text, sizeof text)) return 0;
    return kama__quotaCpus(quota, strtol(text, NULL, 10));
}
// The tightest quota from `base` + `cg` up through its ancestors, since a parent's limit binds its children. In a container
// `cg` can name a host path the mount does not hold: those reads fail, and the mount's root answers.
static inline long kama__cgroupWalkCpus(const char* base, const char* cg, int len, int v1) {
    char dir[4096];
    long best = 0;
    for (;;) {
        snprintf(dir, sizeof dir, "%s%.*s", base, len, cg);
        long here = kama__cgroupDirCpus(dir, v1);
        if (here > 0 && (best == 0 || here < best)) best = here;
        if (len == 0) return best;
        while (len > 0 && cg[--len] != '/') { }
    }
}
// `selfCgroup` is /proc/self/cgroup, one `id:controllers:path` per line: `0::/path` on v2, `4:cpu,cpuacct:/path` on v1; `root`
// is /sys/fs/cgroup. Parameters only so a fixture can hand it a tree. 0 = no quota anywhere.
static inline long kama__cgroupCpus(const char* selfCgroup, const char* root) {
    char text[4096], base[4096];
    if (!kama__readSmall(selfCgroup, text, sizeof text)) return 0;
    long best = 0;
    for (char* line = text; line && *line; ) {
        char* end = strchr(line, '\n');
        char* c1 = strchr(line, ':');
        char* c2 = c1 ? strchr(c1 + 1, ':') : NULL;
        if (c2 && (!end || c2 < end)) {
            const char* cg = c2 + 1;
            int len = (int)(end ? end - cg : (long)strlen(cg));
            if (len == 1 && cg[0] == '/') len = 0;
            int ctl = (int)(c2 - c1 - 1);
            long here = 0;
            if (ctl == 0) {
                here = kama__cgroupWalkCpus(root, cg, len, 0);
            } else if ((ctl >= 3 && !strncmp(c1 + 1, "cpu,", 4)) || (ctl == 3 && !strncmp(c1 + 1, "cpu", 3))
                       || (ctl > 4 && !strncmp(c2 - 4, ",cpu", 4)) || (ctl > 5 && strstr(c1 + 1, ",cpu,") && strstr(c1 + 1, ",cpu,") < c2)) {
                snprintf(base, sizeof base, "%s/cpu,cpuacct", root);
                here = kama__cgroupWalkCpus(base, cg, len, 1);
                long named;
                snprintf(base, sizeof base, "%s/cpu", root);
                named = kama__cgroupWalkCpus(base, cg, len, 1);
                if (named > 0 && (here == 0 || named < here)) here = named;
            }
            if (here > 0 && (best == 0 || here < best)) best = here;
        }
        line = end ? end + 1 : NULL;
    }
    return best;
}
static inline int kama__affinityCpus(void) {
    unsigned long mask[128];   // 8,192 CPUs, the kernel's largest
    long bytes = syscall(__NR_sched_getaffinity, 0, sizeof mask, mask);
    if (bytes <= 0) return 0;
    KAMA__KERNEL_WROTE(mask, bytes);   // the raw call answers how many bytes the kernel wrote
    int n = 0;
    for (long i = 0; i < bytes / (long)sizeof(unsigned long); ++i) n += __builtin_popcountl(mask[i]);
    return n;
}
static inline int kama__usableCpus(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    long allowed = kama__affinityCpus();
    if (allowed > 0 && (n <= 0 || allowed < n)) n = allowed;
    long quota = kama__cgroupCpus("/proc/self/cgroup", "/sys/fs/cgroup");
    if (quota > 0 && (n <= 0 || quota < n)) n = quota;
    return n > 0 ? (int)n : 1;
}
#else
#include <unistd.h>
static inline int kama_parfor_workers(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
#endif
#if !defined(__EMSCRIPTEN__) && (defined(_WIN32) || defined(__linux__))
// Read once: racing first callers compute one answer, and a pool is sized from it once.
static inline int kama_parfor_workers(void) {
    static int known;
    int n = __atomic_load_n(&known, __ATOMIC_RELAXED);
    if (n == 0) { n = kama__usableCpus(); __atomic_store_n(&known, n, __ATOMIC_RELAXED); }
    return n;
}
#endif

#if defined(KAMA__ISOLATE_FIBERS)
#include "kama_sched.h"
#endif
#endif  // KAMA_TARGET_EMBEDDED
#endif
