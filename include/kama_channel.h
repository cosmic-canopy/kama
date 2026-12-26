#ifndef KAMA_CHANNEL_H
#define KAMA_CHANNEL_H

// The native channel seam — a typed, blocking pipe between isolates. ONE heap queue is co-owned by
// a Sender and a Receiver living on different threads; it is the first sanctioned cross-isolate
// shared object in the concurrency model (M3). All thread-safety lives HERE, in C: a single
// mutex serializes every state transition (send, recv, endpoint-drop), so no atomics are
// needed — the mutex also serializes liveness + free, so the second endpoint to drop frees the queue
// race-free. The kama side stays a thin `UnsafePtr`-handle library (Channel/Sender/Receiver), exactly like
// the Isolate handle wraps kama_isolate.h.
//
// A pay-for-what-you-use header (like kama_isolate.h) pulled in only by a program that
// `extern "kama_channel.h";`'s (std::concurrent's channel.kama) — NOT folded into kama_runtime.h,
// which must stay usable on the freestanding/MCU path where <pthread.h> does not exist.

#if !defined(_WIN32)
#include <pthread.h>
#include <time.h>     /* clock_gettime, for the timed receive */
#endif
#include <string.h>   /* memcpy */
#include <errno.h>    /* ETIMEDOUT */
#include "kama_runtime.h"   /* kama_panic, kama_string_lit */

// `clock_gettime` and the clock ids are POSIX, and the strict `-std=c11` build may hide them: emscripten's <time.h>
// always does (every channel fixture failed to compile on the wasm leg at 0.9.475). kama_time.h's convention, and its
// id table: declare the one libc symbol, and name the ids (stable kernel ABI constants), which a condvar's clock needs.
// The monotonic id is kama_time.h's: CLOCK_UPTIME_RAW on Apple, the clock that leaves a sleep out as Linux's does.
// Windows has no such id: its monotonic clock is kama_time.h's reader itself (KR-372), and the id only names it.
#if defined(_WIN32)
#  define KAMA__CHANNEL_MONO 1
#elif defined(CLOCK_MONOTONIC)
#  if defined(__APPLE__)
#    define KAMA__CHANNEL_MONO CLOCK_UPTIME_RAW
#  else
#    define KAMA__CHANNEL_MONO CLOCK_MONOTONIC
#  endif
#  define KAMA__CHANNEL_WALL CLOCK_REALTIME
#else
extern int clock_gettime(int clk_id, struct timespec* ts);
#  if defined(__APPLE__)
#    define KAMA__CHANNEL_MONO 8
#  elif defined(__FreeBSD__)
#    define KAMA__CHANNEL_MONO 4
#  else
#    define KAMA__CHANNEL_MONO 1      /* glibc, musl (and so emscripten) */
#  endif
#  define KAMA__CHANNEL_WALL 0
#endif

// ---- the fiber half (KR-3 step 6, fibers.md decision 8) -----------------------------------------------------------
// In a program that runs fibers, a wait on an isolate with a scheduler parks the running fiber — the root included,
// whose park runs the isolate's other fibers — instead of blocking the thread, so two fibers on one isolate can talk
// over a channel. The scheduler's half is defined in kama_sched.h, which this header includes at its end. On an isolate
// with no scheduler every wait is the condvar's, as before, and a program with no fibers compiles none of this.
#if defined(KAMA_FIBERS) && !defined(__EMSCRIPTEN__)
#define KAMA__CHANNEL_FIBERS 1
#define KAMA__PARK_FIBERS 1   /* the scheduler's park hooks, which kama_wait.h shares (kama_sched.h defines them) */
static inline int      kama__park_here(void);             // this isolate runs a scheduler
static inline void*    kama__park_self(void);             // the running fiber, the root included
static inline uint64_t kama__park_by(int64_t nanos);      // the deadline `nanos` from now, on the scheduler's clock
static inline int      kama__park_switch(uint64_t by);    // park until woken (1) or until `by` passes (0); 0 for none
static inline void     kama__park_wake(void* fiber);      // make a parked fiber ready, from any isolate
static inline int      kama__park_ending(void);           // the isolate's landing ends this fiber's waits (KR-502)
static inline void     kama__park_leave(void);            // ...and the fiber ends here, holding no lock
#endif

// Windows' lock, condvars and monotonic clock come from kama_time.h's <windows.h>. Included here, once the fiber half has
// asked for the park hooks, since under KAMA_FIBERS kama_time.h reads kama_sched.h, whose `#error` must find them asked
// for (kama_wait.h orders it the same way). Its <windows.h> may precede kama_os.h's <winsock2.h>: both define
// WIN32_LEAN_AND_MEAN, so <windows.h> pulls no winsock.h (compiled both ways, 0.9.918).
#if defined(_WIN32)
#  include "kama_time.h"
#endif

