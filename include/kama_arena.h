#ifndef KAMA_ARENA_H
#define KAMA_ARENA_H

// kama_arena.h — an `Arena`'s record (KR-493; SPEC *Allocators*, lib/std/collections/allocator.kama).
//
// An arena's bump offset, its count of the blocks it has handed out and not had back, and its generation live in a
// record apart from its buffer, and a record is never given back to the allocator: a dropped arena's record goes on
// this process's list with its generation moved on, and the next arena made takes it. So a `BumpAllocator` that
// outlived its arena still reads memory that is a record, and a generation that is not the one it was made with, and
// traps before it touches the offset. An arena moves freely with handles out, since the handles point at the record.
//
// The list is the process's, not a module `static`: a static is per isolate and may own nothing, so an isolate's records
// would be lost at its end, while a record must stay a record for as long as any handle can read it. The root and its
// lock are defined once by the emitter (emitRuntimeSlotDefinitions). The list is touched only at an arena's `make` and
// its drop, never at an allocation, so the lock is a test-and-set spin around two stores, as the reaper's is
// (kama_os.h). On one core with no threads (bare metal) interrupts are masked in its place, where kama_atomic.h knows
// how; wasm with no threads takes nothing. A fork's child resets the lock, since the thread that may have held it at
// the fork is not in the child.
//
// A record belongs to one live arena at a time, on that arena's thread, and passes between threads only through the
// lock. Only a stale handle reads it from elsewhere, and it reads the generation alone, so the generation is the one
// field read and written atomically.

#include <stddef.h>
#include <stdint.h>
#include "kama_atomic.h"      /* kama__atomic_mask on bare metal */
#include "kama_runtime.h"     /* kama_alloc */

#if defined(KAMA_TARGET_EMBEDDED) || (defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__))
  #define KAMA__ARENA_THREADS 0
#else
  #define KAMA__ARENA_THREADS 1
  #if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    #include <pthread.h>      /* pthread_atfork, pthread_once */
  #endif
#endif

// `offset` and `live` are kama `isize`s, which `BumpAllocator` reaches as `UnsafePtr<isize>` cells 0 and 1. The
// generation is 64 bits on every target and moves once per drop of an arena holding the record, so it does not come
// round. On the list, `offset` holds the next record.
typedef struct kama_arena_record { ptrdiff_t offset; ptrdiff_t live; int64_t generation; } kama_arena_record;

extern void* kama__arena_records;          // the records whose arena was dropped, linked through `offset`
extern unsigned char kama__arena_lock;

#if KAMA__ARENA_THREADS && !defined(_WIN32) && !defined(__EMSCRIPTEN__)
static inline void kama__arena_afterFork(void) { __atomic_clear(&kama__arena_lock, __ATOMIC_RELAXED); }
static inline void kama__arena_arm(void) { (void)pthread_atfork(NULL, NULL, kama__arena_afterFork); }
#endif

#if KAMA__ARENA_THREADS
typedef int kama__arena_held;
static inline kama__arena_held kama__arena_take_lock(void) {
    while (__atomic_test_and_set(&kama__arena_lock, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&kama__arena_lock, __ATOMIC_RELAXED)) { }
    return 0;
}
static inline void kama__arena_drop_lock(kama__arena_held h) { (void)h; __atomic_clear(&kama__arena_lock, __ATOMIC_RELEASE); }
static inline int64_t kama_arena_generation(void* r) {
    return __atomic_load_n(&((kama_arena_record*)r)->generation, __ATOMIC_RELAXED);
}
static inline void kama__arena_next_generation(kama_arena_record* r) {
    __atomic_store_n(&r->generation, r->generation + 1, __ATOMIC_RELAXED);
}
#else
#if defined(KAMA__ATOMIC_MASKS)
typedef unsigned long kama__arena_held;
static inline kama__arena_held kama__arena_take_lock(void) { return kama__atomic_mask(); }
static inline void kama__arena_drop_lock(kama__arena_held h) { kama__atomic_unmask(h); }
#else
typedef int kama__arena_held;
static inline kama__arena_held kama__arena_take_lock(void) { return 0; }
static inline void kama__arena_drop_lock(kama__arena_held h) { (void)h; }
#endif
static inline int64_t kama_arena_generation(void* r) { return ((kama_arena_record*)r)->generation; }
static inline void kama__arena_next_generation(kama_arena_record* r) { r->generation = r->generation + 1; }
#endif

// A record for a new arena: offset and count zero, the generation whatever the record's last arena left it at. NULL
// when the heap is exhausted.
static inline void* kama_arena_record_take(void) {
#if KAMA__ARENA_THREADS && !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    (void)pthread_once(&once, kama__arena_arm);
#endif
    kama__arena_held h = kama__arena_take_lock();
    kama_arena_record* r = (kama_arena_record*)kama__arena_records;
    if (r) kama__arena_records = (void*)r->offset;
    kama__arena_drop_lock(h);
    if (!r) {
        r = (kama_arena_record*)kama_alloc(sizeof *r, _Alignof(kama_arena_record));
        if (!r) return NULL;
        r->generation = 1;   // 0 is the generation of a handle no arena made (`BumpAllocator.make`)
    }
    r->offset = 0; r->live = 0;
    return r;
}

// A dropped arena's record: its generation moves on first, so every handle to it is stale from here, then it joins the
// list for the next arena.
static inline void kama_arena_record_give(void* p) {
    kama_arena_record* r = (kama_arena_record*)p;
    kama__arena_next_generation(r);
    kama__arena_held h = kama__arena_take_lock();
    r->offset = (ptrdiff_t)kama__arena_records;
    kama__arena_records = r;
    kama__arena_drop_lock(h);
}

#endif
