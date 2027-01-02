#ifndef KAMA_SCHED_H
#define KAMA_SCHED_H

// The fiber scheduler (KR-3, docs/design/fibers.md §8 step 2): one per isolate, over the fiber seam (kama_fiber.h) and
// the readiness poller (kama_os.h). An isolate that runs fibers runs them all on its own thread, so nothing here is
// shared between isolates except the remote queue, which another isolate uses to wake one of this isolate's fibers.
//
// Pay for what you use, as kama_fiber.h: a program that `extern "kama_sched.h";`s pulls it in, and a program that only
// uses sockets or isolates never compiles it.
//
// THE LOOP runs on the thread's own context (the root fiber, fiber 0): take the next ready fiber, switch to it, and
// when it switches back — it parked, yielded or ended — take the next. A park with nothing else for the loop to do
// switches to the next ready fiber itself (kama__sched_direct), so several fibers may run between two visits to the loop. When nothing is ready it waits for I/O, a timer
// or a remote wake, for no longer than the earliest timer. The root parks too (a `scope`'s closing brace, a join), and
// a park on the root RUNS the loop, inside the park, until something wakes it: the root is never queued, so a
// `scope` runs the same C whether it is entered on the thread's own context or on a fiber (decision 1). Cooperative (decision 12): a fiber runs until it parks or
// yields, and I/O is polled every KAMA_SCHED_POLL_EVERY runs even while fibers are ready, so two fibers that keep
// each other ready cannot starve a socket.
//
// A WAKE IS A HINT. A parked fiber can be woken early by anything that held it, so every wait is a loop: retry the
// I/O, look at the condition again, park again.
//
// REGISTRATION follows decision 6, per backend, and it is internal: the public `Poller` stays level-triggered.
//   epoll    edge-triggered, registered once for reading and writing when the socket meets the scheduler, so a park
//            costs no system call. Readiness that arrives while no fiber waits is kept on the registration.
//   kqueue   EV_CLEAR on reading, registered once, when the socket meets the scheduler; writing is asked for only
//            while a writer waits (one-shot), and that change rides the next wait's changelist, so a park costs no
//            system call either. No queued change outlives the wait that asked for it (see RELEASE).
//   Poller   everything else — AFD on Windows, poll(2) on another POSIX — through the public `Poller`: a socket is
//            in it only while a fiber waits on it, so a level-triggered backend never reports one nobody reads.
//   io_uring Linux 6.1 on, chosen when the scheduler is made, with epoll as the fallback (KR-253; SPEC.md,
//            Sockets on a fiber): no registration at all. A fiber that waits submits its wait to the ring, and
//            the scheduler's one `io_uring_enter` a turn submits every wait of the turn and harvests what completed.
//            Every submission belongs to a parked fiber that waits for its own completion, so a completion never
//            names freed memory, and a scheduler ends with nothing in flight. No operation whose permission check
//            reads the caller's credentials may go through it: a ring keeps the credentials of the thread that made
//            it, so after a setuid() its operations would still run with the old ones (CVE-2024-22017, in libuv's file
//            operations). recv, send, accept and connect on an open descriptor run no such check; a file arm (open,
//            unlink, rename) would need the ring remade, or IORING_REGISTER_PERSONALITY, when they change. Regular
//            files and DNS stay on the offload pool (KR-3 step 7), datagrams wait with a poll, and SEND_ZC pays only
//            for large sends: each would be a measurement of its own.
//
// TIMERS are a min-heap of parked fibers on their deadlines (decision 11). A fiber woken before its deadline leaves
// the heap at once, so the heap never holds a fiber that is not waiting.
//
// LIFETIMES. A fiber's control block is counted: its owner (a joiner, or the scheduler for a detached one) holds one
// reference, and a remote wake holds another until this isolate has taken it off the remote queue — so a wake that
// arrives as its fiber ends never reaches freed memory. Those references are released only on this isolate's thread,
// which keeps a fiber's stack on its own thread's idle list. The scheduler itself is held by its thread, by every
// fiber it has made and by every socket registration, so a remote wake or a release can always reach it.
//
// RELEASE (decision 13, as corrected 2026-10-26). A socket can move to another isolate (it is `Sendable`), and nothing
// runs at the hand-off. So the isolate that next uses or drops a socket registered here takes it off this queue
// itself — an epoll or kqueue delete is a system call any thread may make — and pushes the record onto `freed`, which
// this scheduler empties at the top of its next turn: a batch of events it is reading may still name the record.
// Once this scheduler has ended, `freed` holds a mark, and the releaser frees the record itself. That needs no change
// queued here to name a record outside the wait that queued it, which is why kqueue registers reading at once.

#include "kama_runtime.h"
#include "kama_os.h"
#include "kama_fiber.h"
#include "kama_time.h"

#if !defined(__EMSCRIPTEN__) && !defined(KAMA_FIBER_NONE)
#if defined(__linux__)
  #include <sys/syscall.h>   /* SYS_epoll_pwait2 */
#endif

#if defined(__linux__) && !defined(KAMA__SCHED_GENERIC)
  #define KAMA__SCHED_EPOLL 1
  // The ring arm needs 6.1's headers (IORING_SETUP_DEFER_TASKRUN is their newest name it uses); older ones build epoll
  // alone. Whether the running kernel allows the ring is a probe, when a scheduler is made (decision 6). Android builds
  // epoll alone: an app's seccomp filter answers `io_uring_setup` with SIGSYS, not an error a probe can read, so an app
  // died at its first fiber (API 34, syscall 425, measured 2026-11-18), and a process an app starts inherits the filter.
  #if defined(__has_include) && !defined(__ANDROID__)
    #if __has_include(<linux/io_uring.h>)
      #include <linux/io_uring.h>
      #if defined(IORING_SETUP_DEFER_TASKRUN)
        #define KAMA__SCHED_URING 1
        #include <sys/mman.h>
      #endif
    #endif
  #endif
#elif (defined(__APPLE__) || defined(__FreeBSD__)) && !defined(KAMA__SCHED_GENERIC)
  #define KAMA__SCHED_KQUEUE 1
#else
  #define KAMA__SCHED_POLLER 1      /* KAMA__SCHED_GENERIC forces this arm elsewhere, so the tests reach it too */
#endif

// Decision 12: Go checks its global queue every 61 scheduler ticks; this starts there.
#define KAMA_SCHED_POLL_EVERY 61
#define KAMA__SCHED_EVENTS 128
// The ring's queues. A full submission queue is submitted at once, without waiting. A completion queue that overflows
// is kept by the kernel (IORING_FEAT_NODROP) and handed over at the next wait, so these sizes cost speed when exceeded,
// never a completion. The M4 saw about 61 completions a wait at 10,000 connections (docs/benchmarks/
// ring-counts-aarch64.tsv). 80 KiB per scheduler.
#define KAMA__SCHED_SQ 256
#define KAMA__SCHED_CQ 4096

typedef struct kama_sched kama_sched;
static inline void kama_sched_destroy(void);
// A `scope`'s fiber children (decision 10): the ones spawned into it that have not ended, a list each unlinks itself
// from as it ends, so a scope that spawns in a loop holds only its live ones.
typedef struct kama_fiber_scope { kama_fiber* head; kama_fiber* waiter; } kama_fiber_scope;
// One socket's registration with this isolate's scheduler: made once, closed before the socket is.
typedef struct kama_sched_io {
    ptrdiff_t fd;
    kama_sched* s;
    kama_fiber* reader;             // the fiber waiting to read, or NULL
    kama_fiber* writer;             // ...to write
    int32_t ready;                  // edge backends: readiness reported while no fiber waited (1 read, 2 write)
    int32_t drained;                // edge backends: the last call in a direction came back short (1 read, 2 write)
    int32_t closed;                 // edge backends: a close or an error was reported for a direction, once and for good
    int32_t armed;                  // the Poller arm: the interest the Poller holds now (0: not in it)
    int32_t inflight;               // the ring arm: its submissions not yet completed, which a release must find 0
    struct kama_sched_io* freedNext; // released by another isolate: the scheduler's `freed` list
#if defined(KAMA__SCHED_URING)
    // The ring arm: in the scheduler's `ringWaiting` list while a submission is in flight, with how many wait to read
    // and to write, which 5b's watcher arms in its own epoll set before a window package's wait (KR-412).
    struct kama_sched_io *ringPrev, *ringNext;
    int32_t ringIn, ringOut;
    int32_t inSet;                  // a `Poller`'s: in the epoll set, which the ring watches, and waits as the epoll arm does
#endif
} kama_sched_io;
#define KAMA__SCHED_GONE ((kama_sched_io*)(uintptr_t)1)   // `freed` once the scheduler has ended

struct kama_sched {
    kama_fiber* head;               // the ready queue, FIFO, through kama_fiber.next
    kama_fiber* tail;
    kama_fiber** heap;              // the timer heap, on kama_fiber.deadline
    int32_t heapN, heapCap;
    int32_t live;                   // fibers made here that have not ended
    uint32_t ticks;                 // runs since the last poll
    int32_t ios;                    // its kama_sched_io records: with none, no poll can report anything
    int32_t refs;                   // the thread, and each fiber control block not yet freed
    kama_fiber* remote;             // woken from another isolate: a stack, pushed with CAS, taken whole
    kama_sched_io* freed;           // registrations another isolate released: a stack, pushed with CAS, freed here
    kama_fiber* all;                // its live fibers, in a program that declares a region: the landing wakes each
    void* poller;                   // kama_poller_create: the OS queue, and the waker registered with it
    void* waker;                    // token 0; a socket's token is its kama_sched_io
#if defined(KAMA__SCHED_EPOLL)
    struct epoll_event ev[KAMA__SCHED_EVENTS];
    int noPwait2;                   // the kernel predates epoll_pwait2 (5.11): millisecond waits
#if defined(KAMA__SCHED_URING)
    // The ring arm, when the probe found it (`sqes` set); epoll otherwise. The Poller above stays made either way: it
    // holds the waker, whose eventfd the ring watches instead of the epoll set.
    struct io_uring_sqe* sqes;      // NULL: this scheduler runs epoll
    struct io_uring_cqe* cqes;
    unsigned *sqHead, *sqTail, *sqMask, *sqArray, *cqHead, *cqTail, *cqMask;
    unsigned sqLocal;               // the next submission's slot, ahead of the kernel's tail until the next enter
    int ringFd, ringIx;             // the ring's descriptor, and its registered index (decision 5)
    void* ringMap; size_t ringLen, sqesLen;
    kama_sched_io* ringWaiting;     // the sockets with a submission in flight (kama__sched_ringBegin)
    int watchOn, watchFd;           // kama_sched_watchFd's epoll set, while a watcher waits on it
    int setOn;                      // the ring watches the Poller's epoll set (kama__sched_ringSet)
#endif
#elif defined(KAMA__SCHED_KQUEUE)
    kama__kev ev[KAMA__SCHED_EVENTS];
    kama__kev* changes;             // the next wait's changelist
    int32_t nChanges, capChanges;
#else
    void* events;                   // kama_poll_events_new
#endif
};

// ---- the scheduler ----------------------------------------------------------------------------------------------
static inline void kama__sched_unref(kama_sched* s) {
    if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL) != 0) return;
#if defined(KAMA__SCHED_URING)
    if (s->sqes) {                                    // first: closing it ends the waker's poll, the one left in flight
        munmap(s->sqes, s->sqesLen); munmap(s->ringMap, s->ringLen); close(s->ringFd);
    }
#endif
    kama__waker_release(s->waker);
    kama_poller_free(s->poller);
#if defined(KAMA__SCHED_KQUEUE)
    if (s->changes) kama_free(s->changes, (size_t)s->capChanges * sizeof *s->changes, _Alignof(kama__kev));
#elif defined(KAMA__SCHED_POLLER)
    kama_poll_events_free(s->events);
#endif
    if (s->heap) kama_free(s->heap, (size_t)s->heapCap * sizeof *s->heap, _Alignof(kama_fiber*));
    kama_free(s, sizeof *s, _Alignof(kama_sched));
}