// The lock and the two condvars: Win32's own on Windows, on both ABIs (KR-462 decision 4: winpthreads is mingw's alone),
// and pthreads elsewhere. Neither Windows primitive holds anything to release.
#if defined(_WIN32)
typedef SRWLOCK            kama__chan_mutex;
typedef CONDITION_VARIABLE kama__chan_cond;
static inline void kama__chan_lock(kama__chan_mutex* m)   { AcquireSRWLockExclusive(m); }
static inline void kama__chan_unlock(kama__chan_mutex* m) { ReleaseSRWLockExclusive(m); }
static inline void kama__chan_cond_wait(kama__chan_cond* c, kama__chan_mutex* m) {
    (void)SleepConditionVariableSRW(c, m, INFINITE, 0);
}
static inline void kama__chan_cond_signal(kama__chan_cond* c)    { WakeConditionVariable(c); }
static inline void kama__chan_cond_broadcast(kama__chan_cond* c) { WakeAllConditionVariable(c); }
#else
typedef pthread_mutex_t kama__chan_mutex;
typedef pthread_cond_t  kama__chan_cond;
static inline void kama__chan_lock(kama__chan_mutex* m)   { pthread_mutex_lock(m); }
static inline void kama__chan_unlock(kama__chan_mutex* m) { pthread_mutex_unlock(m); }
static inline void kama__chan_cond_wait(kama__chan_cond* c, kama__chan_mutex* m) { pthread_cond_wait(c, m); }
static inline void kama__chan_cond_signal(kama__chan_cond* c)    { pthread_cond_signal(c); }
static inline void kama__chan_cond_broadcast(kama__chan_cond* c) { pthread_cond_broadcast(c); }
#endif

// A fiber waiting on a channel (KR-3 step 6, fibers.md decision 8): the record lives on the waiting fiber's own stack,
// so a wait allocates nothing, and is linked into its side's list under `mu`. A wake takes it off under `mu` too, which
// is what keeps the fiber alive while it is woken: it cannot leave its wait without the lock. `linked` still set when
// the fiber wakes means nobody took it off — its deadline passed, or a stale wake from an earlier wait — so it takes
// itself off. A thread waits on the condvar beside it, as it always has.
typedef struct kama__chan_waiter {
    struct kama__chan_waiter* next;
    struct kama__chan_waiter* prev;
    void*                     fiber;
    int                       linked;
} kama__chan_waiter;
typedef struct { kama__chan_waiter* head; kama__chan_waiter* tail; } kama__chan_waitq;

// A bounded (ring-buffer) channel. `cap` is the buffer capacity in elements; `elemSize` the bitwise
// size of the moved value T. `count`/`head`/`tail` drive the ring.
//
// Endpoints are COUNTED, not flagged. They were two booleans, which silently assumed an invariant the
// API never enforced: `Channel.sender()`/`.receiver()` mint endpoints without limit, so a second one on
// either side made the first to drop believe it was last — it drained the ring and freed the struct out
// from under a peer still parked in pthread_cond_wait. A side is closed when its count reaches zero, so
// any number of Senders/Receivers is now correct rather than corrupt; this mirrors how a Shared<T>
// control block already works, with the count moving exactly where ownership does.
//
// ⚠️ A side is also OPEN BEFORE IT IS EVER CLAIMED, which is why `claimed` exists beside each count. A
// channel is born open on both sides (the flags started at 1), and programs depend on it: a worker that
// receives the Channel itself and mints its Sender inside the isolate races main's first recv(), which
// must BLOCK rather than see "zero senders, closed" and return None. The Channel holds no share of a SIDE —
// that would break the opposite case: channel_close leaves `ch` alive in main for the whole run while close
// must come from the producer's Sender drop. It holds a share of the MEMORY (`factoryLive`): an unclaimed side
// is open only while the factory that could claim it exists, and the queue is freed by whichever of the
// senders, the receivers and the factory lets go last (`kama__channel_unheld`).
typedef struct {
    kama__chan_mutex mu;
    kama__chan_cond  notEmpty;  /* a blocked recv waits here; a send / last-sender-drop signals it */
    kama__chan_cond  notFull;   /* a blocked send waits here; a recv / last-receiver-drop signals it */
    unsigned char*  buf;        /* cap * elemSize bytes */
    size_t          elemSize;
    size_t          kama_cap;
    size_t          count;
    size_t          head;       /* next slot to read  */
    size_t          tail;       /* next slot to write */
    int             senders;         /* live Sender endpoints   */
    int             receivers;       /* live Receiver endpoints */
    int             senderClaimed;   /* has sender()   ever been called (see the "born open" note) */
    int             receiverClaimed; /* has receiver() ever been called */
    unsigned long   takenSeq;        /* rendezvous only: bumped each time a receiver takes the slot */
    int             recvWaiting;     /* receivers waiting in recv/recvTimeout: what a rendezvous trySend hands to */
    int             tryPlaced;       /* rendezvous only: the slot's element is a trySend's, which no sender waits on */
    int             monotonic;       /* the condvars' timed waits run on CLOCK_MONOTONIC (see kama__channel_cond_init) */
    int             factoryLive;     /* the `Channel` factory still exists, so an unclaimed side may yet be claimed */
    void*           waker;           /* `Receiver.wakeOnSend`'s waker (a reference held), or NULL (KR-201) */
    kama__chan_waitq recvq;          /* fibers parked where a thread waits on `notEmpty` */
    kama__chan_waitq sendq;          /* fibers parked where a thread waits on `notFull` */
} kama_channel_t;

// "The sender side can still deliver" — a live sender exists, or none has been claimed yet while the factory that
// could still claim one exists ("born open"). Callers hold `mu`. The recv-side twin is what tells a blocked `send`
// whether anyone is left to receive. The factory half used to be missing: an unclaimed side stayed open forever, so a
// receiver waiting on a sender nobody could mint any more blocked forever.
static inline int kama_channel_send_open(kama_channel_t* ch) {
    return ch->senders > 0 || (!ch->senderClaimed && ch->factoryLive);
}
static inline int kama_channel_recv_open(kama_channel_t* ch) {
    return ch->receivers > 0 || (!ch->receiverClaimed && ch->factoryLive);
}

