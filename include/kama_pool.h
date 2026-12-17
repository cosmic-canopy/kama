#ifndef KAMA_POOL_H
#define KAMA_POOL_H
// kama_pool.h — the job pool's seam (KR-3 step 2; ROADMAP_DETAIL `s6-pools`, decisions 4, 6 and 14). The pool itself is kama,
// lib/std/concurrent/jobs.kama; this is what kama cannot say there:
//   - the process's one pool. A module `static` is per thread, so the root is a C global, defined once by the emitter
//     (emitRuntimeSlotDefinitions) and set by a compare-exchange in kama, so two first hand-outs start one pool;
//   - a worker's start: detached and never joined (a process ends with its workers asleep, which returning from `main`
//     and `exit` both do at once, measured on every leg by bench/jobs/probes/pool_seam/), on an isolate's stack with its
//     overflow handler armed, and with every asynchronous signal blocked, so a signal a program expects on its own
//     thread does not land in a worker. The synchronous ones stay open: blocked, a worker's stack overflow lost kama's
//     message (a bare segmentation fault on Linux, a worker that never came back on macOS);
//   - a fork's child, which has none of the parent's workers: its pool goes back to unstarted, and its first hand-out
//     starts one of its own. `Atomic.wait`'s table resets itself (kama_wait.h);
//   - a pause for a spin, the clock the spin reads, and whether the caller is a fiber;
//   - a task that states its stack, `spawn job(stack: …)` or `parallel_for (…, stack: …)` (decision 8, below).
// Hosted only: on bare metal a `parallel_for` runs every chunk on its caller, and this is never read.
#include "kama_runtime.h"   /* kama_alloc_zeroed, kama_panic */
#include "kama_isolate.h"   /* <pthread.h> or kama__thread_start, KAMA_ISOLATE_STACK, and kama_fiber.h's kama__stack_isolate */
#include "kama_wait.h"      /* KAMA__WAIT_PAUSE, kama_now_mono_ns, and on an isolate that runs fibers kama__park_here */
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <signal.h>
#endif

// NULL until a pool starts, 1 while one starts, then the pool (jobs.kama's `JobPool`).
extern void* kama__pool_root;
static inline void* kama_pool_root_cell(void) { return &kama__pool_root; }

// The pool's own memory, zeroed: every field of it starts at zero, which is each one's empty state.
static inline void* kama_pool_block(size_t n, size_t align) {
    void* p = kama_alloc_zeroed(n, align);
    if (!p) kama_panic(kama_string_lit("out of memory", 13));
    return p;
}

static inline void kama_pool_pause(void) { KAMA__WAIT_PAUSE(); }
static inline uint64_t kama_pool_now(void) { return kama_now_mono_ns(); }

// On an isolate that runs fibers a hand-out's caller is a fiber, the root included: it takes no chunks and parks at the
// barrier, since a chunk would stall every other fiber on its thread (decision 6).
static inline int32_t kama_pool_on_fiber(void) {
#if defined(KAMA__PARK_FIBERS)
    return kama__park_here();
#else
    return 0;
#endif
}

// A job its caller runs itself (`setJobThreads(count: 1)` leaves the pool no worker) runs with this thread's fiber scheduler
// hidden, so it blocks the thread where it waits, as on a worker, and never parks its caller's fiber (KR-458): the park rule
// reads a job as another thread's code, which may wait inside a window over its own `Shared` value where a fiber may not.
// Every wait asks `kama__fibers.sched` before it parks. A wake meant for one of this thread's fibers takes the remote queue
// meanwhile, as another thread's does, and the scheduler drains it once the job returns; a socket of this thread's poller
// that the job reaches is taken off it, as a worker takes it, and registered again by the next fiber to wait on it.
static inline void* kama_pool_hide_fibers(void) {
#if defined(KAMA__PARK_FIBERS)
    void* s = kama__fibers.sched;
    kama__fibers.sched = NULL;
    return s;
#else
    return NULL;
#endif
}
static inline void kama_pool_show_fibers(void* s) {
#if defined(KAMA__PARK_FIBERS)
    kama__fibers.sched = s;
#else
    (void)s;
#endif
}