#if defined(KAMA__SCHED_URING)
// The ring arm's setup and probe (decisions 6 and 7): 0 with the ring mapped and registered, -1 to run epoll. Any
// refusal is "unavailable": ENOSYS (Podman's seccomp, or no io_uring), EPERM (Docker's seccomp, or
// kernel.io_uring_disabled), EACCES (an SELinux policy), EINVAL (a kernel before 6.1), or an operation the probe lacks.
// KAMA_IO_URING=0 skips it, read here, once per scheduler.
static inline int kama__sched_ringOpen(kama_sched* s) {
    const char* off = getenv("KAMA_IO_URING");
    if (off && off[0] == '0' && off[1] == 0) return -1;
    struct io_uring_params p; memset(&p, 0, sizeof p);
    p.flags = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_SUBMIT_ALL | IORING_SETUP_CQSIZE;
    p.cq_entries = KAMA__SCHED_CQ;
    const int fd = (int)syscall(__NR_io_uring_setup, KAMA__SCHED_SQ, &p);
    if (fd < 0) return -1;
    const unsigned feats = IORING_FEAT_SINGLE_MMAP | IORING_FEAT_NODROP | IORING_FEAT_EXT_ARG;
    _Alignas(struct io_uring_probe) unsigned char pb[sizeof(struct io_uring_probe) + 32 * sizeof(struct io_uring_probe_op)];
    memset(pb, 0, sizeof pb);
    struct io_uring_probe* pr = (struct io_uring_probe*)(void*)pb;
    static const uint8_t need[] = { IORING_OP_POLL_ADD, IORING_OP_ASYNC_CANCEL, IORING_OP_RECV, IORING_OP_SEND };
    int ok = (p.features & feats) == feats && syscall(__NR_io_uring_register, fd, IORING_REGISTER_PROBE, pr, 32) == 0;
    for (size_t i = 0; ok && i < sizeof need; i++)
        ok = need[i] <= pr->last_op && (pr->ops[need[i]].flags & IO_URING_OP_SUPPORTED);
    const size_t sqLen = p.sq_off.array + p.sq_entries * sizeof(unsigned);
    const size_t cqLen = p.cq_off.cqes + p.cq_entries * sizeof(struct io_uring_cqe);
    const size_t len = sqLen > cqLen ? sqLen : cqLen, sqesLen = p.sq_entries * sizeof(struct io_uring_sqe);
    char* ring = ok ? (char*)mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_SQ_RING)
                    : (char*)MAP_FAILED;
    void* sqes = ring != MAP_FAILED
        ? mmap(NULL, sqesLen, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_SQES) : MAP_FAILED;
    // The ring's own descriptor, registered (5.18): each io_uring_enter then skips the descriptor lookup.
    struct io_uring_rsrc_update up; memset(&up, 0, sizeof up); up.offset = -1U; up.data = (uint64_t)fd;
    if (sqes == MAP_FAILED || syscall(__NR_io_uring_register, fd, IORING_REGISTER_RING_FDS, &up, 1) != 1) {
        if (sqes != MAP_FAILED) munmap(sqes, sqesLen);
        if (ring != MAP_FAILED) munmap(ring, len);
        close(fd);
        return -1;
    }
    s->ringFd = fd; s->ringIx = (int)up.offset; s->ringMap = ring; s->ringLen = len; s->sqesLen = sqesLen;
    s->sqes = (struct io_uring_sqe*)sqes;
    s->cqes = (struct io_uring_cqe*)(void*)(ring + p.cq_off.cqes);
    s->sqHead = (unsigned*)(void*)(ring + p.sq_off.head); s->sqTail = (unsigned*)(void*)(ring + p.sq_off.tail);
    s->sqMask = (unsigned*)(void*)(ring + p.sq_off.ring_mask); s->sqArray = (unsigned*)(void*)(ring + p.sq_off.array);
    s->cqHead = (unsigned*)(void*)(ring + p.cq_off.head); s->cqTail = (unsigned*)(void*)(ring + p.cq_off.tail);
    s->cqMask = (unsigned*)(void*)(ring + p.cq_off.ring_mask);
    s->sqLocal = *s->sqTail;
    return 0;
}
static inline void kama__sched_ringWaker(kama_sched* s);
static inline void kama__sched_ringSet(kama_sched* s);
#endif

#if defined(KAMA_ONPANIC)
static inline void kama__sched_land(void);
#endif
// This isolate's scheduler, made the first time it is asked for.
static inline kama_sched* kama_sched_current(void) {
    kama_fiber_thread* t = &kama__fibers;
    if (t->sched) return (kama_sched*)t->sched;
    kama_fiber_root();
    kama_sched* s = (kama_sched*)kama_alloc(sizeof *s, _Alignof(kama_sched));
    if (!s) kama_panic(kama_string_lit("fiber scheduler: out of memory", 30));
    memset(s, 0, sizeof *s);
    s->refs = 1;
    s->poller = kama_poller_create();
    if (s->poller) s->waker = kama_poller_waker(s->poller, 0);
#if defined(KAMA__SCHED_POLLER)
    if (s->waker) s->events = kama_poll_events_new(KAMA__SCHED_EVENTS);
    if (!s->events) s->waker = NULL;
#endif
    if (!s->waker) kama_panic(kama_string_lit("fiber scheduler: the OS readiness queue could not be made", 57));
#if defined(KAMA__SCHED_URING)
    if (kama__sched_ringOpen(s) == 0) {
        struct epoll_event ev; memset(&ev, 0, sizeof ev);   // the ring watches the waker itself: the set is the Pollers'
        (void)epoll_ctl(((kama__poller*)s->poller)->epfd, EPOLL_CTL_DEL, ((kama__waker*)s->waker)->efd, &ev);
        kama__sched_ringWaker(s);
    }
#endif
    t->sched = s;
    t->root.sched = s; t->root.heapIx = -1; t->root.refs = 1;   // the root parks here too, and is never freed
    t->schedEnd = kama_sched_destroy;
#if defined(KAMA_ONPANIC)
    kama_isolate_land = kama__sched_land;
#endif
    return s;
}

// The fiber's last reference is gone: its stack goes back to this thread's idle list, and it lets go of its scheduler.
static inline void kama__sched_drop(kama_fiber* f) {
    if (__atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL) != 0) return;
    kama_sched* s = (kama_sched*)f->sched;
    kama_fiber_free(f);
    kama__sched_unref(s);
}

static inline void kama__sched_push(kama_sched* s, kama_fiber* f) {
    f->next = NULL;
    if (s->tail) s->tail->next = f; else s->head = f;
    s->tail = f;
}
static inline kama_fiber* kama__sched_pop(kama_sched* s) {
    kama_fiber* f = s->head;
    if (f) { s->head = f->next; if (!s->head) s->tail = NULL; f->next = NULL; }
    return f;
}

// ---- timers: a binary min-heap; each fiber knows its slot, so leaving it early is O(log n) ----------------------
static inline void kama__sched_heapPut(kama_sched* s, int32_t i, kama_fiber* f) { s->heap[i] = f; f->heapIx = i; }
static inline void kama__sched_heapUp(kama_sched* s, int32_t i) {
    kama_fiber* f = s->heap[i];
    while (i > 0) {
        int32_t p = (i - 1) / 2;
        if (s->heap[p]->deadline <= f->deadline) break;
        kama__sched_heapPut(s, i, s->heap[p]); i = p;
    }
    kama__sched_heapPut(s, i, f);
}
static inline void kama__sched_heapDown(kama_sched* s, int32_t i) {
    kama_fiber* f = s->heap[i];
    for (;;) {
        int32_t c = 2 * i + 1;
        if (c >= s->heapN) break;
        if (c + 1 < s->heapN && s->heap[c + 1]->deadline < s->heap[c]->deadline) c++;
        if (f->deadline <= s->heap[c]->deadline) break;
        kama__sched_heapPut(s, i, s->heap[c]); i = c;
    }
    kama__sched_heapPut(s, i, f);
}
static inline void kama__sched_timerAdd(kama_sched* s, kama_fiber* f) {
    if (s->heapN == s->heapCap) {
        int32_t nc = s->heapCap ? s->heapCap * 2 : 64;
        kama_fiber** h = (kama_fiber**)kama_alloc((size_t)nc * sizeof *h, _Alignof(kama_fiber*));
        if (!h) kama_panic(kama_string_lit("fiber scheduler: out of memory", 30));
        if (s->heapN) kama_copy(h, s->heap, (size_t)s->heapN * sizeof *h);
        if (s->heap) kama_free(s->heap, (size_t)s->heapCap * sizeof *h, _Alignof(kama_fiber*));
        s->heap = h; s->heapCap = nc;
    }
    s->heap[s->heapN] = f; f->heapIx = s->heapN++;
    kama__sched_heapUp(s, f->heapIx);
}
static inline void kama__sched_timerDel(kama_sched* s, kama_fiber* f) {
    int32_t i = f->heapIx;
    if (i < 0) return;
    f->heapIx = -1;
    kama_fiber* last = s->heap[--s->heapN];
    if (i < s->heapN) { kama__sched_heapPut(s, i, last); kama__sched_heapUp(s, i); kama__sched_heapDown(s, last->heapIx); }
}
static inline void kama__sched_fireTimers(kama_sched* s, uint64_t now) {
    while (s->heapN && s->heap[0]->deadline <= now) {
        kama_fiber* f = s->heap[0];
        kama__sched_timerDel(s, f);
        f->timedOut = 1; f->parked = 0;
        if (f != &kama__fibers.root) kama__sched_push(s, f);   // the root's park sees `parked` clear and returns
    }
}

// ---- parking ----------------------------------------------------------------------------------------------------
// Make `f`, parked on THIS isolate's scheduler, ready. One that is not parked is left alone: a wake is a hint.
static inline void kama_sched_unpark(kama_fiber* f) {
    if (!f->parked) return;
    f->parked = 0;
    kama_sched* s = (kama_sched*)f->sched;
    if (f->heapIx >= 0) kama__sched_timerDel(s, f);
    if (f != &kama__fibers.root) kama__sched_push(s, f);
}