// The queue has three kinds of holder — senders, receivers, and the factory — and whichever lets go LAST frees it.
// Callers hold `mu`. It used to be "both sides closed", which leaked the queue of a channel whose factory was dropped
// with a side never claimed (safe code; LeakSanitizer on tests/net_stream_to_isolate.kama), and would have freed the
// queue under a live factory once the factory gets a destructor.
static inline int kama__channel_unheld(kama_channel_t* ch) {
    return ch->senders == 0 && ch->receivers == 0 && !ch->factoryLive;
}

// The fiber half's waits (its hooks are asked for above).
#if defined(KAMA__CHANNEL_FIBERS)
static inline void kama__channel_link(kama__chan_waitq* q, kama__chan_waiter* w) {
    w->next = NULL; w->prev = q->tail; w->linked = 1;
    if (q->tail) q->tail->next = w; else q->head = w;
    q->tail = w;
}
static inline void kama__channel_unlink(kama__chan_waitq* q, kama__chan_waiter* w) {
    if (w->prev) w->prev->next = w->next; else q->head = w->next;
    if (w->next) w->next->prev = w->prev; else q->tail = w->prev;
    w->next = w->prev = NULL; w->linked = 0;
}
// Take the first fiber off `q` and wake it; `mu` is held. 0 when none waits. The wake is made under the lock, which is
// what holds the fiber alive through it (kama_sched_wake's contract): it cannot leave its wait without `mu`. From
// another isolate that is a coalesced waker system call under the lock, as the waker's own wakes below already are.
static inline int kama__channel_wakeOne(kama__chan_waitq* q) {
    kama__chan_waiter* w = q->head;
    if (!w) return 0;
    kama__channel_unlink(q, w);
    kama__park_wake(w->fiber);
    return 1;
}
// Park the running fiber on `q`, called with `mu` held: `mu` is given up while it is parked and held again on return.
// 1 when it was woken — or the wake was a stale one, and either way the caller looks again — and 0 when `by` passed
// with nobody having taken it off. -1 when the isolate's landing ends the wait (KR-502 step 2 item 3), whether it woke
// the fiber or came before the wait began: the fiber is off `q` and looks at nothing, so a wake a waker handed it (it
// took the fiber off) goes on to the next waiter, a fiber or else a thread on `c`, as kama__channel_signal would have
// chosen; otherwise a waiter on another isolate would wait for an item, or room, this one left behind. The caller
// undoes its own part and ends the fiber (kama__channel_leave).
static inline int kama__channel_park(kama_channel_t* ch, kama__chan_cond* c, kama__chan_waitq* q, uint64_t by) {
    if (kama__park_ending()) return -1;
    kama__chan_waiter w;
    w.fiber = kama__park_self();
    kama__channel_link(q, &w);
    kama__chan_unlock(&ch->mu);
    const int woke = kama__park_switch(by);
    kama__chan_lock(&ch->mu);
    if (kama__park_ending()) {
        if (w.linked) kama__channel_unlink(q, &w);
        else if (!kama__channel_wakeOne(q)) kama__chan_cond_signal(c);
        return -1;
    }
    if (!w.linked) return 1;   // a waker took it off: what it was woken for is this fiber's to look at
    kama__channel_unlink(q, &w);
    return woke;
}
#endif

// A wait, a signal and a broadcast, each on a condvar and the fiber list beside it; callers hold `mu`. A signal wakes
// one waiter, a fiber when one waits, else a thread: whichever it is looks at the channel again when it runs, so one
// signal never needs both. The wait answers 0, and the caller looks again, or -1 when the isolate's landing ends it
// (kama__channel_park).
static inline int kama__channel_wait(kama_channel_t* ch, kama__chan_cond* c, kama__chan_waitq* q) {
#if defined(KAMA__CHANNEL_FIBERS)
    if (kama__park_here()) return kama__channel_park(ch, c, q, 0) < 0 ? -1 : 0;
#else
    (void)q;
#endif
    kama__chan_cond_wait(c, &ch->mu);
    return 0;
}
// The landing ended this fiber's wait (a -1 above): `mu` is given up, and the fiber ends here, its frames dropping what
// they own. Nothing is half-done in the channel by then: each caller has undone its own part first. The -1 is what the
// caller would answer were the fiber to go on, which it never does after a wait that answered -1.
static inline int kama__channel_leave(kama_channel_t* ch) {
    kama__chan_unlock(&ch->mu);
#if defined(KAMA__CHANNEL_FIBERS)
    kama__park_leave();
#endif
    return -1;
}
static inline void kama__channel_signal(kama__chan_cond* c, kama__chan_waitq* q) {
#if defined(KAMA__CHANNEL_FIBERS)
    if (kama__channel_wakeOne(q)) return;
#else
    (void)q;
#endif
    kama__chan_cond_signal(c);
}
static inline void kama__channel_broadcast(kama__chan_cond* c, kama__chan_waitq* q) {
#if defined(KAMA__CHANNEL_FIBERS)
    while (kama__channel_wakeOne(q)) { }
#else
    (void)q;
#endif
    kama__chan_cond_broadcast(c);
}

