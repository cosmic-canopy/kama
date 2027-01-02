#ifndef KAMA_CTRL_H
#define KAMA_CTRL_H

// kama reference-count control-block ops — the seam behind `Shared<T>`/`Weak<T>` (M6.2).
//
// A `Shared`/`Weak` handle refers to a `kama_ctrl { size_t kama_strong; size_t kama_weak; }` (kama_runtime.h), the header
// of the object's own block.
// The library (concrete-element) `Shared`/`Weak` in lib/std/memory/{shared,weak}.kama route EVERY
// strong/weak count mutation through the functions here instead of poking the counter inline, so the two
// refcount FLAVORS live in one audited place:
//
//   * `atomic == 0` (the default `Rc`): plain non-atomic counter ops — zero overhead, single-isolate.
//   * `atomic == 1` (a `Shared<immutable T>`): Arc-correct atomics — a deeply-immutable payload is
//     race-free even when several isolates clone/drop the handle concurrently (M6.2's safe-sharing seam).
//
// `atomic` is a COMPILE-TIME constant where the handle's type settles it, a handle over a class (the emitter passes
// `__kama_ctrl_atomic()`, which lowers to 0/1 per Shared/Weak instance), so the `if (atomic)` branch folds away — the
// plain path keeps `c->kama_strong++` and never pays for atomics it doesn't use. A handle over a CONTRACT holds an
// object of any type, an immutable one that another isolate's `Shared<Paint>` counts too, so it asks the block, which
// knows (`kama_ctrl_atomic`): through 0.10.24 it counted plainly, and two isolates that each widened a `Shared<Paint>`
// to a `Shared<Tone>` lost counts and freed the object twice (KR-850). The `__atomic_*` builtins lower to lock-free
// instructions on native AND emscripten from one source, exactly like kama_atomic.h.
//
// Ordering follows Rust's `Arc`: retains are RELAXED (no data published by acquiring a reference); the
// last strong release is RELEASE + an ACQUIRE fence before the pointee is destroyed (so the destroying
// isolate sees every prior write). A deeply-immutable graph is ACYCLIC by construction, so the plain
// path's "keep strong at 1 during the pointee dtor" cycle dance is unnecessary on the atomic path.
//
// This header is included by kama_runtime.h right after the `kama_ctrl` typedef (it needs that type); it is
// not self-contained and is not meant to be included on its own.

// A bare-metal chip may have no atomic read-modify-write of a word (a Cortex-M0, an rv32imc), where the builtins below would
// call a libatomic the board lacks: there the counts go through kama_atomic.h's per-width layer, which masks interrupts
// where the chip needs it (KR-349). Every other build uses the builtins, unchanged.
#if defined(KAMA_TARGET_EMBEDDED)
  #include "kama_atomic.h"
  #if __SIZEOF_SIZE_T__ == 4
    typedef uint32_t kama__ctrl_word;
    #define KAMA__CTRL(op) kama__atomic_##op##4
  #else
    typedef uint64_t kama__ctrl_word;
    #define KAMA__CTRL(op) kama__atomic_##op##8
  #endif
  #define KAMA__CTRL_ADD(p, v, mo)          KAMA__CTRL(add)((kama__ctrl_word*)(p), v, mo)
  #define KAMA__CTRL_SUB(p, v, mo)          KAMA__CTRL(sub)((kama__ctrl_word*)(p), v, mo)
  #define KAMA__CTRL_LOAD(p, mo)            KAMA__CTRL(load)((kama__ctrl_word*)(p), mo)
  #define KAMA__CTRL_CAS(p, e, d, smo, fmo) KAMA__CTRL(cas)((kama__ctrl_word*)(p), (kama__ctrl_word*)(e), d, smo, fmo)