// The running fiber, the root included, on this isolate's scheduler (made on the root's first park).
static inline kama_fiber* kama__sched_self(const char* where, size_t n) {
    kama_fiber* f = kama_fiber_current();
    if (f == &kama__fibers.root) (void)kama_sched_current();
    if (!f->sched) kama_panic(kama_string_lit(where, n));
    return f;
}
static inline void kama__sched_turn(kama_sched* s);
// The park rule's run-time depth (KR-3 step 4, fibers.md decision 3). The compiler refuses a park inside a lasting
// access to `Shared` storage and inside an `@onPanic` region other than an isolate's boundary, so the fiber giving up the
// thread holds no access but what its `scope`'s children were lent, and its recovery slot is empty, its own landing, or its isolate's boundary: the boundary's
// waits are its isolate's, and the switch keeps each fiber's frames and landing (KR-502 step 2 item 3). A debug build
// checks it at both ways a fiber gives the thread up.
static inline void kama__sched_parkClean(void) {
#ifndef NDEBUG
    static const char acc[] = "fiber scheduler: a park inside an open access to a `Shared` value (the park rule missed it)";
    for (const kama_access* a = kama_accesses.head; a; a = a->next)
        if (!(a->modify & KAMA_ACC_CHILD)) kama_panic(kama_string_lit(acc, sizeof acc - 1));
#if defined(KAMA_ONPANIC)
    static const char rec[] = "fiber scheduler: a park inside an `@onPanic` region (the park rule missed it)";
    if (kama_recover_top && !kama__is_disarmed(kama_recover_top) && kama_recover_top->prev != KAMA_RECOVER_BOUNDARY)
        kama_panic(kama_string_lit(rec, sizeof rec - 1));
#endif
#endif
}
#if defined(KAMA_ONPANIC)
// KR-502 step 2 item 3 (F1). A wait the isolate's landing woke this fiber from has been left as a deadline leaves it
// (its record off whatever list held it); the fiber now ends where it waited. Its frames drop what they own on its own
// stack, newest first, and it lands on its own landing (kama__fiber_main), the root on the boundary's. Only while
// recovery is on: inside a destructor it is off, and a wait there keeps waiting while the other fibers end (F3). Such a
// fiber finishes the destructor and ends at the end of the statement the drop was in (kama_land_check, F5), or at a
// wait before then, which it does not enter. Not sooner: a destructor's return is no point a landing may start from,
// since its owner's frame entry is cleared after it, and a field it overwrote, or an element unsafe code drops and then
// writes, still holds the dropped value; a call such as a wait is one.
// KR-734: a fiber waiting inside a body that runs with recovery off, other than a destructor (one that writes through cells
// in two steps, or one C called), can neither end there, which would leave its value half-written or unwind C frames, nor
// wait on, since what it waits for may be what the landing ended. So the process ends, as at a panic inside that body.
static inline int kama__park_ending(void) {
    if (kama__fibers.landing && kama__is_disarmed(kama_recover_top)) {
        static const char why[] = "not recovered: this isolate is ending, and one of its fibers waits inside a body that "
                                  "runs with recovery off, where it cannot end";
        kama_panic(kama_string_lit(why, sizeof why - 1));
    }
    return kama__fibers.landing && kama_recover_top && kama_recover_top != KAMA_RECOVER_BOUNDARY;
}
static inline void kama__park_leave(void) {
    if (kama__park_ending()) kama__land(kama_recover_top);
}
#else
static inline int kama__park_ending(void) { return 0; }
static inline void kama__park_leave(void) { }
#endif
// The next ready fiber's saved registers sit on its own stack, gone cold while every other ready fiber ran: fetch them
// now, so they arrive while this one runs rather than when that one starts. Measured (KR-251): 1.7% less CPU per request
// at 10,000 echo connections, none at 1,000, where they stay cached.
static inline void kama__sched_prefetchNext(const kama_sched* s) {
    const kama_fiber* n = s->head;
    if (n) {
        const char* sp = (const char*)n->sp;
        __builtin_prefetch(sp); __builtin_prefetch(sp + 64); __builtin_prefetch(sp + 128);
    }
}
// The fiber a park may switch to straight away, when a turn of the loop would only hand it over: the root is parked and
// not woken, no wake came from another isolate and no poll is due. Each of those is the loop's to do at once, so any of
// them sends the park there instead. A timer is not: like I/O, timers are checked on the loop's turns, which come at
// least every KAMA_SCHED_POLL_EVERY runs, so a due timer fires at most that many runs late (tokio checks its timers with
// its I/O on the same cadence, its event interval). Refusing while any timer was set turned the switch off for every
// server whose reads carry a deadline. Records another isolate released wait for the next turn the same way. Going
// through the root costs a second switch and a turn on every park: 108 ns against 63 for a round trip between two
// fibers on the M4, measured by bench/pipe/ (KR-264).
static inline kama_fiber* kama__sched_direct(kama_sched* s) {
    if (!s->head || !kama__fibers.root.parked || s->ticks + 1 >= KAMA_SCHED_POLL_EVERY) return NULL;
    if (__atomic_load_n(&s->remote, __ATOMIC_RELAXED)) return NULL;
    s->ticks++;
    kama_fiber* n = kama__sched_pop(s);
    kama__sched_prefetchNext(s);
    return n;
}
// Park the running fiber until something unparks it, or until `deadline` (a kama_now_mono_ns time; 0 for none).
// 1 when it was woken, 0 when the deadline passed. On the root, the park runs the loop until then.
static inline int kama_sched_parkUntil(uint64_t deadline) {
    static const char msg[] = "fiber scheduler: a park outside a fiber";
    kama_fiber* f = kama__sched_self(msg, sizeof msg - 1);
    kama_sched* s = (kama_sched*)f->sched;
    kama__sched_parkClean();
    f->parked = 1; f->timedOut = 0;
    if (deadline) { f->deadline = deadline; kama__sched_timerAdd(s, f); }
    if (f == &kama__fibers.root) { while (f->parked) kama__sched_turn(s); }
    else {
        kama_fiber* n = kama__sched_direct(s);
        if (n) kama__fiber_switchFor(f, n, &kama__fibers.root);   // it ends on the root, as every fiber does
        else kama_fiber_switch(f, &kama__fibers.root);
    }
    return !f->timedOut;
}
static inline void kama_sched_park(void) { (void)kama_sched_parkUntil(0); }
// Let every other ready fiber run once, then carry on.
static inline void kama_sched_yield(void) {
    static const char msg[] = "fiber scheduler: a yield outside a fiber";
    kama_fiber* f = kama__sched_self(msg, sizeof msg - 1);
    if (f == &kama__fibers.root) kama_panic(kama_string_lit(msg, sizeof msg - 1));
    kama__park_leave();   // entered after the landing began: not entered at all
    kama__sched_parkClean();
    kama__sched_push((kama_sched*)f->sched, f);
    kama_fiber_switch(f, &kama__fibers.root);
    kama__park_leave();
}
// At least `ns` nanoseconds.
static inline void kama_sched_sleep(uint64_t ns) {
    kama__park_leave();   // entered after the landing began: not entered at all
    const uint64_t until = kama_now_mono_ns() + ns;
    for (;;) {
        const int woke = kama_sched_parkUntil(until);
        kama__park_leave();
        if (!woke || kama_now_mono_ns() >= until) return;
    }
}