// A timed receive (`Receiver.recvTimeout`) must not be stretched or cut short by the wall clock moving, so the
// condvar a receiver waits on is put on CLOCK_MONOTONIC where the platform lets a condvar choose its clock. Apple
// does not (no pthread_condattr_setclock); it has a RELATIVE timed wait instead, used below, and so does Windows, whose
// relative timeouts count the time kama_now_mono_ns does. Anywhere else a condvar has no monotonic clock, `monotonic`
// stays 0 and the wait runs in wall-clock slices of at most KAMA__CHANNEL_SLICE_NS, each recomputed from the monotonic
// clock — so a wall-clock jump costs at most one slice, never the deadline.
#if !defined(_WIN32)
static inline int kama__channel_cond_init(pthread_cond_t* c) {
#if defined(__APPLE__)
    pthread_cond_init(c, NULL);
    return 0;
#else
    pthread_condattr_t a;
    int mono = 0;
    if (pthread_condattr_init(&a) == 0) {
        mono = pthread_condattr_setclock(&a, KAMA__CHANNEL_MONO) == 0;
        pthread_cond_init(c, &a);
        pthread_condattr_destroy(&a);
    } else {
        pthread_cond_init(c, NULL);
    }
    return mono;
#endif
}
#endif
static inline int64_t kama__channel_now_ns(int clk) {
#if defined(_WIN32)
    (void)clk;
    return (int64_t)kama_now_mono_ns();
#else
    struct timespec t;
    clock_gettime(clk, &t);
    return (int64_t)t.tv_sec * 1000000000LL + (int64_t)t.tv_nsec;
#endif
}
#define KAMA__CHANNEL_SLICE_NS 50000000LL   /* 50 ms: the most a wall-clock jump can stretch a fallback wait */
// Wait on `c` until `deadline` (monotonic ns). Returns ETIMEDOUT, without waiting, once the deadline has
// passed — the monotonic clock is the only judge of that. Any wait returns 0: a wakeup, a spurious one, or a slice
// ending early are all "look again", and the caller re-checks its predicate and calls back in.
static inline int kama__channel_wait_until(kama_channel_t* ch, kama__chan_cond* c, int64_t deadline) {
    int64_t left = deadline - kama__channel_now_ns(KAMA__CHANNEL_MONO);
    if (left <= 0) return ETIMEDOUT;
#if defined(_WIN32)
    // In whole milliseconds, rounded up so a wait short of one still sleeps rather than spins, and short of INFINITE.
    const int64_t ms = (left + 999999LL) / 1000000LL;
    (void)SleepConditionVariableSRW(c, &ch->mu, ms < 0xFFFFFFFELL ? (DWORD)ms : 0xFFFFFFFEul, 0);
#elif defined(__APPLE__)
    struct timespec ts;
    ts.tv_sec = (time_t)(left / 1000000000LL); ts.tv_nsec = (long)(left % 1000000000LL);
    (void)pthread_cond_timedwait_relative_np(c, &ch->mu, &ts);
#else
    struct timespec ts;
    if (!ch->monotonic && left > KAMA__CHANNEL_SLICE_NS) left = KAMA__CHANNEL_SLICE_NS;
    int64_t at = ch->monotonic ? deadline : kama__channel_now_ns(KAMA__CHANNEL_WALL) + left;
    ts.tv_sec = (time_t)(at / 1000000000LL); ts.tv_nsec = (long)(at % 1000000000LL);
    (void)pthread_cond_timedwait(c, &ch->mu, &ts);
#endif
    return 0;
}

// A timed wait's deadline, taken once before the lock: on the scheduler's clock for a fiber, whose wait is the
// scheduler's timer, and on the monotonic clock for a thread. A zero or negative span is already late: a try.
typedef struct { uint64_t by; int64_t at; int late; } kama__chan_deadline;
static inline kama__chan_deadline kama__channel_deadline(int64_t nanos) {
    kama__chan_deadline d;
    d.by = 0; d.at = 0; d.late = nanos <= 0;
#if defined(KAMA__CHANNEL_FIBERS)
    if (kama__park_here()) { d.by = kama__park_by(nanos); return d; }
#endif
    const int64_t now = kama__channel_now_ns(KAMA__CHANNEL_MONO);
    d.at = nanos > INT64_MAX - now ? INT64_MAX : now + (nanos > 0 ? nanos : 0);
    return d;
}
// One timed wait on a side (a condvar and the fiber list beside it); `mu` is held. 0 once the deadline has passed,
// without waiting, and the caller answers "not yet"; 1 otherwise, and the caller looks again; -1 when the isolate's
// landing ends it (kama__channel_park). The timed receive and the timed send both wait here.
static inline int kama__channel_wait_by(kama_channel_t* ch, kama__chan_cond* c, kama__chan_waitq* q, kama__chan_deadline* d) {
#if defined(KAMA__CHANNEL_FIBERS)
    if (kama__park_here()) {
        if (d->late) return 0;
        const int r = kama__channel_park(ch, c, q, d->by);
        if (r < 0) return -1;
        d->late = !r;
        return 1;
    }
#else
    (void)q;
#endif
    return kama__channel_wait_until(ch, c, d->at) != ETIMEDOUT;
}