#else
  #define KAMA__CTRL_ADD(p, v, mo)          __atomic_fetch_add(p, v, mo)
  #define KAMA__CTRL_SUB(p, v, mo)          __atomic_fetch_sub(p, v, mo)
  #define KAMA__CTRL_LOAD(p, mo)            __atomic_load_n(p, mo)
  #define KAMA__CTRL_CAS(p, e, d, smo, fmo) __atomic_compare_exchange_n(p, e, d, 1, smo, fmo)
#endif

// The acquire after a last release, ordering every earlier holder's release before the pointee's drop and the block's
// free. A fence, except under ThreadSanitizer, which does not model a standalone fence: there the drop and free on
// another isolate than the earlier release are reported as a data race with it. Under TSan it is an acquire load of
// the counter just released instead, which reads that release's own write and so synchronizes with every release
// before it. Rust's `Arc` does the same, by its `acquire!` macro, for the same reason.
#if defined(__has_feature)
  #if __has_feature(thread_sanitizer)
    #define KAMA__CTRL_TSAN 1
  #endif
#endif
#if defined(__SANITIZE_THREAD__) && !defined(KAMA__CTRL_TSAN)
  #define KAMA__CTRL_TSAN 1
#endif
#if defined(KAMA__CTRL_TSAN)
  #define KAMA__CTRL_ACQUIRE(p) ((void)KAMA__CTRL_LOAD(p, __ATOMIC_ACQUIRE))
#else
  #define KAMA__CTRL_ACQUIRE(p) __atomic_thread_fence(__ATOMIC_ACQUIRE)
#endif

// The plain path's last release marks the block DROPPING for as long as the pointee's destructor runs. The block
// must outlive a `Weak` that destructor releases (a back-edge into this same block — a cycle), so `strong` cannot
// fall to 0 yet; and nothing may upgrade to a value halfway through being dropped. Through 0.9.693 `strong` was held
// at 1 instead, so a `Weak` upgraded by the destructor succeeded, escaped, and dangled once the value was freed
// (KR-211). The atomic path needs no mark: its `strong` reaches 0 before the destructor, and an upgrade refuses 0.
#define KAMA_CTRL_DROPPING ((size_t)-1)

// A new block: one strong reference, and one weak one, which the strong handles hold together until the value is
// dropped. So `weak` counts every `Weak` plus one while any strong handle remains, and the block is freed by whichever
// release takes `weak` to 0, and by no other: the last strong one, after dropping the value, or the last `Weak`, after
// that. That is Rust's `Rc`/`Arc` layout. Through 0.9.1182 `weak` counted only the `Weak`s, and the last weak release
// freed the block when it saw `strong` at 0. On the atomic path `strong` reaches 0 before the value is dropped, so a
// last `Weak` let go on another isolate in that window freed the block under the drop, and the strong release then
// freed it again. Every site that makes a block calls this (an allocator does not zero), so a field added to
// `kama_ctrl` is set in one place.
//
// `atomic` says whether another isolate may hold the object: 1 where the block is made for a `Shared<immutable T>`, 0
// for any other, and for one made behind a contract handle, which never crosses. It is kept as the top bit of the weak
// count, so the block does not grow, and it never changes, so a count beside it moves under it (KR-850).
#define KAMA_CTRL_ATOMIC ((size_t)1 << (sizeof(size_t) * 8 - 1))
static inline void kama_ctrl_init(kama_ctrl* c, int atomic) {
    c->kama_strong = 1; c->kama_weak = atomic ? KAMA_CTRL_ATOMIC + 1 : 1;
}
// Is the block's count atomic? A relaxed load: another isolate may be counting a `Weak` in the same word.
static inline int kama_ctrl_atomic(kama_ctrl* c) {
    return (KAMA__CTRL_LOAD(&c->kama_weak, __ATOMIC_RELAXED) & KAMA_CTRL_ATOMIC) != 0;
}

// The control block of a `Shared`'s object: the header of the object's own block, immediately before it (KR-399, the
// one-block layout beside `kama_head_offset`). `new` places the object; the box's `adopt` finds and sets its counts here.
static inline kama_ctrl* kama_ctrl_of(void* obj) { return (kama_ctrl*)(void*)((char*)obj - sizeof(kama_ctrl)); }