typedef struct { void (*entry)(void*); void* arg; } kama__pool_go;
static inline void* kama__pool_go_run(void* p) {
    const kama__pool_go go = *(kama__pool_go*)p;
    kama_free(p, sizeof go, _Alignof(kama__pool_go));
#if !defined(__EMSCRIPTEN__)
    kama__stack_isolate(KAMA_ISOLATE_STACK);   /* as an isolate's thread arms it (kama_isolate.h) */
    kama__fibers.stackKind = KAMA__STACK_POOL;  /* its overflow names `stack:` on the task, not `spawn(stack: …)` */
#endif
    go.entry(go.arg);
    return NULL;
}

// Start a worker running `entry(arg)`. It is never joined. Panics if the thread cannot start, as a `spawn` does.
#if defined(_WIN32)
static unsigned __stdcall kama__pool_go_win(void* p) { (void)kama__pool_go_run(p); return 0; }
static inline void kama_pool_spawn(void (*entry)(void*), void* arg) {
    static const char msg[] = "the job pool could not start a thread";
    kama__pool_go* go = (kama__pool_go*)kama_pool_block(sizeof *go, _Alignof(kama__pool_go));
    go->entry = entry; go->arg = arg;
    void* t = kama__thread_start(kama__pool_go_win, go, KAMA_ISOLATE_STACK);
    if (!t) kama_panic(kama_string_lit(msg, sizeof msg - 1));
    CloseHandle(t);   /* detached: the thread runs on without its handle */
}
#else
static inline void kama_pool_spawn(void (*entry)(void*), void* arg) {
    static const char msg[] = "the job pool could not start a thread";
    kama__pool_go* go = (kama__pool_go*)kama_pool_block(sizeof *go, _Alignof(kama__pool_go));
    go->entry = entry; go->arg = arg;
    pthread_attr_t a;
    if (pthread_attr_init(&a) != 0) kama_panic(kama_string_lit(msg, sizeof msg - 1));
    (void)pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
#if !defined(__EMSCRIPTEN__)
    (void)pthread_attr_setstacksize(&a, KAMA_ISOLATE_STACK);
    sigset_t async, was;
    sigfillset(&async);
    sigdelset(&async, SIGSEGV); sigdelset(&async, SIGBUS); sigdelset(&async, SIGFPE);
    sigdelset(&async, SIGILL); sigdelset(&async, SIGTRAP);
    (void)pthread_sigmask(SIG_SETMASK, &async, &was);
#endif
    pthread_t t;
    const int rc = pthread_create(&t, &a, kama__pool_go_run, go);
#if !defined(__EMSCRIPTEN__)
    (void)pthread_sigmask(SIG_SETMASK, &was, NULL);
#endif
    pthread_attr_destroy(&a);
    if (rc != 0) kama_panic(kama_string_lit(msg, sizeof msg - 1));
}
#endif

// ---- a stated stack (KR-3 decision 8) -----------------------------------------------------------------------------------
// `spawn job(stack: n) f(…)` and `parallel_for (…, stack: n)`: the task runs on a stack of `n` bytes, with a guard page and
// an overflow that names the clause. The site puts this record on its frame and hands the pool `kama_job_stack_run` and the
// record in place of the task's own entry and context, so every place the pool runs a task (a worker, the caller's own
// share, a split, a pool with no workers, a full deque) runs it on such a stack, and jobs.kama is unchanged.
typedef struct kama_job_stack {
    void (*run)(void*, int32_t);   // the task's own entry: a chunk, or a `spawn job`'s trampoline
    void* ctx;                     // and its context
    size_t stated;                 // the bytes `stack:` asked for, which an overflow names
    int32_t kind;                  // KAMA__STACK_JOB or KAMA__STACK_CHUNK (kama_fiber.h)
} kama_job_stack;