// Create a bounded channel over T (elemSize bytes) with `cap` buffered elements (cap >= 1 for M3.1).
// Returns an opaque handle held by kama as an `UnsafePtr`. Panics on allocation failure (spawn-like: not a
// recoverable condition in the M3 surface).
static inline void* kama_channel_new(size_t elemSize, size_t cap) {
    // The element's alignment is not passed across this seam, so the ring takes the fundamental one: enough for
    // every element short of an over-aligned (`@align(32)`+) type — which is also the most a byte ring can use,
    // since elements are memcpy'd in and out rather than read in place. The ring's bytes are checked before they are
    // asked for, against the bound every allocation keeps (PTRDIFF_MAX): unchecked, a capacity of 2^61 `int64`s
    // wrapped to a 0-byte ring and the first sends wrote past it (KR-422). Checked before anything is drawn, and the
    // header handed back if the ring cannot be had, since a panic here may be recovered (KR-502): through 0.9.1145 both
    // left the header to nobody.
    size_t slots = cap ? cap : 1;
    if (elemSize && slots > (size_t)PTRDIFF_MAX / elemSize)
        kama_panic(kama_string_lit("capacity overflow: the channel's ring of capacity elements does not fit an isize", 80));
    kama_channel_t* ch = (kama_channel_t*)kama_alloc(sizeof(kama_channel_t), _Alignof(kama_channel_t));
    if (!ch) kama_panic(kama_string_lit("channel alloc failed", 20));
    ch->buf = (unsigned char*)kama_alloc(slots * elemSize, _Alignof(max_align_t));
    if (!ch->buf) { kama_free(ch, sizeof(kama_channel_t), _Alignof(kama_channel_t)); kama_panic(kama_string_lit("channel alloc failed", 20)); }
#if defined(_WIN32)
    InitializeSRWLock(&ch->mu);
    InitializeConditionVariable(&ch->notEmpty);
    InitializeConditionVariable(&ch->notFull);
    ch->monotonic = 1;   /* its timed wait is relative, on the monotonic clock */
#else
    pthread_mutex_init(&ch->mu, NULL);
    ch->monotonic = kama__channel_cond_init(&ch->notEmpty);
    (void)kama__channel_cond_init(&ch->notFull);   /* the same clock as notEmpty's: a timed send waits on it */
#endif
    ch->elemSize = elemSize;
    ch->kama_cap = cap;
    ch->count = ch->head = ch->tail = 0;
    ch->senders = ch->receivers = 0;
    ch->senderClaimed = ch->receiverClaimed = 0;   /* unclaimed == open; see the struct's note */
    ch->takenSeq = 0;
    ch->recvWaiting = 0;
    ch->tryPlaced = 0;
    ch->factoryLive = 1;
    ch->waker = NULL;
    ch->recvq.head = ch->recvq.tail = NULL;
    ch->sendq.head = ch->sendq.tail = NULL;
    return ch;
}

// Register one more endpoint on a side. Called by `Channel.sender()` / `.receiver()` BEFORE the handle
// is wrapped, so the count is up before the endpoint can be moved to another isolate and dropped there.
static inline void kama_channel_add_sender(void* h) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    ch->senders++;
    ch->senderClaimed = 1;
    kama__chan_unlock(&ch->mu);
}

static inline void kama_channel_add_receiver(void* h) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    ch->receivers++;
    ch->receiverClaimed = 1;
    kama__chan_unlock(&ch->mu);
}

// Free the queue + its buffer + sync primitives. Precondition: called by the queue's LAST holder
// (`kama__channel_unheld`), with the mutex UNLOCKED, so no other thread can reach it. Any items still
// buffered must already have been drained by the caller (kama-side, where element type T is known) —
// this frees the raw buffer without touching element contents.
static inline void kama_channel_free(kama_channel_t* ch) {
    if (ch->waker) kama_waker_call_release(ch->waker);
#if !defined(_WIN32)   /* an SRWLOCK and a CONDITION_VARIABLE hold nothing to release */
    pthread_mutex_destroy(&ch->mu);
    pthread_cond_destroy(&ch->notEmpty);
    pthread_cond_destroy(&ch->notFull);
#endif
    kama_free(ch->buf, (ch->kama_cap ? ch->kama_cap : 1) * ch->elemSize, _Alignof(max_align_t));
    kama_free(ch, sizeof(kama_channel_t), _Alignof(kama_channel_t));
}

// Put one element at the ring's tail, then unlock. Precondition: the mutex is held, a receiver is open, and `count <
// cap`. The one place an element enters a ring — shared by the waiting, the non-blocking and the timed send, as
// kama__channel_take is by the receives.
static inline int kama__channel_put(kama_channel_t* ch, const void* elem) {
    memcpy(ch->buf + ch->tail * ch->elemSize, elem, ch->elemSize);
    ch->tail = (ch->tail + 1) % ch->kama_cap;
    ch->count++;
    kama__channel_signal(&ch->notEmpty, &ch->recvq);
    /* Empty to non-empty wakes a loop waiting on this channel (KR-201); a queue that already held items has woken it.
       The reference is taken under the lock and the wake made after it, so no sender waits behind a system call. */
    void* w = (ch->count == 1 && ch->waker) ? ch->waker : NULL;
    if (w) kama_waker_call_retain(w);
    kama__chan_unlock(&ch->mu);
    if (w) { (void)kama_waker_call_wake(w); kama_waker_call_release(w); }
    return 0;
}

