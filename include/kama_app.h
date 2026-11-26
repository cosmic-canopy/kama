#ifndef KAMA_APP_H
#define KAMA_APP_H

// The application run-loop shim for `std::app` — the ONE place the loop's per-host split lives: a plain loop
// natively, emscripten's main loop on the web, the NDK glue's looper in an Android app (KR-283), and UIKit's run loop
// with a display link in an iOS app (KR-281; its UIKit half is std's Swift glue, kama_app_ios.swift).
// A synchronous busy-loop on the web never sees async events (sockets/timers), because the JS event loop
// only runs when the wasm program yields to it; emscripten's main loop is that yield. Pulled in only by a
// program that imports std::app (its module says `extern "kama_app.h";`), so non-loop programs pay nothing.
//
// `tick(state)` returns 1 to keep running, 0 to stop. `lifecycle(state, event)` is called on the loop's thread
// the moment the host reports a change, between ticks, never queued for a later tick: Android's UI thread waits
// until a destroyed window's handler has RETURNED (the glue clears `window` after it), and a hidden browser tab
// runs no next tick. Every host says RESUMED and then SURFACE_READY before the first tick. On the web and in an iOS
// app `run` does NOT return (the host drives the loop); the tick ends the program itself (`quit`) when its work is done.
//
// THE PACE (KR-281 decision 4g, ruled 2026-11-13). `run` states one: every refresh (a game: no wait at all), at most a
// rate (a wait to the next deadline after each tick), or on demand (a wait until something wakes the loop). An app
// on demand ticks once per wake, and four things wake it: a lifecycle event that resumes it, `requestTick(at:)`, the
// app's `Waker` (std::concurrent's, so a channel's `wakeOnSend` reaches it from any isolate), and input. The first
// tick after `run`, and after `setPace(OnDemand)`, runs at once, so an app draws its first frame unasked.
//
// THE WAKE. One process-wide `kama__app`, defined once by the emitter (emitRuntimeSlotDefinitions), begins with a
// waker's operations, so it IS the state of the program's one app `Waker`, and retain/release do nothing. A wake adds
// one to `generation` and wakes whatever the host's idle wait is: `Atomic.wait`'s table natively (which parks the root
// fiber of an isolate that runs fibers, so its scheduler keeps running), `ALooper_wake` in an Android app, the main
// loop resumed on the web (posted to the loop's thread from any other). The loop reads `generation` BEFORE each tick
// and waits only while it is unchanged, so a wake that lands during a tick is a tick after it: none is lost.
//
// THE FIBERS (KR-281 decision 5). An isolate that runs fibers runs them on the loop's thread too, between its ticks:
// natively a pass of the scheduler before every tick, so a game at every refresh starves none of them (KR-409), and
// the idle wait parks the root, so the scheduler runs them while the app idles. A fiber's `requestTick` there ends
// that wait: the native idle wait is on `epoch`, which a wake and a request on the loop's thread both move, while only
// a wake moves `generation`, so a request for later is a later tick and not one at once. Under a window package's
// wait, which the scheduler cannot see, the fibers bound its deadline, a watcher thread ends it when their I/O comes,
// and a pass follows every return; a return is a tick only when something asked for one (a wake, the package's input
// included, or a request that is due).

#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include "kama_runtime.h"   /* kama_alloc, kama_panic, kama_waker_ops */
#include "kama_time.h"      /* kama_now_mono_ns: the clock an `Instant` holds */
#if !defined(__EMSCRIPTEN__)
#include "kama_wait.h"      /* kama_atomic_wait_until / kama_atomic_notify: the native idle wait; the fibers' pass */
#endif
#if defined(__EMSCRIPTEN_PTHREADS__)
#include <pthread.h>
#endif

// std::app's `Lifecycle` discriminants (lib/std/app/app.kama).
enum {
    KAMA_APP_RESUMED = 0, KAMA_APP_SUSPENDED = 1, KAMA_APP_SURFACE_READY = 2, KAMA_APP_SURFACE_LOST = 3,
    KAMA_APP_FOCUS_GAINED = 4, KAMA_APP_FOCUS_LOST = 5, KAMA_APP_LOW_MEMORY = 6
};
// std::app's `Pace`, as `run` and `setPace` hand it over.
enum { KAMA_APP_EVERY_REFRESH = 0, KAMA_APP_AT_MOST = 1, KAMA_APP_ON_DEMAND = 2 };
#define KAMA__APP_NEVER UINT64_MAX   /* no tick requested */

typedef struct kama__app_shared {
    const kama_waker_ops* ops;   // first: a std::concurrent::Waker's state begins with its operations (kama_runtime.h)
    uint32_t generation;         // a wake adds one; the loop ticks once it has moved
    uint32_t epoch;              // the native idle wait's word: a wake and a request on the loop's thread add one
    int32_t pending;             // a window package's wake, coalesced as a Poller's is
    void (*eventWake)(void);     // the window package's wake (setEventWait), callable from any thread; set once
    const char* owner;           // ...and the package that installed it, for a second install's panic
    // The loop's own, read and written on its thread only:
    int32_t running;             // a loop runs (on the thread whose kama__app_here is set)
    int32_t pace;                // KAMA_APP_*
    float hz;                    // AtMost's rate
    uint64_t request;            // the earliest requested tick, or KAMA__APP_NEVER
    int32_t now;                 // tick at once: the first tick, and the first after setPace(OnDemand)
    uint32_t seen;               // `generation` as the last tick began
    uint32_t epochSeen;          // `epoch` as the loop last looked at what it owes, before it waits
    // The web loop's, on the loop's thread (one per process, so a wake reaching it from any unit finds the same):
    // whether emscripten's main loop is paused (an app on demand with nothing due), the timer a later request armed
    // and its instant, AtMost's next deadline in performance.now() milliseconds, and the loop's thread.
    void* loop;
    int32_t paused;
    int32_t timer;
    uint64_t timerAt;
    double next;
#if defined(__EMSCRIPTEN_PTHREADS__)
    pthread_t thread;
#endif
    // An iOS app's (and the loop above's `loop` and `pending`): the layer between SurfaceReady and SurfaceLost, what the
    // display link was last told (-1 nothing yet), and AtMost's next deadline in kama_now_mono_ns nanoseconds.
    void* layer;
    int32_t link;
    float linkHz;
    uint64_t nextNs;
} kama__app_shared;
extern kama__app_shared kama__app;          // defined in the entry unit (emitRuntimeSlotDefinitions)
extern KAMA_ISOLATE_LOCAL int kama__app_here;        // this thread runs the loop
extern KAMA_ISOLATE_LOCAL int kama__app_installer;   // this thread installed the window package's wait