// Wake `f` from ANY isolate. On its own isolate it is an unpark; from another, `f` goes onto its scheduler's remote
// queue with a reference of its own, and that scheduler's waker ends its wait. A second wake while one is in flight is
// the same wake. The caller must hold `f` alive while it calls — a waiter list does, by taking it off under its lock.
static inline void kama_sched_wake(kama_fiber* f) {
    kama_sched* s = (kama_sched*)f->sched;
    if ((void*)s == kama__fibers.sched) { kama_sched_unpark(f); return; }
    int32_t idle = 0;
    if (!__atomic_compare_exchange_n(&f->remoteQueued, &idle, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
    kama_fiber* head = __atomic_load_n(&s->remote, __ATOMIC_RELAXED);
    do { f->remoteNext = head; } while (!__atomic_compare_exchange_n(&s->remote, &head, f, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    kama__waker_wake(s->waker);
}
static inline void kama__sched_drainRemote(kama_sched* s) {
    kama_fiber* f = __atomic_exchange_n(&s->remote, (kama_fiber*)NULL, __ATOMIC_ACQUIRE);
    kama_fiber* fifo = NULL;
    while (f) { kama_fiber* n = f->remoteNext; f->remoteNext = fifo; fifo = f; f = n; }
    while (fifo) {
        kama_fiber* n = fifo->remoteNext;
        fifo->remoteNext = NULL;
        __atomic_store_n(&fifo->remoteQueued, 0, __ATOMIC_RELEASE);
        kama_sched_unpark(fifo);
        kama__sched_drop(fifo);
        fifo = n;
    }
}

// Whether `s` runs the ring arm: built with it, and its probe passed when `s` was made.
static inline int kama__sched_ring(const kama_sched* s) {
#if defined(KAMA__SCHED_URING)
    return s->sqes != NULL;
#else
    (void)s; return 0;
#endif
}

#if defined(KAMA__SCHED_URING)
// ---- the ring arm (KR-253) --------------------------------------------------------------------------------------
// A submission's record, on the stack of the fiber that waits for it (decision 10): its completion's user_data is this
// record's address, and the fiber leaves its wait only once that completion has arrived. Two user_data values name no
// record: 0, a cancel's own completion, the waker's poll and the set's.
typedef struct kama__ring_op { kama_fiber* f; int32_t res; int32_t done; } kama__ring_op;
#define KAMA__RING_WAKER 1u
#define KAMA__RING_SET   2u
static inline int kama__sched_take(kama_sched* s, int timeoutMs);

// Make ready every fiber whose submission completed, and keep the waker's poll armed.
static inline void kama__sched_ringReap(kama_sched* s) {
    unsigned head = *s->cqHead;
    const unsigned tail = __atomic_load_n(s->cqTail, __ATOMIC_ACQUIRE);
    int rearm = 0, set = 0, resetSet = 0;
    for (; head != tail; head++) {
        const struct io_uring_cqe* c = &s->cqes[head & *s->cqMask];
        if (c->user_data == KAMA__RING_WAKER) {       // drain, then clear, as the epoll arm does
            kama__waker* w = (kama__waker*)s->waker; uint64_t v;
            while (read(w->efd, &v, sizeof v) == (long)sizeof v) { }
            kama__waker_seen(w);
            if (!(c->flags & IORING_CQE_F_MORE)) rearm = 1;   // the kernel ended the multishot poll
            continue;
        }
        if (c->user_data == KAMA__RING_SET) { set = 1; if (!(c->flags & IORING_CQE_F_MORE)) resetSet = 1; continue; }
        if (!c->user_data) continue;                  // a cancel's own completion
        kama__ring_op* op = (kama__ring_op*)(uintptr_t)c->user_data;
        op->res = c->res; op->done = 1;
        kama_sched_unpark(op->f);
    }
    __atomic_store_n(s->cqHead, head, __ATOMIC_RELEASE);
    if (rearm) kama__sched_ringWaker(s);
    if (resetSet) kama__sched_ringSet(s);             // before the take, so what comes after it is reported
    if (set) while (kama__sched_take(s, 0) == KAMA__SCHED_EVENTS) { }
}
// Submit what was queued, wait up to `timeoutNs` for a completion (-1: until one comes; 0: not at all), and reap.
static inline void kama__sched_ringEnter(kama_sched* s, int64_t timeoutNs) {
    __atomic_store_n(s->sqTail, s->sqLocal, __ATOMIC_RELEASE);
    struct __kernel_timespec ts; struct io_uring_getevents_arg arg; memset(&arg, 0, sizeof arg);
    if (timeoutNs > 0) {                              // a nanosecond timeout (decision 11), as epoll_pwait2's
        ts.tv_sec = timeoutNs / 1000000000; ts.tv_nsec = timeoutNs % 1000000000;
        arg.ts = (uint64_t)(uintptr_t)&ts;
    }
    const unsigned pending = s->sqLocal - __atomic_load_n(s->sqHead, __ATOMIC_ACQUIRE);
    const long r = syscall(__NR_io_uring_enter, s->ringIx, pending, timeoutNs != 0 ? 1u : 0u,
                           IORING_ENTER_GETEVENTS | IORING_ENTER_REGISTERED_RING | IORING_ENTER_EXT_ARG, &arg, sizeof arg);
    // A signal, the timeout, or completions the kernel holds back until these are reaped (EBUSY): reap, and the loop
    // goes round. Anything else is a defect here, not a state to wait out.
    if (r < 0 && errno != EINTR && errno != ETIME && errno != EBUSY && errno != EAGAIN) {
        static const char msg[] = "fiber scheduler: io_uring_enter failed";
        kama_panic(kama_string_lit(msg, sizeof msg - 1));
    }
    kama__sched_ringReap(s);
}
// The next submission's slot, zeroed. A full queue is submitted first, without waiting.
static inline struct io_uring_sqe* kama__sched_sqe(kama_sched* s) {
    while (s->sqLocal - __atomic_load_n(s->sqHead, __ATOMIC_ACQUIRE) > *s->sqMask) kama__sched_ringEnter(s, 0);
    const unsigned i = s->sqLocal & *s->sqMask;
    struct io_uring_sqe* e = &s->sqes[i];
    memset(e, 0, sizeof *e);
    s->sqArray[i] = i;
    s->sqLocal++;
    return e;
}
// The waker's eventfd, watched by one multishot poll for the scheduler's life (decision 9).
static inline void kama__sched_ringWaker(kama_sched* s) {
    struct io_uring_sqe* e = kama__sched_sqe(s);
    e->opcode = IORING_OP_POLL_ADD; e->fd = ((kama__waker*)s->waker)->efd;
    e->poll32_events = EPOLLIN; e->len = IORING_POLL_ADD_MULTI; e->user_data = KAMA__RING_WAKER;
}
// The epoll set, which under the ring holds only what a `Poller`'s wait registered, watched by one multishot poll from the
// first such wait on. So a fiber that waits in `Poller.wait` can be readied by a wake on its own thread and wait again
// with nothing to cancel: a submission of its own would be in the kernel's hands until it completed.
static inline void kama__sched_ringSet(kama_sched* s) {
    struct io_uring_sqe* e = kama__sched_sqe(s);
    e->opcode = IORING_OP_POLL_ADD; e->fd = ((kama__poller*)s->poller)->epfd;
    e->poll32_events = EPOLLIN; e->len = IORING_POLL_ADD_MULTI; e->user_data = KAMA__RING_SET;
}
// 5b's watcher sees the set through its own, as it sees the waker's eventfd: level, and a pass drains it.
static inline void kama__sched_watchSet(kama_sched* s) {
    struct epoll_event ev; memset(&ev, 0, sizeof ev); ev.events = EPOLLIN;
    if (s->setOn && s->watchOn) (void)epoll_ctl(s->watchFd, EPOLL_CTL_ADD, ((kama__poller*)s->poller)->epfd, &ev);
}
// A socket's submission starts (`dir` 1 a read, 2 a write) and ends. While one is in flight the socket is in
// `ringWaiting`, so 5b's watcher can be told what the ring waits on (KR-412).
static inline void kama__sched_ringBegin(kama_sched_io* io, int32_t dir) {
    kama_sched* s = io->s;
    if (!io->inflight) {
        io->ringPrev = NULL; io->ringNext = s->ringWaiting;
        if (s->ringWaiting) s->ringWaiting->ringPrev = io;
        s->ringWaiting = io;
    }
    io->inflight++;
    if (dir & 1) io->ringIn++; else io->ringOut++;
}
static inline void kama__sched_ringEnd(kama_sched_io* io, int32_t dir) {
    kama_sched* s = io->s;
    if (dir & 1) io->ringIn--; else io->ringOut--;
    if (--io->inflight) return;
    if (io->ringPrev) io->ringPrev->ringNext = io->ringNext; else s->ringWaiting = io->ringNext;
    if (io->ringNext) io->ringNext->ringPrev = io->ringPrev;
    io->ringPrev = io->ringNext = NULL;
}
// Before a window package's wait (KR-412): each socket the ring waits on, armed once in the watcher's epoll set for the
// readiness its wait needs. A `DEFER_TASKRUN` ring tells another thread of a completion only through its registered
// eventfd, which kernels signal late (an RCU grace period, by design since August 2026) or, before May 2026's fix, not
// at all after the first deferral; the socket's own readiness reaches the watcher at once, and the pass that follows
// runs the ring's deferred work and reaps the completion. One-shot, since the watcher's pull disarms what it saw.
static inline void kama__sched_ringArm(kama_sched* s) {
    for (kama_sched_io* io = s->ringWaiting; io; io = io->ringNext) {
        struct epoll_event ev; memset(&ev, 0, sizeof ev);
        ev.events = EPOLLONESHOT | (io->ringIn ? EPOLLIN | EPOLLRDHUP : 0u) | (io->ringOut ? EPOLLOUT : 0u);
        ev.data.ptr = io;
        if (epoll_ctl(s->watchFd, EPOLL_CTL_MOD, (int)io->fd, &ev) != 0 && errno == ENOENT)
            (void)epoll_ctl(s->watchFd, EPOLL_CTL_ADD, (int)io->fd, &ev);
    }
}
// Park until `op` has completed (decision 10). A deadline that passes first submits a cancel and keeps waiting, since
// the kernel may hold the fiber's buffer until the completion arrives. That completion carries -ECANCELED, or the
// result the kernel finished first, and either is the caller's. The isolate's landing (KR-502 step 2 item 3) is that
// deadline, seen before the first park or at any wake: the operation is cancelled and waited out the same way, so its
// fiber ends with nothing the kernel still holds on its stack.
static inline void kama__sched_ringPark(kama_sched* s, kama__ring_op* op, uint64_t deadline) {
    int cancelled = 0;
    while (!op->done) {
        if (!cancelled && !kama__park_ending() && (kama_sched_parkUntil(deadline) || op->done)) continue;   // a hint
        if (cancelled) { (void)kama_sched_parkUntil(0); continue; }   // the cancel's way out is the completion
        struct io_uring_sqe* e = kama__sched_sqe(s);
        e->opcode = IORING_OP_ASYNC_CANCEL; e->addr = (uint64_t)(uintptr_t)op;   // user_data 0: see the reap
        cancelled = 1;
    }
}
// The ring arm's wait for readiness (decision 9): a one-shot poll on the socket, parked on until it completes. 1 when
// it may be ready (a hint, as epoll's: the retry looks), 0 when the deadline cancelled it.
static inline int kama__sched_ringPoll(kama_sched_io* io, int32_t interest, uint64_t deadline) {
    kama_sched* s = io->s;
    kama__ring_op op; op.f = kama_fiber_current(); op.res = 0; op.done = 0;
    struct io_uring_sqe* e = kama__sched_sqe(s);
    e->opcode = IORING_OP_POLL_ADD; e->fd = (int)io->fd;
    e->poll32_events = (interest & 1) ? EPOLLIN | EPOLLRDHUP : EPOLLOUT;   // a hang-up and an error come regardless
    e->user_data = (uint64_t)(uintptr_t)&op;
    const int32_t dir = (interest & 1) ? 1 : 2;
    kama__sched_ringBegin(io, dir);
    kama__sched_ringPark(s, &op, deadline);
    kama__sched_ringEnd(io, dir);
    if (op.res == -ECANCELED) return 0;
    if (op.res > 0) {                                 // a close or an error, kept as the epoll arm keeps it
        if (op.res & (EPOLLRDHUP | EPOLLHUP | EPOLLERR)) io->closed |= 1;
        if (op.res & (EPOLLHUP | EPOLLERR)) io->closed |= 2;
    }
    return 1;
}
#endif

// Whether `io` waits by submissions of its own: a ring scheduler's, but a `Poller`'s.
static inline int kama__sched_ioRing(const kama_sched_io* io) {
#if defined(KAMA__SCHED_URING)
    return io->s->sqes != NULL && !io->inSet;
#else
    (void)io; return 0;
#endif
}

// A socket released with a submission in flight would let the kernel complete into a record that is gone. The
// language rules it out (a parked fiber borrows its socket, so it cannot close or move), and a debug build checks.
static inline void kama__sched_ioIdle(const kama_sched_io* io) {
#ifndef NDEBUG
    static const char msg[] = "fiber scheduler: a socket released while the kernel holds an operation on it";
    if (io->inflight) kama_panic(kama_string_lit(msg, sizeof msg - 1));
#else
    (void)io;
#endif
}

// ---- I/O --------------------------------------------------------------------------------------------------------
static inline void kama__sched_ioReady(kama_sched_io* io, int32_t bits) {
    if (bits & 1) { if (io->reader) { kama_fiber* f = io->reader; io->reader = NULL; kama_sched_unpark(f); } else io->ready |= 1; }
    if (bits & 2) { if (io->writer) { kama_fiber* f = io->writer; io->writer = NULL; kama_sched_unpark(f); } else io->ready |= 2; }
}

#if defined(KAMA__SCHED_KQUEUE)
// Drop every queued change that names `io`.
static inline void kama__sched_purge(kama_sched* s, kama_sched_io* io) {
    int32_t k = 0;
    for (int32_t i = 0; i < s->nChanges; i++) if ((void*)(uintptr_t)s->changes[i].udata != (void*)io) s->changes[k++] = s->changes[i];
    s->nChanges = k;
}
static inline void kama__sched_change(kama_sched* s, ptrdiff_t fd, int16_t filter, uint16_t flags, void* io) {
    if (s->nChanges == s->capChanges) {
        int32_t nc = s->capChanges ? s->capChanges * 2 : 32;
        kama__kev* c = (kama__kev*)kama_alloc((size_t)nc * sizeof *c, _Alignof(kama__kev));
        if (!c) kama_panic(kama_string_lit("fiber scheduler: out of memory", 30));
        if (s->nChanges) kama_copy(c, s->changes, (size_t)s->nChanges * sizeof *c);
        if (s->changes) kama_free(s->changes, (size_t)s->capChanges * sizeof *c, _Alignof(kama__kev));
        s->changes = c; s->capChanges = nc;
    }
    KAMA__KEV_SET(&s->changes[s->nChanges], fd, filter, flags, 0, 0, io);
    s->nChanges++;
}
#endif
#if defined(KAMA__SCHED_POLLER)
// The Poller holds a socket only while a fiber waits on it, for what the waiting fibers want.
static inline void kama__sched_arm(kama_sched_io* io) {
    const int32_t want = (io->reader ? 1 : 0) | (io->writer ? 2 : 0);
    if (want == io->armed) return;
    if (want == 0) { (void)kama_poller_remove(io->s->poller, io->fd); io->armed = 0; return; }
    if (kama_poller_add(io->s->poller, io->fd, want, (uint64_t)(uintptr_t)io) == 0) io->armed = want;
    else { io->armed = 0; kama__sched_ioReady(io, want); }   // it cannot be watched: the retry meets the error
}
#endif

// Register `fd` with this isolate's scheduler, in the record `io` the caller holds. -1 when the OS refuses it (errno
// set): a regular file, which no readiness queue watches (those go to the offload pool, decision 8), or a device such
// as /dev/null (epoll EPERM, kqueue EINVAL).
static inline int kama__sched_ioInit(kama_sched_io* io, ptrdiff_t fd, int poller) {
    kama_sched* s = kama_sched_current();
    memset(io, 0, sizeof *io);
    io->fd = fd; io->s = s;
#if defined(KAMA__SCHED_URING)
    io->inSet = poller && kama__sched_ring(s);
#else
    (void)poller;
#endif
#if defined(KAMA__SCHED_EPOLL)
    struct epoll_event ev; memset(&ev, 0, sizeof ev);
    ev.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET;
    ev.data.ptr = io;
    if (!kama__sched_ioRing(io) && epoll_ctl(((kama__poller*)s->poller)->epfd, EPOLL_CTL_ADD, (int)fd, &ev) != 0) return -1;
#if defined(KAMA__SCHED_URING)
    if (io->inSet && !s->setOn) { s->setOn = 1; kama__sched_ringSet(s); kama__sched_watchSet(s); }
#endif
#elif defined(KAMA__SCHED_KQUEUE)
    // At once, not on the next wait's changelist: a socket may move to another isolate before that wait, and a
    // change still queued here would then register a record the other isolate has already released.
    kama__kev ch; KAMA__KEV_SET(&ch, fd, EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, io);
    if (kama__kevent(((kama__poller*)s->poller)->kq, &ch, 1, NULL, 0, NULL) != 0) return -1;
#endif
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
    s->ios++;
    return 0;
}
static inline int kama_sched_io_init(kama_sched_io* io, ptrdiff_t fd) { return kama__sched_ioInit(io, fd, 0); }
// A registration that lives as long as its descriptor's owner: a socket's, a pipe end kama made, a Poller's (`poller`).
static inline kama_sched_io* kama__sched_ioOpen(ptrdiff_t fd, int poller) {
    kama_sched_io* io = (kama_sched_io*)kama_alloc(sizeof *io, _Alignof(kama_sched_io));
    if (!io) { errno = ENOMEM; return NULL; }
    if (kama__sched_ioInit(io, fd, poller) != 0) { const int e = errno; kama_free(io, sizeof *io, _Alignof(kama_sched_io)); errno = e; return NULL; }
    return io;
}
static inline kama_sched_io* kama_sched_io_open(ptrdiff_t fd) { return kama__sched_ioOpen(fd, 0); }
// Take `io` off the scheduler, before its descriptor closes (decision 13: epoll watches the open file description, so
// a descriptor dup'd elsewhere would keep a closed one's registration alive). A fiber still waiting on it is woken,
// and its retry meets the closed socket. The record itself stays the caller's.
static inline void kama_sched_io_fini(kama_sched_io* io) {
    kama_sched* s = io->s;
    kama__sched_ioIdle(io);
    kama_fiber* r = io->reader; kama_fiber* w = io->writer;
    io->reader = io->writer = NULL;
#if defined(KAMA__SCHED_EPOLL)
    struct epoll_event ev; memset(&ev, 0, sizeof ev);
    if (!kama__sched_ioRing(io)) (void)epoll_ctl(((kama__poller*)s->poller)->epfd, EPOLL_CTL_DEL, (int)io->fd, &ev);
#elif defined(KAMA__SCHED_KQUEUE)
    kama__sched_purge(s, io);                         // a change not yet applied would name freed memory
    kama__kev del[2];
    KAMA__KEV_SET(&del[0], io->fd, EVFILT_READ, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    KAMA__KEV_SET(&del[1], io->fd, EVFILT_WRITE, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    kama__kev res[2];
    (void)kama__kevent(((kama__poller*)s->poller)->kq, del, 2, res, 2, NULL);   // ENOENT for one never added: fine
#else
    if (io->armed) (void)kama_poller_remove(s->poller, io->fd);
#endif
    if (r) kama_sched_unpark(r);
    if (w) kama_sched_unpark(w);
    s->ios--;
    kama__sched_unref(s);
}
static inline void kama_sched_io_close(kama_sched_io* io) {
    kama_sched_io_fini(io);
    kama_free(io, sizeof *io, _Alignof(kama_sched_io));
}

// After an I/O call on `io` reported WouldBlock: park until it may be ready for `interest` (1 read, 2 write), or until
// `deadline` (0 for none). 1 when it may be ready — a hint: retry the call — and 0 when the deadline passed.
// A stream call in direction `interest` came back short: the socket's buffer was drained (a read) or filled (a write)
// just now, so every readiness reported for that direction is spent (no poll can have run since the call: this fiber
// has not switched), and an edge-triggered queue reports the next change. The next call in that direction parks first
// (kama_sched_io_drained) instead of making a system call that could only fail with EAGAIN: tokio's rule, tokio#5866.
// Not once a close or an error was reported: the queue reports that only once, often with the last data, so the next
// call must make its system call to meet it, or it would park for an edge that never comes (tokio keeps its closed
// bits for the same reason). The Poller arm watches a socket only while a fiber waits on it: a short call tells it
// nothing.
static inline void kama_sched_io_short(kama_sched_io* io, int32_t interest) {
#if !defined(KAMA__SCHED_POLLER)
    if (io->closed & interest) return;
    io->drained |= interest;
    io->ready &= ~interest;
#else
    (void)io; (void)interest;
#endif
}
// Whether the next call in direction `interest` parks first, because the last one came back short. Once: it clears.
static inline int kama_sched_io_drained(kama_sched_io* io, int32_t interest) {
    if (!(io->drained & interest)) return 0;
    io->drained &= ~interest;
    return 1;
}
// At the isolate's landing (KR-502 step 2 item 3) the wait answers as its deadline would: at once, registering nothing,
// or once woken, its record cleared as below; the ring's poll is cancelled and waited out (kama__sched_ringPark). The
// caller's fiber then ends where it waited (kama__net_leave), after the caller has released what it holds.
static inline int kama_sched_io_wait(kama_sched_io* io, int32_t interest, uint64_t deadline) {
    static const char msg[] = "fiber scheduler: an I/O wait outside a fiber";
    kama_fiber* f = kama__sched_self(msg, sizeof msg - 1);
    if (kama__park_ending()) return 0;
#if defined(KAMA__SCHED_URING)
    if (kama__sched_ioRing(io)) return kama__sched_ringPoll(io, interest, deadline) && !kama__park_ending();
#endif
#if !defined(KAMA__SCHED_POLLER)
    if (io->ready & interest) { io->ready &= ~interest; return 1; }   // it came while nobody waited
#endif
    if (interest & 1) io->reader = f; else io->writer = f;
#if defined(KAMA__SCHED_KQUEUE)
    if (interest & 2) kama__sched_change(io->s, io->fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, io);
#elif defined(KAMA__SCHED_POLLER)
    kama__sched_arm(io);
    // A descriptor the Poller refuses (/dev/null under kqueue) was answered at once by kama__sched_ioReady, which took
    // this fiber off the record before it parked, so its wake was lost: it may be ready, and the call meets the reason.
    if ((interest & 1 ? io->reader : io->writer) != f) return 1;
#endif
    const int woke = kama_sched_parkUntil(deadline);
    if (io->reader == f) io->reader = NULL;          // timed out, or woken by something else: not waiting now
    if (io->writer == f) io->writer = NULL;
#if defined(KAMA__SCHED_KQUEUE)
    if (interest & 2) kama__sched_purge(io->s, io);  // woken before a wait applied it: no change outlives its wait
#elif defined(KAMA__SCHED_POLLER)
    kama__sched_arm(io);
#endif
    return woke && !kama__park_ending();
}

#if defined(KAMA__SCHED_URING)
// A stream read through the ring (decision 2): a RECV into the caller's buffer, parked on until it completes, and its
// completion carries the data. The count, or -1 with errno set: TimedOut when the deadline cancelled it first. A short
// one marks the socket drained, as a short recv does, so the next read goes to the ring without a system call.
static inline ptrdiff_t kama__sched_ringRecv(kama_sched_io* io, uint8_t* buf, size_t n, uint64_t deadline) {
    kama_sched* s = io->s;
    const unsigned len = n > 0x7fffffffu ? 0x7fffffffu : (unsigned)n;   // a submission's length is 32 bits
    for (;;) {
        kama__ring_op op; op.f = kama_fiber_current(); op.res = 0; op.done = 0;
        struct io_uring_sqe* e = kama__sched_sqe(s);
        e->opcode = IORING_OP_RECV; e->fd = (int)io->fd;
        e->addr = (uint64_t)(uintptr_t)buf; e->len = len;
        e->user_data = (uint64_t)(uintptr_t)&op;
        kama__sched_ringBegin(io, 1);
        kama__sched_ringPark(s, &op, deadline);
        kama__sched_ringEnd(io, 1);
        if (op.res >= 0) {
            KAMA__KERNEL_WROTE(buf, op.res);   // a RECV's bytes, which MSan sees for a recv() and not here
            if (op.res > 0 && (unsigned)op.res < len) kama_sched_io_short(io, 1);
            return op.res;
        }
        if (op.res == -ECANCELED) { errno = ETIMEDOUT; return -1; }
        if (op.res == -EINTR) continue;
        // A kernel that answers a non-blocking socket rather than waiting on it: wait for readiness, then submit again.
        if (op.res == -EAGAIN) {
            if (!kama__sched_ringPoll(io, 1, deadline)) { errno = ETIMEDOUT; return -1; }
            continue;
        }
        errno = -op.res;
        return -1;
    }
}
#endif

#if defined(KAMA__SCHED_URING)
// A stream write through the ring (decisions 2 and 11): a SEND from the caller's buffer, parked on until it completes,
// so the buffer is the caller's again only once the kernel has let go of it. On x86-64 kama_net_write sends every write
// here. Elsewhere it makes the system call first, and comes here only when that would block, or after a short one. The count, which may be short as a send's is, and
// then marks the socket full, as a short send does; or -1 with errno set: TimedOut when the deadline cancelled it first,
// and BrokenPipe, never SIGPIPE, for a peer that has gone (KAMA__SEND_FLAGS, as kama_send passes).
static inline ptrdiff_t kama__sched_ringSend(kama_sched_io* io, const uint8_t* buf, size_t n, uint64_t deadline) {
    kama_sched* s = io->s;
    const unsigned len = n > 0x7fffffffu ? 0x7fffffffu : (unsigned)n;   // a submission's length is 32 bits
    for (;;) {
        kama__ring_op op; op.f = kama_fiber_current(); op.res = 0; op.done = 0;
        struct io_uring_sqe* e = kama__sched_sqe(s);
        e->opcode = IORING_OP_SEND; e->fd = (int)io->fd; e->msg_flags = KAMA__SEND_FLAGS;
        e->addr = (uint64_t)(uintptr_t)buf; e->len = len;
        e->user_data = (uint64_t)(uintptr_t)&op;
        kama__sched_ringBegin(io, 2);
        kama__sched_ringPark(s, &op, deadline);
        kama__sched_ringEnd(io, 2);
        if (op.res >= 0) {
            if (op.res > 0 && (unsigned)op.res < len) kama_sched_io_short(io, 2);
            return op.res;
        }
        if (op.res == -ECANCELED) { errno = ETIMEDOUT; return -1; }
        if (op.res == -EINTR) continue;
        // A kernel that answers a non-blocking socket rather than waiting on it: wait for room, then submit again.
        if (op.res == -EAGAIN) {
            if (!kama__sched_ringPoll(io, 2, deadline)) { errno = ETIMEDOUT; return -1; }
            continue;
        }
        errno = -op.res;
        return -1;
    }
}
#endif

// Release `io` from ANY isolate (decision 13, as corrected): on its own, close it; from another, take the socket off
// its scheduler's queue from here and hand the record back, for its scheduler to free after the batch of events it
// may be reading (see RELEASE). The socket's descriptor must still be open: it closes after this.
static inline void kama_sched_io_release(kama_sched_io* io) {
    kama_sched* s = io->s;
    if ((void*)s == kama__fibers.sched) { kama_sched_io_close(io); return; }
    kama__sched_ioIdle(io);
#if defined(KAMA__SCHED_EPOLL)
    struct epoll_event ev; memset(&ev, 0, sizeof ev);
    if (!kama__sched_ioRing(io)) (void)epoll_ctl(((kama__poller*)s->poller)->epfd, EPOLL_CTL_DEL, (int)io->fd, &ev);
#elif defined(KAMA__SCHED_KQUEUE)
    kama__kev del[2], res[2];
    KAMA__KEV_SET(&del[0], io->fd, EVFILT_READ, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    KAMA__KEV_SET(&del[1], io->fd, EVFILT_WRITE, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    (void)kama__kevent(((kama__poller*)s->poller)->kq, del, 2, res, 2, NULL);
#endif
    // The Poller arm holds a socket only while one of its own fibers waits on it, and none can: the socket is here.
    kama_sched_io* head = __atomic_load_n(&s->freed, __ATOMIC_ACQUIRE);
    do {
        if (head == KAMA__SCHED_GONE) {               // it has ended: no batch of its can name the record
            kama_free(io, sizeof *io, _Alignof(kama_sched_io));
            kama__sched_unref(s);
            return;
        }
        io->freedNext = head;
    } while (!__atomic_compare_exchange_n(&s->freed, &head, io, 1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE));
}
// Free what other isolates released; `gone` marks the list so a later release frees its own.
static inline void kama__sched_drainFreed(kama_sched* s, int gone) {
    if (!gone && !__atomic_load_n(&s->freed, __ATOMIC_RELAXED)) return;
    kama_sched_io* io = __atomic_exchange_n(&s->freed, gone ? KAMA__SCHED_GONE : (kama_sched_io*)NULL, __ATOMIC_ACQ_REL);
    int32_t n = 0;
    while (io && io != KAMA__SCHED_GONE) {
        kama_sched_io* next = io->freedNext;
        kama_free(io, sizeof *io, _Alignof(kama_sched_io));
        n++;
        io = next;
    }
    if (n) { s->ios -= n; __atomic_sub_fetch(&s->refs, n, __ATOMIC_ACQ_REL); }   // the thread's own reference outlives this
}

#if defined(KAMA__SCHED_EPOLL)
// What a wait on the epoll set reported.
static inline void kama__sched_took(kama_sched* s, int n) {
    for (int i = 0; i < n; i++) {
        kama_sched_io* io = (kama_sched_io*)s->ev[i].data.ptr;
        if (!io) {                                    // the waker (token 0): drain, then clear, as kama_poller_wait does
            kama__waker* w = (kama__waker*)s->waker; uint64_t v;
            while (read(w->efd, &v, sizeof v) == (long)sizeof v) { }
            kama__waker_seen(w);
            continue;
        }
        const uint32_t ev = s->ev[i].events;
        int32_t bits = 0;
        if (ev & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR)) bits |= 1;
        if (ev & (EPOLLOUT | EPOLLHUP | EPOLLERR)) bits |= 2;
        if (ev & (EPOLLRDHUP | EPOLLHUP | EPOLLERR)) io->closed |= 1;   // reported once: kama_sched_io_short
        if (ev & (EPOLLHUP | EPOLLERR)) io->closed |= 2;
        kama__sched_ioReady(io, bits);
    }
}
#if defined(KAMA__SCHED_URING)
static inline int kama__sched_take(kama_sched* s, int timeoutMs) {
    const int n = epoll_wait(((kama__poller*)s->poller)->epfd, s->ev, KAMA__SCHED_EVENTS, timeoutMs);
    kama__sched_took(s, n);
    return n;
}
#endif
#endif
// Wait for I/O, a remote wake or `timeoutNs` (-1: until something comes), and make ready what came.
static inline void kama__sched_wait(kama_sched* s, int64_t timeoutNs) {
#if defined(KAMA__SCHED_EPOLL)
#if defined(KAMA__SCHED_URING)
    if (kama__sched_ring(s)) { kama__sched_ringEnter(s, timeoutNs); return; }
#endif
    kama__poller* p = (kama__poller*)s->poller;
    int n = -1;
#if defined(SYS_epoll_pwait2) && !defined(__ANDROID__)
    // A nanosecond timeout (decision 11): epoll_wait's is in milliseconds, which a timer heap rounds up a whole one.
    // Not on Android, whose app seccomp filter answers it with SIGSYS (API 34, syscall 441), and a process an app
    // starts inherits that filter.
    if (!s->noPwait2 && timeoutNs >= 0) {
        struct timespec ts; ts.tv_sec = (time_t)(timeoutNs / 1000000000); ts.tv_nsec = (long)(timeoutNs % 1000000000);
        n = (int)syscall(SYS_epoll_pwait2, p->epfd, s->ev, KAMA__SCHED_EVENTS, &ts, NULL, 0);
        if (n < 0 && errno == ENOSYS) s->noPwait2 = 1;
    }
    if (s->noPwait2 || timeoutNs < 0)
#endif
    {
        int timeoutMs = timeoutNs < 0 ? -1 : (int)((timeoutNs + 999999) / 1000000);   // rounded up: never early
        n = epoll_wait(p->epfd, s->ev, KAMA__SCHED_EVENTS, timeoutMs);
    }
    kama__sched_took(s, n);
#elif defined(KAMA__SCHED_KQUEUE)
    kama__poller* p = (kama__poller*)s->poller;
    struct timespec ts; struct timespec* pts = NULL;
    if (timeoutNs >= 0) { ts.tv_sec = (time_t)(timeoutNs / 1000000000); ts.tv_nsec = (long)(timeoutNs % 1000000000); pts = &ts; }
    int n = kama__kevent(p->kq, s->changes, s->nChanges, s->ev, KAMA__SCHED_EVENTS, pts);
    s->nChanges = 0;                                  // applied, whatever the wait then returned
    for (int i = 0; i < n; i++) {
        const kama__kev* k = &s->ev[i];
        if (k->filter == EVFILT_USER) { kama__waker_seen((kama__waker*)s->waker); continue; }
        kama_sched_io* io = (kama_sched_io*)(uintptr_t)k->udata;
        if (!io) continue;
        // A child's exit (EVFILT_PROC, kama__proc_park) wakes its waiter as a read would.
        int32_t bits = k->filter == EVFILT_READ || k->filter == EVFILT_PROC ? 1 : k->filter == EVFILT_WRITE ? 2 : 0;
        if (k->flags & EV_ERROR) bits = 3;            // a change was refused: the retry meets the reason
        if (k->flags & EV_EOF) bits |= 1;
        if (k->flags & (EV_EOF | EV_ERROR)) io->closed |= bits;   // reported once: kama_sched_io_short
        kama__sched_ioReady(io, bits);
    }
#else
    int32_t timeoutMs = timeoutNs < 0 ? -1 : (int32_t)((timeoutNs + 999999) / 1000000);
#if defined(_WIN32)
    // The port's own timeout is the ~15.6 ms tick, so a fiber's 1 ms sleep took 15.5 ms. A deadline also sets the
    // scheduler's high-resolution timer, whose wait packet ends the wait first (KR-3 step 8, C2): a fiber sleeps as a
    // thread does. The wait keeps its milliseconds too, as Go's does, so a packet that never came would cost one tick,
    // never the isolate (fiber_sched's check 49). A poll (0) and an open wait (-1) are as before, and the timer stands
    // down when no deadline is left.
    if (timeoutNs > 0 && s->heapN) kama__poller_timerAt(s->poller, s->heap[0]->deadline);
    else if (timeoutNs < 0) kama__poller_timerClear(s->poller);
#endif
    int32_t n = kama_poller_wait(s->poller, s->events, timeoutMs);
    for (int32_t i = 0; i < n; i++) {
        const uint64_t token = kama_poll_events_token(s->events, i);
        if (token == 0) continue;                    // the waker, already cleared and drained by the Poller
        kama_sched_io* io = (kama_sched_io*)(uintptr_t)token;
        kama__sched_ioReady(io, kama_poll_events_bits(s->events, i));
        kama__sched_arm(io);
    }
#endif
}

// ---- fibers -----------------------------------------------------------------------------------------------------
// A fiber that will run `entry(arg)` on this isolate's scheduler, ready now. Join it or detach it.
static inline kama_fiber* kama_sched_spawn(void (*entry)(void*), void* arg, size_t stack) {
    kama_sched* s = kama_sched_current();
    kama_fiber* f = kama_fiber_new(entry, arg, stack);
    f->sched = s; f->refs = 1; f->heapIx = -1; f->parked = 0; f->timedOut = 0; f->detached = 0;
    f->remoteQueued = 0; f->joiner = NULL; f->remoteNext = NULL; f->deadline = 0;
    f->scope = NULL; f->scopePrev = NULL; f->scopeNext = NULL;
#if defined(KAMA_ONPANIC)
    f->allPrev = NULL; f->allNext = s->all;
    if (s->all) s->all->allPrev = f;
    s->all = f;
    // Started where recovery is on, on a boundary's isolate: the fiber has a landing of its own, and the isolate's landing
    // ends it, before it starts if the landing has begun (its spawner's own code ran on after a destructor's wait, F3).
    // Started in a destructor, where recovery is off, it is that destructor's, and runs to its end (KR-502 step 2 item 3).
    // Started in a body that writes through cells in two steps (KR-734), it is armed: ending it cuts none of that body,
    // which its spawner runs, and the spawner's own wait there ends the process at the landing (kama__park_ending).
    f->armed = kama_isolate_end && kama_recover_top;   /* only a boundary's isolate keeps a record */
    f->cancelled = f->armed && kama__fibers.landing;
#endif
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
    s->live++;
    kama__sched_push(s, f);
    return f;
}
// Park until `f` has ended, then free it. From a fiber of the same isolate, or its root. 1 when `f` ended at its isolate's
// landing, so its entry returned nothing (KR-502 step 2 item 3). The landing does not end this wait (F2): `f` may hold
// pointers into the frame that started it, so the join waits for `f` to end too, and only then does this fiber end, with
// `f` not yet freed: the handle's drop joins again, finds it ended, and frees it.
static inline int32_t kama_sched_join(kama_fiber* f) {
    static const char msg[] = "fiber scheduler: a join outside a fiber";
    kama_fiber* me = kama__sched_self(msg, sizeof msg - 1);
    while (!f->done) { f->joiner = me; kama_sched_park(); }
    f->joiner = NULL;
    kama__park_leave();
    const int32_t landed = f->landed;
    kama__sched_drop(f);
    return landed;
}
// Nobody will join `f`: the scheduler frees it when it ends.
static inline void kama_sched_detach(kama_fiber* f) {
    f->detached = 1;
    if (f->done) kama__sched_drop(f);
}

// A fiber switched back to the root. One that ended leaves its scope's list, and wakes its scope's waiter when it was
// the last, and its joiner.
static inline void kama__sched_cameBack(kama_sched* s, kama_fiber* f) {
    if (!f->done) return;
    s->live--;
#if defined(KAMA_ONPANIC)
    if (f->allPrev) f->allPrev->allNext = f->allNext; else s->all = f->allNext;
    if (f->allNext) f->allNext->allPrev = f->allPrev;
    f->allPrev = f->allNext = NULL;
#endif
    kama_fiber_scope* sc = (kama_fiber_scope*)f->scope;
    if (sc) {
        if (f->scopePrev) f->scopePrev->scopeNext = f->scopeNext; else sc->head = f->scopeNext;
        if (f->scopeNext) f->scopeNext->scopePrev = f->scopePrev;
        f->scope = NULL;
        if (!sc->head && sc->waiter) kama_sched_unpark(sc->waiter);
    }
    if (f->joiner) kama_sched_unpark(f->joiner);
    if (f->detached) kama__sched_drop(f);
}
// One turn of the loop, on the root: the next ready fiber runs until it switches back, or with none ready, a wait for
// I/O, a timer or a remote wake.
static inline void kama__sched_turn(kama_sched* s) {
    const int8_t rootParked = kama__fibers.root.parked;
    kama__sched_drainFreed(s, 0);
    kama__sched_drainRemote(s);
    kama__sched_fireTimers(s, s->heapN ? kama_now_mono_ns() : 0);
    if (rootParked && !kama__fibers.root.parked) return;   // the root's own wake came, and is never queued: no wait
    kama_fiber* f = kama__sched_pop(s);
    if (f) {
        // With nothing registered no poll can report anything, and a remote wake needs none, since this turn already drained
        // that queue. The OS's wait is the costliest thing a turn can do (`kevent` about 10 µs on an M4, KR-264, until `kama__kevent`), so fibers
        // that only talk to each other never pay for it.
        if (++s->ticks >= KAMA_SCHED_POLL_EVERY) { s->ticks = 0; if (s->ios) kama__sched_wait(s, 0); }
        kama__sched_prefetchNext(s);
        kama_fiber_switch(&kama__fibers.root, f);
        kama__sched_cameBack(s, kama__fibers.from);           // it may have parked straight into another: this one came back
        return;
    }
    int64_t timeout = -1;
    if (s->heapN) {
        const uint64_t now = kama_now_mono_ns(), at = s->heap[0]->deadline;
        timeout = at > now ? (int64_t)(at - now) : 0;
    }
    kama__sched_wait(s, timeout);
}
// Run this isolate's fibers until every one has ended. On the thread's own context, not on a fiber.
static inline void kama_sched_run(void) {
    kama_sched* s = kama_sched_current();
    if (kama_fiber_current() != &kama__fibers.root) kama_panic(kama_string_lit("fiber scheduler: run from inside a fiber", 40));
    while (s->live) kama__sched_turn(s);
}

// ---- a loop the host owns (KR-281 decision 5) ----------------------------------------------------------------------
// std::app's loop runs where the scheduler cannot wait: flat out at every refresh, in a window package's wait, in a
// looper or a run loop. So the loop hands the thread to this isolate's fibers itself, between its ticks.
//
// A PASS (5a) never waits. It takes the remote wakes, fires the due timers, polls I/O with a zero timeout, and runs each
// fiber that was ready when it began until that fiber parks. One made ready meanwhile runs in the next pass, so a fiber
// that yields in a loop cannot hold the tick off. An isolate that never made a scheduler pays one test. On a fiber other
// than the root (a `run` called inside one) the pass polls the same way and then yields, which runs the others once.
static inline void kama_sched_pass(void) {
    kama_sched* s = (kama_sched*)kama__fibers.sched;
    if (!s) return;
    kama__sched_drainFreed(s, 0);
    kama__sched_drainRemote(s);
    kama__sched_fireTimers(s, s->heapN ? kama_now_mono_ns() : 0);
    // With nothing registered no poll can report anything, unless a remote wake left the waker set: then the poll takes
    // its signal, so a watcher (below) waiting on this queue does not see it again.
    if (s->ios || __atomic_load_n(&((kama__waker*)s->waker)->pending, __ATOMIC_ACQUIRE)) {
        s->ticks = 0;                                      // polled: the turn's own count starts again
        kama__sched_wait(s, 0);
        kama__sched_drainRemote(s);                        // a wake that landed before the poll took its signal
    }
    if (kama_fiber_current() != &kama__fibers.root) { if (s->head) kama_sched_yield(); return; }
    kama_fiber* const last = s->tail;
    if (!last) return;
    for (kama_fiber* f = kama__sched_pop(s); f; f = kama__sched_pop(s)) {
        kama_fiber_switch(&kama__fibers.root, f);          // the root is not parked, so no park switches past it
        kama__sched_cameBack(s, kama__fibers.from);
        if (f == last) break;
    }
}
// Before the host's loop sleeps: hand the OS what the last pass queued and did not submit (kqueue's changelist, where a
// writer's interest rides the next wait; the ring's submissions; the sockets AFD polls only from a wait on Windows), so
// the wait the loop is about to make is the one that reports it. Answers the instant by which the loop must wake for a
// pass (5c): now when a fiber is ready, else the earliest timer, else UINT64_MAX.
static inline uint64_t kama_sched_hostWait(void) {
    kama_sched* s = (kama_sched*)kama__fibers.sched;
    if (!s) return UINT64_MAX;
#if defined(KAMA__SCHED_KQUEUE)
    if (s->nChanges) kama__sched_wait(s, 0);
#elif defined(KAMA__SCHED_URING)
    if (kama__sched_ring(s)) {
        if (s->sqLocal != *s->sqTail) kama__sched_wait(s, 0);
        if (s->watchOn) kama__sched_ringArm(s);   // KR-412: what the ring waits on, the watcher sees
    }
#elif defined(_WIN32) && defined(KAMA__SCHED_POLLER)
    if (((kama__poller*)s->poller)->queue) kama__sched_wait(s, 0);
#endif
    if (s->head) return 0;
    return s->heapN ? s->heap[0]->deadline : UINT64_MAX;
}
// The descriptor a thread other than this isolate's waits on to learn that a pass has work (5b's watcher), or -1 where
// there is none (the Poller arm: Windows answers with kama_sched_watchPort, and the poll(2) arm, which only tests reach
// on these hosts, has no watcher). On the loop's thread. kqueue and epoll: the queue itself, which is readable
// while it holds an event. The ring: an epoll set of the watcher's own (KR-412), holding the waker's eventfd and,
// armed before each package wait (kama__sched_ringArm), the sockets the ring waits on. Neither the ring's descriptor
// nor an eventfd registered with it reaches another thread in time: the descriptor reported a completion only at the
// poll's timeout (1,957 ms late, Linux 7.0), and the eventfd's signal is deferred by kernels (bench/fiber/ring_eventfd.c).
// `*drains` says the watcher pulls the set's events before each wake it sends (kama_sched_watchDrain), which disarms
// the sockets it saw. Made at the first ask, and let go by kama_sched_unwatch.
static inline int kama_sched_watchFd(int* drains) {
    kama_sched* s = (kama_sched*)kama__fibers.sched;
    *drains = 0;
    if (!s) return -1;
#if defined(KAMA__SCHED_KQUEUE)
    return ((kama__poller*)s->poller)->kq;
#elif defined(KAMA__SCHED_EPOLL)
#if defined(KAMA__SCHED_URING)
    if (kama__sched_ring(s)) {
        *drains = 1;
        if (s->watchOn) return s->watchFd;
        const int q = epoll_create1(EPOLL_CLOEXEC);
        if (q < 0) return -1;
        struct epoll_event ev; memset(&ev, 0, sizeof ev); ev.events = EPOLLIN;   // level: a pass drains it
        if (epoll_ctl(q, EPOLL_CTL_ADD, ((kama__waker*)s->waker)->efd, &ev) != 0) { close(q); return -1; }
        s->watchOn = 1; s->watchFd = q;
        kama__sched_watchSet(s);
        kama__sched_ringArm(s);
        return q;
    }
#endif
    return ((kama__poller*)s->poller)->epfd;
#else
    return -1;
#endif
}
// The watcher's pull, on its own thread, before each wake it sends: the ring's set gives up what it reported.
static inline void kama_sched_watchDrain(int fd) {
#if defined(KAMA__SCHED_URING)
    struct epoll_event ev[16];
    while (epoll_wait(fd, ev, 16, 0) == 16) { }
#else
    (void)fd;
#endif
}
static inline void kama_sched_unwatch(void) {
#if defined(KAMA__SCHED_URING)
    kama_sched* s = (kama_sched*)kama__fibers.sched;
    if (s && s->watchOn) {
        close(s->watchFd);
        s->watchOn = 0;
    }
#endif
}
#if defined(_WIN32) && defined(KAMA__SCHED_POLLER)
// Windows' answer for 5b's watcher (KR-398): the scheduler's completion port, or NULL before a scheduler exists. A
// port cannot be watched without taking from it, so the watcher posts back each packet it takes (kama_app.h).
static inline void* kama_sched_watchPort(void) {
    kama_sched* s = (kama_sched*)kama__fibers.sched;
    return s ? ((kama__poller*)s->poller)->port : NULL;
}
#endif

// ---- scopes -----------------------------------------------------------------------------------------------------
// A fiber spawned into `sc`: the scope never joins its children one by one, so the scheduler frees each as it ends.
static inline void kama_sched_scopeSpawn(kama_fiber_scope* sc, void (*entry)(void*), void* arg, size_t stack) {
    kama_fiber* f = kama_sched_spawn(entry, arg, stack);
    f->detached = 1;
    f->scope = sc; f->scopeNext = sc->head;
    if (sc->head) sc->head->scopePrev = f;
    sc->head = f;
}
// A `scope`'s closing brace: park until every fiber spawned into it has ended — on a fiber, or on the root, whose park
// runs them. At the isolate's landing it keeps waiting (F2), as a join does, then this fiber ends; the scope's entry in
// the frame (a region reaches it) waits again on the way out, and finds them ended.
static inline void kama_sched_scopeWait(kama_fiber_scope* sc) {
    kama_fiber* me = kama_fiber_current();
    while (sc->head) { sc->waiter = me; kama_sched_park(); }
    sc->waiter = NULL;
    kama__park_leave();
}
#if defined(KAMA_ONPANIC)
// KR-502 step 2 item 3: the isolate's boundary is landing, so every fiber ends where it waits (F1). Each parked one is
// woken, and its wait, seeing the landing, is left and the fiber ends there; one ready or not yet started ends when it
// next runs. Called by kama__recover on the fiber that panicked, before its own drops, so no fiber's own code runs again
// but a destructor's, and what one waiting in a destructor runs to the end of its statement (kama_land_check).
static inline void kama__sched_land(void) {
    kama_fiber_thread* t = &kama__fibers;
    t->landing = 1;
    kama_sched* s = (kama_sched*)t->sched;
    if (!s) return;
    for (kama_fiber* f = s->all; f; f = f->allNext)
        if (f->armed) { f->cancelled = 1; kama_sched_unpark(f); }   // a destructor's own fiber runs on (F3)
    kama_sched_unpark(&t->root);
}
#endif
// Let go of this isolate's scheduler once its fibers are done; it is freed when the last of them is.
static inline void kama_sched_destroy(void) {
    kama_sched* s = (kama_sched*)kama__fibers.sched;
    if (!s) return;
    kama__sched_drainRemote(s);
    kama__sched_drainFreed(s, 1);
#if defined(KAMA__SCHED_URING)
    if (s->sqes) {                                    // registered for this thread, so undone on it; the ring itself
        struct io_uring_rsrc_update up; memset(&up, 0, sizeof up);   // closes with the scheduler's last reference
        up.offset = (unsigned)s->ringIx;
        (void)syscall(__NR_io_uring_register, s->ringFd, IORING_UNREGISTER_RING_FDS, &up, 1);
    }
#endif
    kama__fibers.sched = NULL; kama__fibers.root.sched = NULL; kama__fibers.schedEnd = NULL;
    kama__sched_unref(s);
}

#endif /* !__EMSCRIPTEN__ && !KAMA_FIBER_NONE */

// The scheduler's half of a socket's wait (kama_os.h, KR-3 step 5), in a program that runs fibers. A target with no
// fiber switch has no scheduler, so nothing registers there and every socket keeps the thread's path.
#if defined(KAMA__OS_FIBERS)
#if !defined(KAMA_FIBER_NONE)
static inline int kama__net_here(void) { return kama__fibers.sched != NULL; }
static inline int kama__net_mine(void* io) { return (void*)((kama_sched_io*)io)->s == kama__fibers.sched; }
static inline void* kama__net_open(ptrdiff_t fd) { return kama_sched_io_open(fd); }
static inline int32_t kama__net_park(void* io, int32_t interest, uint64_t by) {
    return kama_sched_io_wait((kama_sched_io*)io, interest, by);
}
static inline int kama__net_ending(void) { return kama__park_ending(); }
static inline void kama__net_leave(void) { kama__park_leave(); }
static inline void kama__net_drop(void* io) { kama_sched_io_release((kama_sched_io*)io); }
static inline void kama__net_short(void* io, int32_t interest) { kama_sched_io_short((kama_sched_io*)io, interest); }
static inline int kama__net_drained(void* io, int32_t interest) { return kama_sched_io_drained((kama_sched_io*)io, interest); }
static inline int kama__net_ring(void* io) { return kama__sched_ring(((kama_sched_io*)io)->s); }
static inline void* kama__net_openPoller(ptrdiff_t fd) { return kama__sched_ioOpen(fd, 1); }
static inline void* kama__net_homeOf(void* io) { return ((kama_sched_io*)io)->s; }
static inline int kama__net_isHere(void* sched) { return sched == kama__fibers.sched; }
// The reader comes off the record as it is readied, so what the queue reports before it runs is kept in `ready`.
static inline int kama__net_unpark(void* io) {
    kama_fiber* f = ((kama_sched_io*)io)->reader;
    if (!f) return 0;
    ((kama_sched_io*)io)->reader = NULL;
    kama_sched_unpark(f);
    return 1;
}
// One wait on a descriptor kama does not own the mode of (KR-7): stdin, an inherited or adopted pipe, an end handed
// out. Its record lives on this stack for the one wait, so a descriptor several values share (fd 0) is never
// registered twice, and a `@noheap` caller stays legal. 0 when the OS will not watch it (/dev/null): the caller's call
// is then a plain blocking one, never an error.
static inline int kama__file_wait(ptrdiff_t fd, int32_t interest) {
    kama_sched_io rec;
    if (kama_sched_io_init(&rec, fd) != 0) return 0;
    (void)kama_sched_io_wait(&rec, interest, 0);
    kama_sched_io_fini(&rec);
    return 1;
}
// Park until the child `pid` may have exited (KR-7): 0 to look with waitpid, -1 when nothing here can watch it (an
// older kernel, a seccomp filter, a target with neither) and the caller pauses instead. Linux: a pidfd (5.3), which
// polls readable once the child exits and is always close-on-exec. kqueue: EVFILT_PROC/NOTE_EXIT on a record of its
// own, never kama_sched_io_init's, whose EVFILT_READ would name the pid as a descriptor.
static inline int kama__proc_park(int pid) {
#if defined(__linux__) && defined(SYS_pidfd_open)
    const int pfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if (pfd < 0) return -1;
    const int watched = kama__file_wait(pfd, 1);
    (void)close(pfd);
    kama__park_leave();                               // the isolate's landing (KR-502): the fiber ends here
    return watched ? 0 : -1;
#elif defined(KAMA__SCHED_KQUEUE)
    kama_sched* s = kama_sched_current();
    kama_sched_io rec; memset(&rec, 0, sizeof rec);
    rec.fd = pid; rec.s = s;
    kama__kev ch; KAMA__KEV_SET(&ch, pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, &rec);
    if (kama__kevent(((kama__poller*)s->poller)->kq, &ch, 1, NULL, 0, NULL) != 0) return errno == ESRCH ? 0 : -1;
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
    s->ios++;
    // An exit before the add may not report: look without reaping, and wait only for one still to come.
    siginfo_t si; memset(&si, 0, sizeof si);
    if (waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) != 0 || si.si_pid == 0) (void)kama_sched_io_wait(&rec, 1, 0);
    kama__sched_purge(s, &rec);
    kama__kev del, res; KAMA__KEV_SET(&del, pid, EVFILT_PROC, EV_DELETE | EV_RECEIPT, 0, 0, NULL);
    (void)kama__kevent(((kama__poller*)s->poller)->kq, &del, 1, &res, 1, NULL);   // ENOENT once it fired: fine
    s->ios--;
    kama__sched_unref(s);
    kama__park_leave();                               // the isolate's landing (KR-502): the fiber ends here
    return 0;
#else
    (void)pid;
    return -1;
#endif
}
// Park until the waitable handle `h` is signaled — a child's process handle, an event (KR-3 step 8, C1): a WAIT RECORD
// on the frame, whose wait packet the scheduler's next wait reports as the record's read, so the fiber wakes as on a
// socket and nothing is allocated. The packet is the fiber's, made at its first such park and kept until the fiber is
// freed (kama__fiber_unmap): a fiber waits on one handle at a time, and a reported packet may be associated again.
// `by` (0: none) ends the wait first: the packet is then cancelled, which also takes it off the port if it was queued;
// a packet std::app's watcher holds (kama_app.h) is posted back, and a cancel this Windows refuses, so either waits for
// the report instead, as the record must not outlive the frame. 0 once it was
// signaled, 1 when `by` came first, -1 when nothing here can watch it (no wait packets on this Windows, or not Windows)
// and the caller waits another way.
static inline int kama__handle_park(void* h, uint64_t by) {
#if defined(_WIN32) && defined(KAMA__SCHED_POLLER)
    static const char msg[] = "fiber scheduler: a handle wait outside a fiber";
    kama_sched* s = kama_sched_current();
    kama_fiber* me = kama__sched_self(msg, sizeof msg - 1);
    kama_sched_io rec; memset(&rec, 0, sizeof rec);
    rec.fd = -1; rec.s = s;                           // never armed: kama__sched_arm leaves a record with no interest alone
    if (kama__poller_waitOn(s->poller, (HANDLE)h, (uint64_t)(uintptr_t)&rec, (HANDLE*)&me->waitPacket) != 0) return -1;
    __atomic_add_fetch(&s->refs, 1, __ATOMIC_RELAXED);
    s->ios++;
    rec.reader = me;
    int late = 0;
    while (rec.reader == me) {                        // only the packet's report clears it, so it is free again
        if (kama_sched_parkUntil(by) || rec.reader != me) continue;
        if (kama__poller_waitCancel(s->poller, (HANDLE)me->waitPacket)) { late = 1; break; }
        by = 0;
    }
    s->ios--;
    kama__sched_unref(s);
    return late;
#else
    (void)h; (void)by;
    return -1;
#endif
}
static inline void* kama_pipe_self(void) { return kama__fibers.sched ? (void*)kama_fiber_current() : NULL; }
static inline void kama_pipe_park(uint64_t by) { (void)kama_sched_parkUntil(by); }
static inline void kama_pipe_wake(void* fiber) { kama_sched_unpark((kama_fiber*)fiber); }
// At the isolate's landing (KR-502) the operation is cancelled and waited out, and the fiber ends here: bytes a read
// completed with as it came are dropped with the buffer its frames own.
static inline ptrdiff_t kama__net_recv(void* io, uint8_t* buf, size_t n, uint64_t by) {
#if defined(KAMA__SCHED_URING)
    const ptrdiff_t got = kama__sched_ringRecv((kama_sched_io*)io, buf, n, by);
    kama__park_leave();
    return got;
#else
    (void)io; (void)buf; (void)n; (void)by; errno = ENOSYS; return -1;   // never called: kama__net_ring said no
#endif
}
static inline ptrdiff_t kama__net_send(void* io, const uint8_t* buf, size_t n, uint64_t by) {
#if defined(KAMA__SCHED_URING)
    const ptrdiff_t put = kama__sched_ringSend((kama_sched_io*)io, buf, n, by);
    kama__park_leave();
    return put;
#else
    (void)io; (void)buf; (void)n; (void)by; errno = ENOSYS; return -1;   // never called: kama__net_ring said no
#endif
}
#else
static inline int kama__net_here(void) { return 0; }
static inline int kama__net_mine(void* io) { (void)io; return 1; }
static inline void* kama__net_open(ptrdiff_t fd) { (void)fd; return NULL; }
static inline int32_t kama__net_park(void* io, int32_t interest, uint64_t by) { (void)io; (void)interest; (void)by; return 0; }
static inline void* kama__net_openPoller(ptrdiff_t fd) { (void)fd; return NULL; }
static inline void* kama__net_homeOf(void* io) { (void)io; return NULL; }
static inline int kama__net_isHere(void* sched) { (void)sched; return 0; }
static inline int kama__net_unpark(void* io) { (void)io; return 0; }
static inline void kama__net_drop(void* io) { (void)io; }
static inline void kama__net_short(void* io, int32_t interest) { (void)io; (void)interest; }
static inline int kama__net_drained(void* io, int32_t interest) { (void)io; (void)interest; return 0; }
static inline int kama__net_ring(void* io) { (void)io; return 0; }
static inline int kama__file_wait(ptrdiff_t fd, int32_t interest) { (void)fd; (void)interest; return 0; }
static inline int kama__proc_park(int pid) { (void)pid; return -1; }
static inline int kama__handle_park(void* h, uint64_t by) { (void)h; (void)by; return -1; }
static inline int kama__net_ending(void) { return 0; }
static inline void kama__net_leave(void) { }
static inline void* kama_pipe_self(void) { return NULL; }
static inline void kama_pipe_park(uint64_t by) { (void)by; }
static inline void kama_pipe_wake(void* fiber) { (void)fiber; }
static inline ptrdiff_t kama__net_recv(void* io, uint8_t* buf, size_t n, uint64_t by) {
    (void)io; (void)buf; (void)n; (void)by; errno = ENOSYS; return -1;
}
static inline ptrdiff_t kama__net_send(void* io, const uint8_t* buf, size_t n, uint64_t by) {
    (void)io; (void)buf; (void)n; (void)by; errno = ENOSYS; return -1;
}
#endif
#elif defined(KAMA_FIBERS) && defined(KAMA_OS_H) && !defined(__EMSCRIPTEN__)
#error "kama_os.h was read before KAMA_FIBERS was defined: its sockets would never park (define it before any kama header)"
#endif
// ...and of a sleep (kama_time.h): on an isolate with a scheduler it parks the running fiber, the root included.
#if defined(KAMA_FIBERS) && !defined(__EMSCRIPTEN__)
#if !defined(KAMA_FIBER_NONE)
static inline int kama__time_park(uint64_t ns) {
    if (!kama__fibers.sched) return 0;
    kama_sched_sleep(ns);
    return 1;
}
#else
static inline int kama__time_park(uint64_t ns) { (void)ns; return 0; }
#endif
#endif
#define KAMA__SCHED_BODY 1   /* the body above is complete: the halves below may use it */
#endif /* KAMA_SCHED_H */

// The scheduler's half of a channel's wait (kama_channel.h, KR-3 step 6) and an `Atomic.wait` (kama_wait.h, KR-3 step 2):
// the park hooks both share. It is outside the include guard because this header includes neither: each includes this
// header at its end, and when this header was read first — a C test, the header-order guard — that second read is the
// one that defines them. It waits for the body above
// to be complete: this header includes kama_os.h, which includes this header again at its end, and that nested read
// comes before the body. Parking allocates nothing here; the waiter is on the parked fiber's stack.
#if defined(KAMA__SCHED_BODY)
#if defined(KAMA__PARK_FIBERS) && !defined(KAMA__SCHED_PARK)
#define KAMA__SCHED_PARK 1
#if !defined(KAMA_FIBER_NONE)
static inline int kama__park_here(void) { return kama__fibers.sched != NULL; }
static inline void* kama__park_self(void) { return kama_fiber_current(); }
static inline uint64_t kama__park_by(int64_t nanos) {
    const uint64_t now = kama_now_mono_ns();
    if (nanos <= 0) return now;
    return (uint64_t)nanos > UINT64_MAX - now ? UINT64_MAX : now + (uint64_t)nanos;
}
static inline int kama__park_switch(uint64_t by) { return kama_sched_parkUntil(by); }
static inline void kama__park_wake(void* fiber) { kama_sched_wake((kama_fiber*)fiber); }
#else
static inline int kama__park_here(void) { return 0; }
static inline void* kama__park_self(void) { return NULL; }
static inline uint64_t kama__park_by(int64_t nanos) { (void)nanos; return 0; }
static inline int kama__park_switch(uint64_t by) { (void)by; return 0; }
static inline void kama__park_wake(void* fiber) { (void)fiber; }
static inline int kama__park_ending(void) { return 0; }
static inline void kama__park_leave(void) { }
#endif
#elif defined(KAMA_FIBERS) && (defined(KAMA_CHANNEL_H) || defined(KAMA_WAIT_H)) && !defined(KAMA__PARK_FIBERS) && !defined(__EMSCRIPTEN__)
#error "kama_channel.h or kama_wait.h was read before KAMA_FIBERS was defined: its waits would never park (define it before any kama header)"
#endif
#endif

// The scheduler's half of an isolate's join (kama_isolate.h, KR-3 step 6), outside the include guard and waiting for the
// body, for the reasons the channel's does. The joiner publishes itself and then looks at `done`; the isolate's thread sets `done` and then takes
// the joiner. All four are sequentially consistent, so at least one side sees the other: the joiner sees the end and
// never parks, or the thread sees the joiner and wakes it. A wake that lands after the joiner saw the end is a stale
// one, which every park tolerates, and the joiner is alive through it because the join's wait on the thread waits for the
// thread to exit.
#if defined(KAMA__SCHED_BODY)
#if defined(KAMA__ISOLATE_FIBERS) && !defined(KAMA__SCHED_ISOLATE)
#define KAMA__SCHED_ISOLATE 1
#if !defined(KAMA_FIBER_NONE)
static inline void kama__isolate_park(kama__isolate* c) {
    if (!kama__fibers.sched) return;
    kama_fiber* me = kama_fiber_current();
    for (;;) {
        __atomic_store_n(&c->joiner, (void*)me, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&c->done, __ATOMIC_SEQ_CST)) break;
        kama_sched_park();
    }
    // At its own isolate's landing the join waits for the child to end (F2), then this fiber ends: the handle's drop
    // joins the thread, which has ended, and raises nothing (a landing keeps its own panic).
    kama__park_leave();
}
static inline void kama__isolate_ended(kama__isolate* c) {
    __atomic_store_n(&c->done, 1, __ATOMIC_SEQ_CST);
    void* j = __atomic_exchange_n(&c->joiner, (void*)NULL, __ATOMIC_SEQ_CST);
    if (j) kama_sched_wake((kama_fiber*)j);
}
#else
static inline void kama__isolate_park(kama__isolate* c) { (void)c; }
static inline void kama__isolate_ended(kama__isolate* c) { (void)c; }
#endif
#elif defined(KAMA_FIBERS) && defined(KAMA_ISOLATE_H) && !defined(KAMA__ISOLATE_FIBERS) && !defined(__EMSCRIPTEN__)
#error "kama_isolate.h was read before KAMA_FIBERS was defined: its joins would never park (define it before any kama header)"
#endif
#endif