// Move one element (elemSize bytes) INTO the channel. Blocks while the ring is full and the receiver
// is still live. Returns 0 on success, -1 if the receiver has gone (the value is NOT enqueued — the
// caller still owns the bytes at `elem`). The bytes are memcpy-relocated: the receiver's recv produces
// the sole owning copy.
//
// Rendezvous (cap == 0): the single `buf[0]` slot is a synchronous hand-off. `send` places the value and
// then BLOCKS until a receiver takes it (`count` returns to 0) — so `send` completing means the value was
// actually received, not merely buffered. `count` doubles as the slot-full flag (0/1); head/tail unused.
static inline int kama_channel_send(void* h, const void* elem) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    if (ch->kama_cap == 0) {                                       /* rendezvous */
        while (ch->count != 0 && kama_channel_recv_open(ch)) /* wait for a free slot (prior hand-off done) */
            if (kama__channel_wait(ch, &ch->notFull, &ch->sendq) < 0) return kama__channel_leave(ch);
        if (!kama_channel_recv_open(ch)) { kama__chan_unlock(&ch->mu); return -1; }
        memcpy(ch->buf, elem, ch->elemSize);
        ch->count = 1;
        /* The sender blocks below until the item is taken, so the loop must hear of it NOW, under the lock. */
        if (ch->waker) (void)kama_waker_call_wake(ch->waker);
        /* ⚠️ Wait for MY item to be taken, not merely for the slot to be free again. `count == 0` was the
           test, and with a second sender it is ambiguous: the receiver takes my item and signals, a peer
           wins the lock and places ITS item, and I wake to `count == 1` and conclude mine was NOT taken —
           disowning a value the receiver already owns, which is a double free. The sequence is
           unambiguous because only a take bumps it. */
        unsigned long mySeq = ch->takenSeq;
        kama__channel_signal(&ch->notEmpty, &ch->recvq);     /* offer it to a receiver */
        while (ch->takenSeq == mySeq && kama_channel_recv_open(ch))
            if (kama__channel_wait(ch, &ch->notFull, &ch->sendq) < 0) {
                /* The landing. Taken: the send has delivered, the receiver owns the value, and the caller forgets its
                   copy, then ends at the end of its statement (F5). Not taken: disowned, as on the timed send's
                   deadline, and the caller's frames drop the value as the fiber ends here. */
                if (ch->takenSeq != mySeq) break;
                ch->count = 0;
                kama__channel_broadcast(&ch->notFull, &ch->sendq);
                return kama__channel_leave(ch);
            }
        int taken = (ch->takenSeq != mySeq);
        if (!taken) ch->count = 0;                           /* receiver died: DISOWN the stale copy in buf[0] —
                                                                the caller keeps ownership (SendResult::Undelivered),
                                                                so teardown-drain must not drop it too (double-free) */
        kama__chan_unlock(&ch->mu);
        return taken ? 0 : -1;                               /* receiver died before taking → not delivered */
    }
    while (ch->count == ch->kama_cap && kama_channel_recv_open(ch))
        if (kama__channel_wait(ch, &ch->notFull, &ch->sendq) < 0) return kama__channel_leave(ch);
    if (!kama_channel_recv_open(ch)) { kama__chan_unlock(&ch->mu); return -1; }
    return kama__channel_put(ch, elem);
}

// The send that never waits (`Sender.trySend`, KR-298): 0 = the element was moved in, 1 = no room (Full), -1 = every
// receiver is gone (Closed), which wins over Full since the element could never be delivered. On a failure nothing was
// copied and the caller still owns the bytes at `elem`. A rendezvous channel has room only for a receive already
// waiting (Rust std's, crossbeam's and Go's rule): the element is placed in the slot for it, and since a waiting receiver
// leaves its wait only through the lock and with the slot looked at, one of them takes it — one the isolate's landing
// ends included (kama__channel_strands). Two cannot both be handed to one receiver, because a placed element fills the
// slot until it is taken.
static inline int kama_channel_try_send(void* h, const void* elem) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    if (!kama_channel_recv_open(ch)) { kama__chan_unlock(&ch->mu); return -1; }
    if (ch->kama_cap == 0) {
        if (ch->count != 0 || ch->recvWaiting == 0) { kama__chan_unlock(&ch->mu); return 1; }
        memcpy(ch->buf, elem, ch->elemSize);
        ch->count = 1;
        ch->tryPlaced = 1;
        if (ch->waker) (void)kama_waker_call_wake(ch->waker);
        kama__channel_signal(&ch->notEmpty, &ch->recvq);
        kama__chan_unlock(&ch->mu);
        return 0;
    }
    if (ch->count == ch->kama_cap) { kama__chan_unlock(&ch->mu); return 1; }
    return kama__channel_put(ch, elem);
}