static inline void kama__app_panic(const char* msg, size_t n) { kama_panic(kama_string_lit(msg, n)); }
#define KAMA__APP_PANIC(lit) kama__app_panic(lit, sizeof lit - 1)

static void kama__app_host_wake(void);   // each host's own, below

static int32_t kama__app_wake(void* w) {
    kama__app_shared* a = (kama__app_shared*)w;
    __atomic_add_fetch(&a->generation, 1u, __ATOMIC_SEQ_CST);
    kama__app_host_wake();
    return 0;
}
static void kama__app_retain(void* w) { (void)w; }    // the state lives as long as the program
static void kama__app_release(void* w) { (void)w; }
static inline const kama_waker_ops* kama__app_ops(void) {
    static const kama_waker_ops ops = { kama__app_wake, kama__app_retain, kama__app_release };
    return &ops;
}
// std::app::waker(): the state a `Waker` adopts. Retained by nothing, since it is never freed.
static inline void* kama_app_waker(void) {
    if (!__atomic_load_n(&kama__app.ops, __ATOMIC_ACQUIRE))
        __atomic_store_n(&kama__app.ops, kama__app_ops(), __ATOMIC_RELEASE);   // every caller stores the same table
    return &kama__app;
}

// A `Pace` checked where it is stated: a rate is above zero and finite.
static inline void kama__app_check_pace(int32_t pace, float hz) {
    if (pace == KAMA_APP_AT_MOST && !(hz > 0.0f && !__builtin_isinf(hz)))
        KAMA__APP_PANIC("Pace::AtMost(hz:) takes a rate above zero and finite");
}
static inline void kama__app_begin(int32_t pace, float hz) {
    kama__app_check_pace(pace, hz);
    if (!__atomic_load_n(&kama__app.ops, __ATOMIC_ACQUIRE)) (void)kama_app_waker();
    kama__app.running = 1; kama__app.pace = pace; kama__app.hz = hz;
    kama__app.request = KAMA__APP_NEVER; kama__app.now = 1;
    kama__app_here = 1;
}
static inline void kama__app_end(void) { kama__app.running = 0; kama__app_here = 0; }
static inline void kama__app_on_loop(const char* what, size_t n) {
    if (!kama__app_here || !kama__app.running) kama__app_panic(what, n);
}
static void kama__app_paced(void);       // each host's reaction to a new pace, below
static void kama__app_requested(void);   // ...and to a request on the loop's thread, which may be a fiber's

// std::app::setPace and std::app::requestTick: on the loop's thread, while it runs.
static inline void kama_app_set_pace(int32_t pace, float hz) {
    static const char msg[] = "std::app::setPace is called on the thread that runs the app's loop, while `run` runs";
    kama__app_on_loop(msg, sizeof msg - 1);
    kama__app_check_pace(pace, hz);
    const int32_t was = kama__app.pace;
    kama__app.pace = pace; kama__app.hz = hz;
    if (pace == KAMA_APP_ON_DEMAND && was != KAMA_APP_ON_DEMAND) kama__app.now = 1;
    kama__app_paced();
}
static inline void kama_app_request_tick(uint64_t at) {
    static const char msg[] = "std::app::requestTick is called on the thread that runs the app's loop, while `run` runs";
    kama__app_on_loop(msg, sizeof msg - 1);
    if (at < kama__app.request) { kama__app.request = at; kama__app_requested(); }
}
// The next tick an app on demand owes: at once (0), at the earliest request, or never.
static inline uint64_t kama__app_due(void) {
    if (kama__app.now || __atomic_load_n(&kama__app.generation, __ATOMIC_SEQ_CST) != kama__app.seen) return 0;
    return kama__app.request;
}
// Before a tick: what woke it is seen, and every request whose instant has passed is answered by it.
static inline void kama__app_ticking(void) {
    kama__app.seen = __atomic_load_n(&kama__app.generation, __ATOMIC_SEQ_CST);
    kama__app.now = 0;
    if (kama__app.request != KAMA__APP_NEVER && kama__app.request <= kama_now_mono_ns()) kama__app.request = KAMA__APP_NEVER;
}
// The interval AtMost(hz) keeps between ticks, in nanoseconds.
static inline uint64_t kama__app_period_ns(void) { return (uint64_t)(1e9 / (double)kama__app.hz); }

// The isolate's fibers, between ticks (decision 5): kama_sched.h's half, in a program that runs them, natively and on
// Android (the web has no fibers yet).
#if defined(KAMA__PARK_FIBERS) && !defined(KAMA_FIBER_NONE) && !defined(__EMSCRIPTEN__)
#define KAMA__APP_FIBERS 1
// Only a program that runs fibers has a scheduler; the host loops that watch its queue ask through this.
static inline int kama__app_fibersFd(void) { int drains; return kama_sched_watchFd(&drains); }
static inline void kama__app_pass(void) { kama_sched_pass(); }
static inline uint64_t kama__app_fibersBy(void) { return kama_sched_hostWait(); }
#else
static inline void kama__app_pass(void) { }
static inline uint64_t kama__app_fibersBy(void) { return KAMA__APP_NEVER; }
static inline int kama__app_fibersFd(void) { return -1; }
#endif

typedef struct kama__loop {
    int32_t (*tick)(void*);
    void (*lifecycle)(void*, int32_t);
    void (*idle)(uint64_t);
    void* state;
    int suspended;
    int surfaced;   // Android: the activity's window has existed, so `SurfaceReady` came and the ticks may start
} kama__loop;

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/eventloop.h>
#if defined(__EMSCRIPTEN_PTHREADS__)
#include <emscripten/proxying.h>
#include <pthread.h>
#endif