#if !defined(__EMSCRIPTEN__) && !defined(KAMA_FIBER_NONE)
// Where there is a switch: the stack is a fiber's, made on the thread that runs the task and switched to there, and it runs
// the task to its end before the thread goes on. A finished task's stack waits on that thread's idle list for the next of
// its size (kama_fiber_free), touched pages and all, as each pool keeps its threads' own stacks: handing them back cost
// 24 µs a task on a 64 MiB stack, against 39 ns kept (madvise, measured on the M4, 2026-12-06).
//
// The switch is `kama__fiber_switchFor`, never `kama_fiber_switch`, which the park walks read as the scheduler's switch
// (CEmitter::checkParkWindows): no other fiber runs between this switch and its return, since a worker has no scheduler
// and a caller that runs a task itself runs it with its own hidden (kama_pool_hide_fibers), so this one is a call.
typedef struct { const kama_job_stack* s; int32_t i; } kama__job_stack_call;
static inline void kama__job_stack_entry(void* p) {
    const kama__job_stack_call* c = (const kama__job_stack_call*)p;
    c->s->run(c->s->ctx, c->i);
}
static inline void kama_job_stack_run(void* p, int32_t i) {
    kama__job_stack_call c;
    c.s = (const kama_job_stack*)p; c.i = i;
    kama_fiber* me = kama_fiber_current();
    kama_fiber* f = kama_fiber_new(kama__job_stack_entry, &c, c.s->stated);
    f->stackKind = (int8_t)c.s->kind;
    kama__fiber_switchFor(me, f, me);
    kama_fiber_free(f);
}
#endif

// Where there is none (wasm, until fibers run there over JSPI, and an arch kama_fiber.h has no switch for): the stack is a
// thread's, of that size, started by the task's caller and joined where the pool would join it. The caller starts it, not
// the pool: on wasm a thread started from a pool worker is started by the page's main thread, which may be the very one
// blocked waiting for the task.
typedef struct kama_job_thread { const kama_job_stack* s; int32_t i; kama_isolate_t h; } kama_job_thread;
static inline void* kama__job_thread_main(void* p) {
    const kama_job_thread* t = (const kama_job_thread*)p;
#if !defined(__EMSCRIPTEN__)
    kama__fibers.stackKind = (int8_t)t->s->kind;   /* armed as an isolate's (kama__isolate_run); its overflow names `stack:` */
#endif
    t->s->run(t->s->ctx, t->i);
    return NULL;
}
// A `spawn job(stack: …)`: started at its line, joined at its scope's brace.
static inline void kama_job_thread_start(kama_job_thread* t, const kama_job_stack* s, int32_t i) {
    t->s = s; t->i = i;
    t->h = kama_isolate_spawn_sized(kama__job_thread_main, t, s->stated, 0);
}
static inline void kama_job_thread_join(kama_job_thread* t) { kama_isolate_join(t->h); }
// A `parallel_for (…, stack: …)`: chunk `i` of `n` on thread `i`, every one joined before it returns.
static inline void kama_job_threads_run(const kama_job_stack* s, int32_t n) {
    kama_job_thread* t = (kama_job_thread*)kama_pool_block((size_t)n * sizeof *t, _Alignof(kama_job_thread));
    for (int32_t i = 0; i < n; ++i) kama_job_thread_start(&t[i], s, i);
    for (int32_t i = 0; i < n; ++i) kama_job_thread_join(&t[i]);
    kama_free(t, (size_t)n * sizeof *t, _Alignof(kama_job_thread));
}

// By the pool's start: a fork's child begins with no pool. Registered once; a child inherits the registration.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
static inline void kama__pool_afterFork(void) { kama__pool_root = NULL; }
static inline void kama__pool_arm(void) { (void)pthread_atfork(NULL, NULL, kama__pool_afterFork); }
#endif
static inline void kama_pool_forks(void) {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    (void)pthread_once(&once, kama__pool_arm);
#endif
}

#endif