// The send that waits at most `nanos` (`Sender.sendTimeout`), with kama_channel_try_send's three answers: 1 when the
// deadline passes with no room. A zero or negative span is a try at the room, though a rendezvous still offers its
// element to a receiver for that instant. A rendezvous waits for its slot, places the element and waits for THIS element
// to be taken (send's sequence rule, below); not taken by the deadline, the copy in the slot is disowned and the caller
// keeps the element, exactly as when the last receiver goes.
static inline int kama_channel_send_timeout(void* h, const void* elem, int64_t nanos) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_deadline d = kama__channel_deadline(nanos);
    const size_t room = ch->kama_cap ? ch->kama_cap : 1;
    kama__chan_lock(&ch->mu);
    while (ch->count == room && kama_channel_recv_open(ch)) {
        const int w = kama__channel_wait_by(ch, &ch->notFull, &ch->sendq, &d);
        if (w < 0) return kama__channel_leave(ch);
        if (!w) { kama__chan_unlock(&ch->mu); return 1; }
    }
    if (!kama_channel_recv_open(ch)) { kama__chan_unlock(&ch->mu); return -1; }
    if (ch->kama_cap != 0) return kama__channel_put(ch, elem);
    memcpy(ch->buf, elem, ch->elemSize);
    ch->count = 1;
    if (ch->waker) (void)kama_waker_call_wake(ch->waker);
    unsigned long mySeq = ch->takenSeq;
    kama__channel_signal(&ch->notEmpty, &ch->recvq);
    int left = 0;                                         /* the landing ended the wait: as send's, above */
    while (ch->takenSeq == mySeq && kama_channel_recv_open(ch)) {
        const int w = kama__channel_wait_by(ch, &ch->notFull, &ch->sendq, &d);
        if (w <= 0) { left = w < 0; break; }
    }
    if (ch->takenSeq != mySeq) { kama__chan_unlock(&ch->mu); return 0; }
    ch->count = 0;                                        /* not taken: the slot is free again, for a sender waiting */
    kama__channel_broadcast(&ch->notFull, &ch->sendq);    /* on it (broadcast: see kama__channel_take) */
    if (left) return kama__channel_leave(ch);
    const int open = kama_channel_recv_open(ch);
    kama__chan_unlock(&ch->mu);
    return open ? 1 : -1;
}

// A receive that answers with no element still writes `out`, every byte of it, with zero, as Go's chanrecv clears its
// destination on a closed channel. Its kama caller hands `out` over as an `out` parameter, which every path must fill,
// and forgets it on these answers: through 0.9.1344 nothing wrote it, so each one passed whatever the caller's stack
// held by value, and the MSan leg reported it. Called before the answer, since a receive the landing ends never returns.
static inline void kama__channel_noItem(kama_channel_t* ch, void* out) { memset(out, 0, ch->elemSize); }

// Take the element at the head into `out`, then unlock. Precondition: the mutex is held and `count > 0`. The one
// place an element leaves the ring for a receiver — shared by the blocking, the non-blocking and the timed receive.
static inline int kama__channel_take(kama_channel_t* ch, void* out) {
    if (ch->kama_cap == 0) {                                       /* rendezvous: take from the single slot */
        memcpy(out, ch->buf, ch->elemSize);
        ch->count = 0;
        ch->tryPlaced = 0;
        ch->takenSeq++;                                      /* THIS is what tells the sender its item landed */
        /* broadcast, not signal: senders park on `notFull` under two different predicates here — "a slot
           is free" (before placing) and "my sequence moved" (after) — and a signal may wake the wrong
           one, which then re-waits while the sender that could proceed never runs. */
        kama__channel_broadcast(&ch->notFull, &ch->sendq);
        kama__chan_unlock(&ch->mu);
        return 0;
    }
    memcpy(out, ch->buf + ch->head * ch->elemSize, ch->elemSize);
    ch->head = (ch->head + 1) % ch->kama_cap;
    ch->count--;
    kama__channel_signal(&ch->notFull, &ch->sendq);
    kama__chan_unlock(&ch->mu);
    return 0;
}

// A receive the isolate's landing ends (a -1 from its wait), on a rendezvous channel whose slot holds what a `trySend`
// placed for a receive already waiting, while no other receive waits: `trySend` has answered that a receive took it,
// and no sender waits to learn otherwise (a blocking send's element stays: its sender waits on for another receive, or
// for the last one to go). So this receive takes it, delivered: it answers as a receive does, and its fiber ends at the
// end of the statement (F5's check), its frames dropping the element, as a rendezvous send taken at the landing does.
// Left in the slot, it was a later receive's, or dropped unreceived with the channel, behind every later send.
static inline int kama__channel_strands(kama_channel_t* ch) {
    return ch->kama_cap == 0 && ch->count != 0 && ch->tryPlaced && ch->recvWaiting == 0;
}

// Move one element OUT of the channel into `out` (elemSize bytes). Blocks while the ring is empty and
// the sender is still live. Returns 0 on success, -1 when the channel is closed AND drained (all
// senders dropped and no buffered elements remain) — the receiver's None.
static inline int kama_channel_recv(void* h, void* out) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    ch->recvWaiting++;
    while (ch->count == 0 && kama_channel_send_open(ch))
        if (kama__channel_wait(ch, &ch->notEmpty, &ch->recvq) < 0) {
            ch->recvWaiting--;
            if (kama__channel_strands(ch)) return kama__channel_take(ch, out);
            kama__channel_noItem(ch, out);
            return kama__channel_leave(ch);
        }
    ch->recvWaiting--;
    if (ch->count == 0) { kama__channel_noItem(ch, out); kama__chan_unlock(&ch->mu); return -1; }   /* drained + senders gone */
    return kama__channel_take(ch, out);
}