// Paused, the main loop holds nothing that keeps the runtime alive: in a threaded build `main`'s worker would end and
// the process with it, before a wake from another thread could arrive (measured: the app exited 0 after its first
// tick). So a pause holds a keepalive, and a resume lets it go. Under node with no threads, a paused app whose every
// wake source is gone (no timer, no socket) still ends as node does when its event loop is empty.
static inline void kama__web_pause(void) {
    if (!kama__app.paused) { kama__app.paused = 1; emscripten_pause_main_loop(); emscripten_runtime_keepalive_push(); }
}
static inline void kama__web_resume(void) {
    if (kama__app.paused) { kama__app.paused = 0; emscripten_runtime_keepalive_pop(); emscripten_resume_main_loop(); }
}
// What a page's script calls when it delivers an event (std::net::web's transports, a window package's DOM input):
// `Module._kama_app_wake()`. Defined once, exported, beside `kama__app` (emitRuntimeSlotDefinitions); named here so
// the pass that drops what nothing reaches keeps it, as it keeps every name a runtime header mentions.
void kama_app_wake(void);
static void kama__web_timer_fired(void* arg) { (void)arg; kama__app.timer = 0; kama__app.timerAt = KAMA__APP_NEVER; kama__web_resume(); }
static void kama__web_wake_here(void* arg) { (void)arg; if (kama__app.loop) kama__web_resume(); }
// A wake on the loop's thread resumes the loop; from any other it is posted there first.
static void kama__app_host_wake(void) {
#if defined(__EMSCRIPTEN_PTHREADS__)
    if (!kama__app.running || pthread_equal(pthread_self(), kama__app.thread)) { kama__web_wake_here(NULL); return; }
    (void)emscripten_proxy_async(emscripten_proxy_get_system_queue(), kama__app.thread, kama__web_wake_here, NULL);
#else
    kama__web_wake_here(NULL);
#endif
}
static void kama__app_requested(void) { }   // the tick that asked settles the loop after it (kama__web_settle)
static void kama__app_paced(void) {
    if (kama__app.pace == KAMA_APP_AT_MOST) kama__app.next = emscripten_get_now();
    kama__web_resume();
}
// The request's timer, cleared when the loop ends or the program quits: a timer left armed fires after the runtime
// has ended, and its own keepalive count, which `emscripten_force_exit` zeroed, aborts (measured, a debug build).
static inline void kama__web_disarm(void) {
    if (kama__app.timer) { emscripten_clear_timeout(kama__app.timer); kama__app.timer = 0; kama__app.timerAt = KAMA__APP_NEVER; }
}
// After a tick on demand: run on if something is due now, else pause until a wake or the request's timer.
static void kama__web_settle(void) {
    if (kama__app.pace != KAMA_APP_ON_DEMAND) return;
    const uint64_t due = kama__app_due();
    const uint64_t now = kama_now_mono_ns();
    if (due != KAMA__APP_NEVER && due <= now) return;   // the next frame
    kama__web_pause();
    if (due != KAMA__APP_NEVER && due < kama__app.timerAt) {
        if (kama__app.timer) emscripten_clear_timeout(kama__app.timer);
        kama__app.timerAt = due;
        kama__app.timer = (int)emscripten_set_timeout(kama__web_timer_fired, (double)(due - now) / 1e6, NULL);
    }
}

// emscripten's callback is void(void*); the loop is one heap arg (leaked — the program exits when the loop ends).
// fps 0 = requestAnimationFrame in a browser, which stops while the tab is hidden; an event-loop tick under Node.
static void kama__loop_step(void* arg) {
    kama__loop* l = (kama__loop*)arg;
    if (l->suspended) return;   // a browser keeps no rAF for a hidden tab; a timer-driven host still might call
    if (kama__app.pace == KAMA_APP_AT_MOST) {
        const double now = emscripten_get_now(), period = 1000.0 / (double)kama__app.hz;
        if (now + 1.0 < kama__app.next) return;   // a frame early by under a millisecond of jitter still ticks
        kama__app.next = (kama__app.next + period > now) ? kama__app.next + period : now + period;
    } else if (kama__app.pace == KAMA_APP_ON_DEMAND && kama__app_due() > kama_now_mono_ns()) {
        kama__web_settle();   // woken by nothing that is due (a timer for a request since moved later)
        return;
    }
    kama__app_ticking();
    if (!l->tick(l->state)) { kama__web_disarm(); kama__app_end(); emscripten_cancel_main_loop(); return; }
    kama__web_settle();
}
// The DOM's visibilitychange: hidden is SUSPENDED and shown is RESUMED. A page that starts hidden hears RESUMED,
// and SURFACE_READY, when it is first shown. Node has no document, so the registration fails there and the
// program stays resumed. A resume is a wake, so an app on demand ticks when it is shown again.
static EM_BOOL kama__loop_visibility(int type, const EmscriptenVisibilityChangeEvent* e, void* arg) {
    (void)type;
    kama__loop* l = (kama__loop*)arg;
    if (e->hidden && !l->suspended) {
        l->suspended = 1;
        l->lifecycle(l->state, KAMA_APP_SUSPENDED);
    } else if (!e->hidden && l->suspended) {
        const int first = l->suspended == 2;
        l->suspended = 0;
        l->lifecycle(l->state, KAMA_APP_RESUMED);
        if (first) l->lifecycle(l->state, KAMA_APP_SURFACE_READY);
        kama__app.now = 1;
        kama__web_resume();
    }
    return 0;
}
static inline void kama_run_loop(int32_t (*tick)(void*), void (*lifecycle)(void*, int32_t), void (*idle)(uint64_t),
                                 void* state, int32_t pace, float hz) {
    kama__loop* l = (kama__loop*)kama_alloc(sizeof *l, _Alignof(kama__loop));   // lives until the process ends
    if (!l) return;
    l->tick = tick; l->lifecycle = lifecycle; l->idle = idle; l->state = state; l->suspended = 0;
    kama__app_begin(pace, hz);
    kama__app.loop = l; kama__app.timerAt = KAMA__APP_NEVER;
    kama__app.next = emscripten_get_now();
#if defined(__EMSCRIPTEN_PTHREADS__)
    kama__app.thread = pthread_self();
#endif
    EmscriptenVisibilityChangeEvent v;
    const int watched = emscripten_set_visibilitychange_callback(l, false, kama__loop_visibility) == EMSCRIPTEN_RESULT_SUCCESS;
    if (watched && emscripten_get_visibility_status(&v) == EMSCRIPTEN_RESULT_SUCCESS && v.hidden) {
        l->suspended = 2;   // hidden from the start: RESUMED and SURFACE_READY wait for the first show
    } else {
        lifecycle(state, KAMA_APP_RESUMED);
        lifecycle(state, KAMA_APP_SURFACE_READY);
    }
    emscripten_set_main_loop_arg(kama__loop_step, l, 0, 1);   // 1 = simulate infinite loop (does not return)
}
// The web cannot keep a hidden tab ticking: the browser runs no frame for it.
static inline void kama_app_tick_while_suspended(bool on) { (void)on; }
// A plain exit() is ignored while the main loop keeps the runtime alive (keepRuntimeAlive); force a true
// shutdown so the process exits with `code`.
static inline void kama_app_exit(uint32_t code) { kama__web_disarm(); emscripten_force_exit((int)code); }
// The native idle wait has no web twin: the main loop is paused instead.
static inline void kama_app_idle_wait(uint64_t by) { (void)by; }

#elif defined(KAMA_IOS_APP)
#include <pthread.h>