// Is the value alive — neither dropped nor being dropped? What a `Weak` asks before it hands out a `Shared`.
static inline int kama_ctrl_alive(const kama_ctrl* c) {
    return c->kama_strong != 0 && c->kama_strong != KAMA_CTRL_DROPPING;
}

// Retain one strong reference (a `Shared` clone / bare copy).
static inline void kama_ctrl_retain_strong(kama_ctrl* c, int atomic) {
    if (atomic) KAMA__CTRL_ADD(&c->kama_strong, (size_t)1, __ATOMIC_RELAXED);
    else        c->kama_strong += 1;
}

// Retain one weak reference (a `Weak` clone / `downgrade`).
static inline void kama_ctrl_retain_weak(kama_ctrl* c, int atomic) {
    if (atomic) KAMA__CTRL_ADD(&c->kama_weak, (size_t)1, __ATOMIC_RELAXED);
    else        c->kama_weak += 1;
}

// Release one strong reference. Returns 1 iff this was the LAST strong ref — the caller then destroys the
// pointee and calls kama_ctrl_finish_strong. The PLAIN path does not decrement on the last ref: it marks the
// block DROPPING while the pointee dtor runs (see KAMA_CTRL_DROPPING). The ATOMIC path fetch_sub(release)s
// and, if it was last, acquires (KAMA__CTRL_ACQUIRE; an immutable graph is acyclic, so no dance is needed).
static inline int kama_ctrl_release_strong(kama_ctrl* c, int atomic) {
    if (atomic) {
        if (KAMA__CTRL_SUB(&c->kama_strong, (size_t)1, __ATOMIC_RELEASE) == 1) {
            KAMA__CTRL_ACQUIRE(&c->kama_strong);
            return 1;
        }
        return 0;
    }
    if (c->kama_strong == 1) { c->kama_strong = KAMA_CTRL_DROPPING; return 1; }   // last: dropping, not yet 0
    c->kama_strong -= 1;
    return 0;
}

// Release one weak reference: a `Weak`'s, or the one the strong handles hold together (kama_ctrl_init). Returns 1 iff
// it was the last, and the block is to be freed. A plain block's word is its count: its top bit is clear.
static inline int kama_ctrl_release_weak(kama_ctrl* c, int atomic) {
    if (atomic) {
        if (KAMA__CTRL_SUB(&c->kama_weak, (size_t)1, __ATOMIC_RELEASE) == KAMA_CTRL_ATOMIC + 1) {
            KAMA__CTRL_ACQUIRE(&c->kama_weak);
            return 1;
        }
        return 0;
    }
    return --c->kama_weak == 0;
}

// Called after the last strong release has dropped the value (or moved it out): the strong handles' weak reference
// goes. Plain: `strong` was marked DROPPING and is zeroed first. Returns 1 iff the block is to be freed, which it is
// not while a `Weak` remains; the last of those frees it.
static inline int kama_ctrl_finish_strong(kama_ctrl* c, int atomic) {
    if (!atomic) c->kama_strong = 0;
    return kama_ctrl_release_weak(c, atomic);
}

// Try to acquire a strong reference from a `Weak` (`tryUpgrade`). Returns 1 on success (strong bumped).
// The atomic path is a CAS loop — a plain "if strong>0 then strong++" would race a concurrent last drop.
static inline int kama_ctrl_try_upgrade(kama_ctrl* c, int atomic) {
    if (atomic) {
        size_t s = KAMA__CTRL_LOAD(&c->kama_strong, __ATOMIC_RELAXED);
        while (s != 0) {
            if (KAMA__CTRL_CAS(&c->kama_strong, &s, s + 1, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                return 1;
            // s was reloaded with the current value; retry unless it hit 0
        }
        return 0;
    }
    if (kama_ctrl_alive(c)) { c->kama_strong += 1; return 1; }
    return 0;
}

#endif  // KAMA_CTRL_H