// The receive that does not wait (`Receiver.tryRecv`): 0 = an element was written to `out`, 1 = none is
// buffered but a sender is live (Empty), -1 = drained and every sender gone (Closed).
static inline int kama_channel_try_recv(void* h, void* out) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    if (ch->count == 0) {
        int open = kama_channel_send_open(ch);
        kama__channel_noItem(ch, out);
        kama__chan_unlock(&ch->mu);
        return open ? 1 : -1;
    }
    return kama__channel_take(ch, out);
}

// The receive that waits at most `nanos` (`Receiver.recvTimeout`), with the same three answers as
// kama_channel_try_recv. A zero or negative span is a try. The deadline is monotonic; see kama__channel_cond_init.
static inline int kama_channel_recv_timeout(void* h, void* out, int64_t nanos) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_deadline d = kama__channel_deadline(nanos);
    kama__chan_lock(&ch->mu);
    ch->recvWaiting++;
    while (ch->count == 0 && kama_channel_send_open(ch)) {
        const int w = kama__channel_wait_by(ch, &ch->notEmpty, &ch->recvq, &d);
        if (w <= 0) {                                                    /* still empty, still open: not yet */
            ch->recvWaiting--;
            if (w < 0 && kama__channel_strands(ch)) return kama__channel_take(ch, out);
            kama__channel_noItem(ch, out);
            if (w < 0) return kama__channel_leave(ch);
            kama__chan_unlock(&ch->mu);
            return 1;
        }
    }
    ch->recvWaiting--;
    if (ch->count == 0) { kama__channel_noItem(ch, out); kama__chan_unlock(&ch->mu); return -1; }
    return kama__channel_take(ch, out);
}

// Non-blocking pop of one buffered element into `out` (elemSize bytes). Returns 1 if an element was
// written, 0 if the ring is empty. Used ONLY by the last holder's teardown drain (below): at that point
// every holder is gone and the queue is quiescent, so the lock is a formality. The element is
// relocated out (memcpy) exactly like recv — the caller (kama, which knows T) then drops it.
static inline int kama_channel_try_pop(void* h, void* out) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    if (ch->count == 0) { kama__channel_noItem(ch, out); kama__chan_unlock(&ch->mu); return 0; }
    memcpy(out, ch->buf + ch->head * ch->elemSize, ch->elemSize);
    if (ch->kama_cap != 0) ch->head = (ch->head + 1) % ch->kama_cap;
    ch->count--;
    kama__chan_unlock(&ch->mu);
    return 1;
}

// Drop one sender endpoint. The sender SIDE closes only when the last one goes, and that is when any
// receiver parked in recv is woken (to re-check and return None once drained). Returns 1 if this was the
// last holder of the queue (`kama__channel_unheld`) — the caller must then drain any buffered items (kama-side,
// running each element's ~dtor) and call kama_channel_free. Returns 0 otherwise (someone else frees later).
//
// The decrement and the other holders' state are read under one lock hold, so no two holders can both
// observe "last": whichever lets go last sees the others already gone → exactly one frees.
static inline int kama_channel_close_sender(void* h) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    ch->senders--;
    /* Broadcast — not signal: EVERY blocked receiver must observe the closure, or the ones not woken
       park forever on a channel that will never deliver again. That is the whole point of a worker pool. */
    if (ch->senders == 0) kama__channel_broadcast(&ch->notEmpty, &ch->recvq);
    /* The last sender's close is news to a waiting loop too: its next tryRecv answers Closed. */
    if (ch->senders == 0 && ch->waker) (void)kama_waker_call_wake(ch->waker);
    int last = kama__channel_unheld(ch);
    kama__chan_unlock(&ch->mu);
    return last;
}

// Drop the `Channel` factory. No side can be claimed after this, so an unclaimed side closes now: wake everyone
// parked on it. Returns 1 when no endpoint is left either — the factory was the last holder, and the caller drains
// any buffered items and frees the queue, exactly as a last endpoint does.
static inline int kama_channel_close_factory(void* h) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    ch->factoryLive = 0;
    kama__channel_broadcast(&ch->notEmpty, &ch->recvq);
    kama__channel_broadcast(&ch->notFull, &ch->sendq);
    int last = kama__channel_unheld(ch);
    kama__chan_unlock(&ch->mu);
    return last;
}

// Drop one receiver endpoint. Symmetric: the receiver SIDE closes when the last one goes, waking any
// sender parked in send (so it re-checks and returns -1). Same drain+free contract.
// Hand the channel a waker (`Receiver.wakeOnSend`, KR-201): it takes a reference, gives up any earlier one, and
// wakes at once when items are already queued, so a loop that registers late still hears of them.
static inline void kama_channel_set_waker(void* h, void* w) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama_waker_call_retain(w);
    kama__chan_lock(&ch->mu);
    void* old = ch->waker;
    ch->waker = w;
    int queued = ch->count > 0;
    kama__chan_unlock(&ch->mu);
    if (old) kama_waker_call_release(old);
    if (queued) (void)kama_waker_call_wake(w);
}

static inline int kama_channel_close_receiver(void* h) {
    kama_channel_t* ch = (kama_channel_t*)h;
    kama__chan_lock(&ch->mu);
    ch->receivers--;
    if (ch->receivers == 0) kama__channel_broadcast(&ch->notFull, &ch->sendq);
    int last = kama__channel_unheld(ch);
    kama__chan_unlock(&ch->mu);
    return last;
}

#if defined(KAMA__CHANNEL_FIBERS)
#include "kama_sched.h"
#endif
#endif