// An iOS app (KR-281 decision 4): `run` hands the main thread to UIKit and does not return, a display link ticks the
// app, and the scene's states map onto `Lifecycle`. UIKit's half is std's Swift glue (include/kama_app_ios.swift, which
// the driver compiles into an app that imports std::app: decision 6), and every call into Apple's frameworks is there,
// so this arm includes no Apple header. The decisions are here, on the main thread, after each of the glue's three
// callbacks: a frame of the link, a lifecycle event, and `woken` (a wake, the isolate's kqueue, or the deadline's timer).
// Each ends in kama__ios_drive, which sets the link (running at the pace, or paused) and the one deadline. So a
// request or a new pace, made in a tick, a lifecycle event or a fiber's pass, is acted on as that callback returns.
//
// An app on demand pauses the link with nothing due, as the web pauses its main loop. A wake from another thread
// reaches the main thread first (kama__ios_wake), so it cannot land between the loop's look at the generation and its
// pause: none is lost. The isolate's fibers (decision 5) run in a pass before every tick (5a), and the run loop wakes
// for their I/O through their kqueue (5b, route A) and for their timers through the deadline (5c); while suspended the
// passes go on and the ticks do not (5d). When `tick` says false the link stops and the app stays on screen, as on the
// web (4d): the app hears nothing more, and its fibers still run.
int32_t kama__ios_main(void (*frame)(void), void (*event)(int32_t, void*), void (*woken)(void));
void kama__ios_set_link(int32_t pace, float hz);
void kama__ios_wake(void);
void kama__ios_watch(int32_t fd, int64_t delay);

#define KAMA__IOS_PAUSED KAMA_APP_ON_DEMAND   /* the link's third state: kama__ios_set_link's 2 */

// A wake reaches the main thread once until it has been taken there (kama__ios_woken clears `pending`).
static void kama__app_host_wake(void) {
    if (!__atomic_exchange_n(&kama__app.pending, 1, __ATOMIC_ACQ_REL)) kama__ios_wake();
}
static void kama__app_paced(void) { }       // every callback ends in kama__ios_drive, which reads the pace
static void kama__app_requested(void) { }   // ...and the request, a fiber's too

// The link and the deadline, from what the loop owes now. Running at the pace while resumed with a surface; on demand
// only while a tick is due; else paused. The deadline is the earlier of the fibers' (5c) and an app's later request.
static void kama__ios_drive(void) {
    kama__loop* l = (kama__loop*)kama__app.loop;
    if (!l) return;
    uint64_t by = kama__app_fibersBy();   // first: it hands the kqueue what the pass queued (5b)
    const uint64_t now = kama_now_mono_ns();
    int32_t want = KAMA__IOS_PAUSED;
    float hz = 0.0f;
    if (kama__app.running && !l->suspended && l->surfaced) {
        if (kama__app.pace != KAMA_APP_ON_DEMAND) { want = kama__app.pace; hz = kama__app.hz; }
        else {
            const uint64_t due = kama__app_due();
            if (due <= now) want = KAMA_APP_EVERY_REFRESH;   // the next frame
            else if (due < by) by = due;                      // the timer unpauses it (4g-3)
        }
    }
    if (want != kama__app.link || hz != kama__app.linkHz) {
        kama__app.link = want; kama__app.linkHz = hz;
        kama__ios_set_link(want, hz);
    }
    kama__ios_watch(kama__app_fibersFd(), by == KAMA__APP_NEVER ? -1 : by <= now ? 0 : (int64_t)(by - now));
}
// One frame of the link: the fibers' pass, then a tick if the pace says one is due.
static void kama__ios_frame(void) {
    kama__loop* l = (kama__loop*)kama__app.loop;
    if (kama__app.link == KAMA__IOS_PAUSED) kama__app.link = KAMA_APP_EVERY_REFRESH;   // unpaused, so it ran
    kama__app_pass();
    int due = kama__app.running && !l->suspended && l->surfaced;
    if (due && kama__app.pace == KAMA_APP_AT_MOST) {
        // The link's range asks for the rate, and the system may run it faster: a frame early by more than a
        // millisecond of jitter does not tick, so "at most" holds (the web's rule).
        const uint64_t now = kama_now_mono_ns(), period = kama__app_period_ns();
        if (now + 1000000u < kama__app.nextNs) due = 0;
        else kama__app.nextNs = (kama__app.nextNs + period > now) ? kama__app.nextNs + period : now + period;
    } else if (due && kama__app.pace == KAMA_APP_ON_DEMAND && kama__app_due() > kama_now_mono_ns()) {
        due = 0;
    }
    if (due) {
        kama__app_ticking();
        if (!l->tick(l->state)) kama__app_end();
    }
    kama__ios_drive();
}
// What the scene reported, mapped by the glue (4c). The layer is the app's from just before it hears SurfaceReady until
// just after it has heard SurfaceLost; a resume is a wake, so an app on demand ticks when it is back.
static void kama__ios_event(int32_t e, void* layer) {
    kama__loop* l = (kama__loop*)kama__app.loop;
    if (e == KAMA_APP_RESUMED) { l->suspended = 0; kama__app.now = 1; kama__app.nextNs = kama_now_mono_ns(); }
    else if (e == KAMA_APP_SUSPENDED) l->suspended = 1;
    else if (e == KAMA_APP_SURFACE_READY) { kama__app.layer = layer; l->surfaced = 1; kama__app.now = 1; }
    if (kama__app.running) l->lifecycle(l->state, e);
    if (e == KAMA_APP_SURFACE_LOST) { kama__app.layer = NULL; l->surfaced = 0; }
    kama__ios_drive();
}
// A wake, the fibers' queue, or the deadline: a pass, and the link set from what is owed now.
static void kama__ios_woken(void) {
    __atomic_store_n(&kama__app.pending, 0, __ATOMIC_SEQ_CST);   // before the look at the generation: none is lost
    kama__app_pass();
    kama__ios_drive();
}
static inline void kama_run_loop(int32_t (*tick)(void*), void (*lifecycle)(void*, int32_t), void (*idle)(uint64_t),
                                 void* state, int32_t pace, float hz) {
    if (!pthread_main_np())
        KAMA__APP_PANIC("std::app::run is called on main's thread in an iOS app: UIKit runs only there");
    kama__loop* l = (kama__loop*)kama_alloc(sizeof *l, _Alignof(kama__loop));   // lives until the process ends
    if (!l) KAMA__APP_PANIC("std::app::run: out of memory");
    l->tick = tick; l->lifecycle = lifecycle; l->idle = idle; l->state = state; l->suspended = 1; l->surfaced = 0;
    kama__app_begin(pace, hz);
    kama__app.loop = l; kama__app.link = -1; kama__app.nextNs = kama_now_mono_ns();
    (void)kama__ios_main(kama__ios_frame, kama__ios_event, kama__ios_woken);   // "this function never returns" (Apple)
    abort();
}
static inline void kama_app_tick_while_suspended(bool on) { (void)on; }   // an inactive app does minimal work (4c)
// iOS has no graceful exit (QA1561); `quit` ends the process for the test legs, and `kama run` reads its status (4d).
static inline void kama_app_exit(uint32_t code) { exit(kama__exit_status((int)code)); }
static inline void kama_app_idle_wait(uint64_t by) { (void)by; }   // the run loop is the wait
// std::app::ios::layer(): the scene's CAMetalLayer, valid from SurfaceReady to SurfaceLost, else null (4e).
static inline void* kama_app_ios_layer(void) { return kama__app.layer; }

#elif defined(KAMA_ANDROID_APP)
#include <android_native_app_glue.h>
#include <pthread.h>

// The entry's (include/kama_android_app.h): the glue's app, the thread `android_main` runs on (the loop's), the one
// input handler, and whether the program asked to keep ticking while suspended.
extern struct android_app* kama__android_app;
extern pthread_t kama__android_thread;
extern bool (*kama__android_input)(void*);
extern bool kama__app_awake;

static void kama__app_host_wake(void) {
    if (kama__android_app && kama__android_app->looper) ALooper_wake(kama__android_app->looper);   // any thread
}
static void kama__app_paced(void) { }       // the loop reads the pace before its next wait
static void kama__app_requested(void) { }   // ...and the request, a fiber's too: fibers run in the loop's own passes

// A command ticks an app on demand when the app hears it (a lifecycle event) or when it is the window's own news, which a
// window package's wait returns for natively: a new size or content rect, a redraw the OS asks for, a configuration the
// app draws for (kama's manifest keeps a rotation in the activity, so it arrives as these, never as a new window). The
// glue's bookkeeping (START, STOP, SAVE_STATE, INPUT_CHANGED, DESTROY) wakes nothing. Until 0.9.963 every command ticked:
// an activity's start ticked an app on demand when its input queue was attached, a tick it could not tell from one it
// asked for.
static void kama__android_cmd(struct android_app* app, int32_t cmd) {
    kama__loop* l = (kama__loop*)app->userData;
    switch (cmd) {
        case APP_CMD_RESUME:       l->suspended = 0; l->lifecycle(l->state, KAMA_APP_RESUMED); break;
        case APP_CMD_PAUSE:        l->suspended = 1; l->lifecycle(l->state, KAMA_APP_SUSPENDED); break;
        case APP_CMD_INIT_WINDOW:  if (!app->window) return; l->surfaced = 1; l->lifecycle(l->state, KAMA_APP_SURFACE_READY); break;
        case APP_CMD_TERM_WINDOW:  l->lifecycle(l->state, KAMA_APP_SURFACE_LOST); break;   // before the glue lets it go
        case APP_CMD_GAINED_FOCUS: l->lifecycle(l->state, KAMA_APP_FOCUS_GAINED); break;
        case APP_CMD_LOST_FOCUS:   l->lifecycle(l->state, KAMA_APP_FOCUS_LOST); break;
        case APP_CMD_LOW_MEMORY:   l->lifecycle(l->state, KAMA_APP_LOW_MEMORY); break;
        case APP_CMD_WINDOW_RESIZED: case APP_CMD_CONTENT_RECT_CHANGED: case APP_CMD_WINDOW_REDRAW_NEEDED:
        case APP_CMD_CONFIG_CHANGED: break;
        default: return;
    }
    kama__app.now = 1;
}
// The looper's timeout for the first poll of a pass, in milliseconds: 0 when a tick is due, -1 to wait for a source
// or a wake, else the time to the next deadline, rounded up so the tick after it is never early.
static inline int kama__android_timeout(int ticking, uint64_t* next) {
    if (!ticking) return -1;
    uint64_t due = 0;
    if (kama__app.pace == KAMA_APP_AT_MOST) due = *next;
    else if (kama__app.pace == KAMA_APP_ON_DEMAND) due = kama__app_due();
    if (due == KAMA__APP_NEVER) return -1;
    const uint64_t now = kama_now_mono_ns();
    if (due <= now) return 0;
    const uint64_t ms = (due - now + 999999u) / 1000000u;
    return ms > 0x7fffffff ? 0x7fffffff : (int)ms;
}
#if defined(KAMA__APP_FIBERS)
#include <unistd.h>
// The isolate's fibers on Android (KR-411; decision 5). The looper is the loop's wait, so the scheduler's queue joins it
// (`ALooper_addFd` of its epoll descriptor, readable while it holds an event, as Chromium adds its descriptors), and a
// pass follows every return of the looper's poll. While suspended the passes go on and the ticks do not.
#define KAMA__ANDROID_FIBERS LOOPER_ID_USER
// 5c: the looper's timeout is the earlier of the app's and the fibers' (now when one is ready, else its earliest timer).
static inline int kama__android_fibersTimeout(int timeout) {
    const uint64_t by = kama__app_fibersBy();
    if (by == KAMA__APP_NEVER) return timeout;
    const uint64_t now = kama_now_mono_ns();
    const uint64_t ms = by <= now ? 0 : (by - now + 999999u) / 1000000u;
    const int t = ms > 0x7fffffff ? 0x7fffffff : (int)ms;
    return timeout < 0 || t < timeout ? t : timeout;
}
#endif
// Each pass answers every pending command and input event, runs the isolate's fibers, then ticks if the pace says one
// is due. It waits in the looper while suspended and not kept awake (no CPU, and an OpenXR session can keep polling),
// and while an app on demand has nothing due. `DESTROY` (Back, or the activity finished) ends it, after its SUSPENDED
// and SURFACE_LOST were heard, with no further tick.
static inline void kama_run_loop(int32_t (*tick)(void*), void (*lifecycle)(void*, int32_t), void (*idle)(uint64_t),
                                 void* state, int32_t pace, float hz) {
    struct android_app* app = kama__android_app;
    kama__loop l = { tick, lifecycle, idle, state, app->activityState != APP_CMD_RESUME, app->window != NULL };
    app->userData = &l;
    app->onAppCmd = kama__android_cmd;
    kama__app_begin(pace, hz);
    uint64_t next = kama_now_mono_ns();
    if (!l.suspended) lifecycle(state, KAMA_APP_RESUMED);           // a second `run` in the same activity
    if (app->window) lifecycle(state, KAMA_APP_SURFACE_READY);
#if defined(KAMA__APP_FIBERS)
    int fibers = -1, drains = 0;   // the scheduler's queue in the looper, from the first wait that finds one
#endif
    while (!app->destroyRequested) {
        // No tick before the activity's window: every host says `Resumed`, then `SurfaceReady`, before the first one.
        // An activity's window arrives after its resume, so until 0.9.979 an app ticked between the two.
        const int ticking = (!l.suspended || kama__app_awake) && l.surfaced && !app->destroyRequested;
        int timeout = kama__android_timeout(ticking, &next);
#if defined(KAMA__APP_FIBERS)
        if (fibers < 0 && (fibers = kama_sched_watchFd(&drains)) >= 0
            && ALooper_addFd(app->looper, fibers, KAMA__ANDROID_FIBERS, ALOOPER_EVENT_INPUT, NULL, NULL) != 1)
            KAMA__APP_PANIC("std::app: the looper could not watch this isolate's fibers");
        timeout = kama__android_fibersTimeout(timeout);
#endif
        for (;;) {
            struct android_poll_source* src = NULL;
            int events = 0;
            const int r = ALooper_pollOnce(timeout, NULL, &events, (void**)&src);
            timeout = 0;   // the rest of the pass drains what is already there
            if (r == ALOOPER_POLL_TIMEOUT || r == ALOOPER_POLL_ERROR || r == ALOOPER_POLL_WAKE) break;
#if defined(KAMA__APP_FIBERS)
            if (r == KAMA__ANDROID_FIBERS) {   // readable until the pass below takes what it holds, so the drain stops
                if (drains) kama_sched_watchDrain(fibers);   // a set that keeps what it reported until pulled
                break;
            }
#endif
            if (src) {
                src->process(app, src);   // a command says itself whether it ticks (kama__android_cmd)
                if (src->id == LOOPER_ID_INPUT) kama__app.now = 1;   // input always does
            }
            if (app->destroyRequested) break;
        }
        kama__app_pass();   // whatever ended the wait: what the tick reads, the fibers did (5a), and their I/O ran (5b)
        if (!ticking || app->destroyRequested || (l.suspended && !kama__app_awake)) continue;
        if (kama__app.pace == KAMA_APP_AT_MOST) {
            const uint64_t now = kama_now_mono_ns();
            if (now < next) continue;
            next = (next + kama__app_period_ns() > now) ? next + kama__app_period_ns() : now + kama__app_period_ns();
        } else if (kama__app.pace == KAMA_APP_ON_DEMAND && kama__app_due() > kama_now_mono_ns()) {
            continue;
        }
        kama__app_ticking();
        if (!tick(state)) break;
    }
#if defined(KAMA__APP_FIBERS)
    if (fibers >= 0) { (void)ALooper_removeFd(app->looper, fibers); kama_sched_unwatch(); }
#endif
    kama__app_end();
    app->onAppCmd = NULL;
    app->userData = NULL;
}
static inline void kama_app_tick_while_suspended(bool on) { kama__app_awake = on; }
static inline void kama_app_exit(uint32_t code) { exit((int)code); }
static inline void kama_app_idle_wait(uint64_t by) { (void)by; }   // the looper is the wait

// std::app::android's accessors. The window is the glue's: set on the loop's thread, valid from SURFACE_READY to
// SURFACE_LOST.
static inline void* kama_app_android_window(void) { return kama__android_app->window; }
static inline void* kama_app_android_activity(void) { return kama__android_app->activity; }
// The handler runs on the loop's thread, which is what its `@callerThread` type promises, so it is set from there.
static inline void kama_app_android_set_input(bool (*handler)(void*)) {
    if (!pthread_equal(pthread_self(), kama__android_thread)) {
        static const char msg[] = "std::app::android::setInputHandler is called on the thread that runs the app's loop";
        kama_panic(kama_string_lit(msg, sizeof msg - 1));
    }
    kama__android_input = handler;
}

#else

// Native: a plain loop. Returns once tick returns 0. Nothing suspends a desktop program, so RESUMED and
// SURFACE_READY are its only events. A window package that owns the OS's event queue installs its wait
// (std::app::setEventWait): then the idle wait is the package's, called through kama's `idle`, and its wake is
// called beside the idle wait's notify, so another isolate's wake ends it. Its input wakes the app's `Waker` (as a
// page's script calls `Module._kama_app_wake()`), so a return is a tick only when something asked for one.

static inline int kama__app_package(void) { return __atomic_load_n(&kama__app.eventWake, __ATOMIC_ACQUIRE) != NULL; }
// The idle wait looks again at what the loop owes: a wake, or a request on the loop's thread (a fiber's, made while
// the wait parks the root, must end it, or it would be seen only at the old deadline: 474 ms late, measured).
static inline void kama__app_nudge(void) {
    __atomic_add_fetch(&kama__app.epoch, 1u, __ATOMIC_SEQ_CST);
    kama_atomic_notify(&kama__app.epoch, 1);
}
// End the package's wait, once until it has returned (the loop clears `pending` after each return).
static inline void kama__app_post(void) {
    void (*w)(void) = __atomic_load_n(&kama__app.eventWake, __ATOMIC_ACQUIRE);
    if (w && !__atomic_exchange_n(&kama__app.pending, 1, __ATOMIC_ACQ_REL)) w();
}
// From the loop's own thread the package's wait is not running: this is a tick, a lifecycle event, a fiber's pass, or
// one of the package's own callbacks, inside a wait that returns once they are done. A post there would only leave an
// empty event that ends the next wait at once.
static void kama__app_host_wake(void) {
    kama__app_nudge();
    if (!(kama__app_here && kama__app.running)) kama__app_post();
}
static void kama__app_paced(void) { }   // the loop reads the pace before its next wait
static void kama__app_requested(void) { kama__app_nudge(); }

// 5b's watcher: a thread that waits on the scheduler's queue while the loop waits in the package's, which cannot see
// it, and ends that wait when a fiber's I/O, timer queue or remote wake has work (Electron's embed thread, GTK's select
// thread). After each wake it sends it waits for the loop's next pass, which takes what the queue reported, so it never
// spins on a queue that is still readable. Made at the first package wait on an isolate that runs fibers; stopped and
// joined when `run` returns. Windows' twin is below; the poll(2) arm, which only tests reach on these hosts, has none.
#if defined(KAMA__APP_FIBERS) && (defined(__APPLE__) || defined(__FreeBSD__) || defined(__linux__))
#include <pthread.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/epoll.h>
#include <sys/eventfd.h>
#else
#include <sys/event.h>
#endif
typedef struct kama__app_watcher {
    pthread_t thread;
    int on;             // the thread runs
    int q;              // its own queue: the scheduler's descriptor, and the stop event
    int fd, drains;     // the scheduler's descriptor, and whether the watcher pulls it (the ring's set, KR-412)
    int stop;           // Linux: the stop eventfd (kqueue: a user event on `q`)
    int32_t ending;
    uint32_t passes;    // the loop's passes: after each wake the thread waits for this to move
} kama__app_watcher;
static void* kama__app_watch(void* arg) {
    kama__app_watcher* w = (kama__app_watcher*)arg;
    for (;;) {
#if defined(__linux__)
        struct epoll_event ev[2];
        const int n = epoll_wait(w->q, ev, 2, -1);
#else
        struct kevent ev[2];
        const int n = kevent(w->q, NULL, 0, ev, 2, NULL);
#endif
        if (__atomic_load_n(&w->ending, __ATOMIC_ACQUIRE)) break;
        if (n <= 0) continue;                                  // a signal
        if (w->drains) kama_sched_watchDrain(w->fd);   // before the wake: what it reported is taken, so a later one counts
        uint32_t seen = __atomic_load_n(&w->passes, __ATOMIC_SEQ_CST), got;
        kama__app_post();
        (void)kama_atomic_wait_until(&w->passes, &seen, &got, sizeof seen, KAMA__WAIT_NONE);
    }
    return NULL;
}
static inline void kama__app_watchStart(kama__app_watcher* w) {
    if (w->on) return;
    const int fd = kama_sched_watchFd(&w->drains);
    if (fd < 0) return;                                        // no fibers yet, or the Poller arm
    w->fd = fd;
    int ok;
#if defined(__linux__)
    w->q = epoll_create1(EPOLL_CLOEXEC);
    w->stop = eventfd(0, EFD_CLOEXEC);
    struct epoll_event a; memset(&a, 0, sizeof a); a.events = EPOLLIN; a.data.u32 = 0;
    struct epoll_event b; memset(&b, 0, sizeof b); b.events = EPOLLIN; b.data.u32 = 1;
    ok = w->q >= 0 && w->stop >= 0 && epoll_ctl(w->q, EPOLL_CTL_ADD, fd, &a) == 0 &&
         epoll_ctl(w->q, EPOLL_CTL_ADD, w->stop, &b) == 0;
#else
    w->q = kqueue();
    struct kevent ch[2];
    EV_SET(&ch[0], (uintptr_t)fd, EVFILT_READ, EV_ADD, 0, 0, NULL);            // level: a pass empties it
    EV_SET(&ch[1], 1, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
    ok = w->q >= 0 && kevent(w->q, ch, 2, NULL, 0, NULL) == 0;
#endif
    ok = ok && pthread_create(&w->thread, NULL, kama__app_watch, w) == 0;
    if (!ok) KAMA__APP_PANIC("std::app: the thread that ends the window package's wait for this isolate's fibers could not be made");
    w->on = 1;
}
// After each pass: the watcher, waiting for one, watches again.
static inline void kama__app_passed(kama__app_watcher* w) {
    if (!w->on) return;
    __atomic_add_fetch(&w->passes, 1u, __ATOMIC_SEQ_CST);
    kama_atomic_notify(&w->passes, 1);
}
static inline void kama__app_watchStop(kama__app_watcher* w) {
    if (!w->on) return;
    __atomic_store_n(&w->ending, 1, __ATOMIC_RELEASE);
#if defined(__linux__)
    const uint64_t one = 1; (void)!write(w->stop, &one, sizeof one);
#else
    struct kevent k; EV_SET(&k, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL); (void)kevent(w->q, &k, 1, NULL, 0, NULL);
#endif
    kama__app_passed(w);                                       // a thread waiting for a pass stops waiting
    (void)pthread_join(w->thread, NULL);
    close(w->q);
#if defined(__linux__)
    close(w->stop);
#endif
    kama_sched_unwatch();
    w->on = 0;
}
#elif defined(KAMA__APP_FIBERS) && defined(_WIN32) && defined(KAMA__SCHED_POLLER)
#include <process.h>
// Windows' watcher (KR-398). The scheduler's queue is a completion port, and only a wait sees into one, which takes what
// it sees. So the thread takes one packet, posts it back unchanged for the loop's pass, and ends the package's wait, as
// Electron's embed thread does (`node_bindings_win.cc`). The copy reads as the original: a packet means its key and its
// pointer, and a poll's status is in the poll's own record. What a held packet changes is handled where it lands: a
// handle park's cancel waits for its report (kama__poller_waitCancel), and a timer packet set again meanwhile is
// stale (the poller's `timerGen`).
typedef struct kama__app_watcher {
    HANDLE thread, port;
    int on;
    int32_t ending;
    uint32_t passes;    // the loop's passes: after each wake the thread waits for this to move
} kama__app_watcher;
static unsigned __stdcall kama__app_watch(void* arg) {
    kama__app_watcher* w = (kama__app_watcher*)arg;
    for (;;) {
        DWORD n = 0; ULONG_PTR key = 0; LPOVERLAPPED ov = NULL;
        if (!GetQueuedCompletionStatus(w->port, &n, &key, &ov, INFINITE) && !ov) break;   // no packet: the port failed
        if (key == (ULONG_PTR)(void*)w && !ov) break;                                       // watchStop's
        if (!PostQueuedCompletionStatus(w->port, n, key, ov))
            KAMA__APP_PANIC("std::app: a completion the window package's watcher took could not be handed back to the fiber scheduler");
        if (__atomic_load_n(&w->ending, __ATOMIC_ACQUIRE)) break;
        uint32_t seen = __atomic_load_n(&w->passes, __ATOMIC_SEQ_CST), got;
        kama__app_post();
        (void)kama_atomic_wait_until(&w->passes, &seen, &got, sizeof seen, KAMA__WAIT_NONE);
    }
    return 0;
}
static inline void kama__app_watchStart(kama__app_watcher* w) {
    if (w->on) return;
    w->port = (HANDLE)kama_sched_watchPort();
    if (!w->port) return;                                      // no fibers yet
    w->thread = (HANDLE)_beginthreadex(NULL, 0, kama__app_watch, w, 0, NULL);
    if (!w->thread) KAMA__APP_PANIC("std::app: the thread that ends the window package's wait for this isolate's fibers could not be made");
    w->on = 1;
}
static inline void kama__app_passed(kama__app_watcher* w) {
    if (!w->on) return;
    __atomic_add_fetch(&w->passes, 1u, __ATOMIC_SEQ_CST);
    kama_atomic_notify(&w->passes, 1);
}
static inline void kama__app_watchStop(kama__app_watcher* w) {
    if (!w->on) return;
    __atomic_store_n(&w->ending, 1, __ATOMIC_RELEASE);
    // A key no other packet carries ends the thread's wait. If the thread is waiting for a pass instead, it takes this
    // or a packet ahead of it next, and the scheduler's wait passes over one left behind (it has no pointer).
    (void)PostQueuedCompletionStatus(w->port, 0, (ULONG_PTR)(void*)w, NULL);
    kama__app_passed(w);                                       // a thread waiting for a pass stops waiting
    (void)WaitForSingleObject(w->thread, INFINITE);
    CloseHandle(w->thread);
    w->on = 0;
}
#else
typedef struct kama__app_watcher { int on; } kama__app_watcher;
static inline void kama__app_watchStart(kama__app_watcher* w) { (void)w; }
static inline void kama__app_passed(kama__app_watcher* w) { (void)w; }
static inline void kama__app_watchStop(kama__app_watcher* w) { (void)w; }
#endif

// The idle wait with no window package: until `epoch` moves on from what the loop saw before it judged what it owes,
// or `by`. A wait on an isolate that runs fibers parks its root, so the scheduler runs the isolate's fibers meanwhile.
static inline void kama_app_idle_wait(uint64_t by) {
    if (kama__app_package() && !kama__app_installer)
        KAMA__APP_PANIC("std::app::setEventWait is called on the thread that runs the app's loop, and it was called on "
                        "another: the loop would never wait on the window's events");
    uint32_t seen = kama__app.epochSeen, got;
    (void)kama_atomic_wait_until(&kama__app.epoch, &seen, &got, sizeof seen, by == KAMA__APP_NEVER ? KAMA__WAIT_NONE : by);
}
// One wait, until `by` at the latest; the caller has read `epochSeen` before judging what it owes. Without a package
// the wait parks the root, which runs the fibers. The package's wait cannot see them, so they bound its deadline (5c:
// at once when one is ready, else its earliest timer), the watcher ends it for their I/O (5b), and a pass follows
// every return (5a). Answers whether it ran that pass.
static inline int kama__app_wait(void (*idle)(uint64_t), uint64_t by, kama__app_watcher* w) {
    if (!kama__app_package()) { idle(by); return 0; }
    kama__app_watchStart(w);
    const uint64_t fibers = kama__app_fibersBy();
    idle(fibers < by ? fibers : by);
    __atomic_store_n(&kama__app.pending, 0, __ATOMIC_SEQ_CST);   // it returned: the next wake posts again
    kama__app_pass();
    kama__app_passed(w);
    return 1;
}
static inline void kama_run_loop(int32_t (*tick)(void*), void (*lifecycle)(void*, int32_t), void (*idle)(uint64_t),
                                 void* state, int32_t pace, float hz) {
    kama__app_watcher watcher; memset(&watcher, 0, sizeof watcher);
    kama__app_begin(pace, hz);
    lifecycle(state, KAMA_APP_RESUMED);
    lifecycle(state, KAMA_APP_SURFACE_READY);
    uint64_t next = kama_now_mono_ns();
    for (;;) {
        int passed = 0;
        if (kama__app.pace == KAMA_APP_ON_DEMAND) {
            // Until a wake moves the generation or a request is due. Every return of the package's wait was a tick
            // until decision 5: its input now wakes the app as any other source does, and a return for a fiber's I/O
            // is a pass and no tick.
            for (;;) {
                kama__app.epochSeen = __atomic_load_n(&kama__app.epoch, __ATOMIC_SEQ_CST);   // before judging: none lost
                const uint64_t due = kama__app_due();
                if (due == 0 || (due != KAMA__APP_NEVER && due <= kama_now_mono_ns())) break;
                passed = kama__app_wait(idle, due, &watcher);
            }
            next = kama_now_mono_ns();
        } else if (kama__app.pace == KAMA_APP_AT_MOST) {
            // Until `next`, whatever wakes the loop (a wake brings no earlier tick), so the window is answered meanwhile.
            for (uint64_t now = kama_now_mono_ns(); now < next; now = kama_now_mono_ns()) {
                kama__app.epochSeen = __atomic_load_n(&kama__app.epoch, __ATOMIC_SEQ_CST);
                passed = kama__app_wait(idle, next, &watcher);
            }
            const uint64_t now = kama_now_mono_ns(), period = kama__app_period_ns();
            next = (next + period > now) ? next + period : now + period;
        }
        if (!passed) { kama__app_pass(); kama__app_passed(&watcher); }   // 5a: what the tick reads, its fibers did
        kama__app_ticking();
        if (!tick(state)) break;
    }
    kama__app_watchStop(&watcher);
    kama__app_end();
}
static inline void kama_app_tick_while_suspended(bool on) { (void)on; }
static inline void kama_app_exit(uint32_t code) { exit(kama__exit_status((int)code)); }   /* `kama run` on iOS reads it */
#if defined(__ANDROID__)
// An Android executable (`adb shell`) has no activity: std::app::android hands out nothing.
static inline void* kama_app_android_window(void) { return NULL; }
static inline void* kama_app_android_activity(void) { return NULL; }
static inline void kama_app_android_set_input(bool (*handler)(void*)) { (void)handler; }
#endif
#if defined(__APPLE__) && TARGET_OS_IOS
// An iOS executable (`simctl spawn`, a program that is not an app) has no scene: std::app::ios hands out nothing.
static inline void* kama_app_ios_layer(void) { return NULL; }
#endif

#endif

// std::app::setEventWait's C half: the package's wake, process-wide, and which package it is. A second install panics
// naming both, since one package owns a desktop's OS event queue.
static inline void kama_app_set_event_wake(const char* owner, size_t n, void (*wake)(void)) {
    if (__atomic_load_n(&kama__app.eventWake, __ATOMIC_ACQUIRE)) {
        const char* first = kama__app.owner ? kama__app.owner : "?";
        static const char a[] = "std::app::setEventWait: `", b[] = "` installed the loop's event wait, and `",
                          c[] = "` installs another — one package owns the OS's event queue";
        const size_t fn = __builtin_strlen(first), len = (sizeof a - 1) + fn + (sizeof b - 1) + n + (sizeof c - 1);
        char* m = (char*)kama_alloc(len, 1);
        if (m) {
            char* p = m;
            __builtin_memcpy(p, a, sizeof a - 1); p += sizeof a - 1;
            __builtin_memcpy(p, first, fn); p += fn;
            __builtin_memcpy(p, b, sizeof b - 1); p += sizeof b - 1;
            __builtin_memcpy(p, owner, n); p += n;
            __builtin_memcpy(p, c, sizeof c - 1);
            kama_panic(kama_string_lit(m, len));
        }
        KAMA__APP_PANIC("std::app::setEventWait: a second package installs the loop's event wait");
    }
    char* copy = (char*)kama_alloc(n + 1, 1);   // kept for the program's life, as the install is
    if (copy) { __builtin_memcpy(copy, owner, n); copy[n] = 0; }
    kama__app.owner = copy;
    kama__app_installer = 1;
    __atomic_store_n(&kama__app.eventWake, wake, __ATOMIC_RELEASE);
}
static inline bool kama_app_on_loop_thread(void) { return kama__app_here != 0; }

#endif  // KAMA_APP_H
