#ifndef KAMA_RUNTIME_H
#define KAMA_RUNTIME_H

// Minimal kama runtime. Dependency-light and WASM-safe: it leans only on the
// freestanding-friendly C headers so generated code compiles for native and
// for clang/emscripten wasm targets alike. Generated translation units include
// this first, then their own module header.

// ⚠️ The ONE feature-test macro this build asks for, and it has to be HERE — before the first standard
// header — because glibc's <features.h> latches its `__USE_*` set the first time it is read, and this
// file is the first include of every generated translation unit.
//
// Why at all: kama compiles its C with `-std=c11`, which sets `__STRICT_ANSI__`, and glibc then hides
// anything past ISO C. `clock_gettime` and `getaddrinfo` are both on the far side of that line, along with
// `struct addrinfo` — and a seam header cannot buy its way out by declaring the symbol itself, because
// that struct's member ORDER is not fixed by POSIX (glibc and musl put `ai_canonname` after `ai_addr`,
// macOS before). `_DEFAULT_SOURCE` asks for exactly the namespace this build had before `-std=c11`, so it
// widens what is visible and changes nothing that was.
//
// ⚠️ Asking LATER does not work, and the failure is instructive: setting the macro inside kama_os.h and
// clearing <features.h>'s include guard to force a recompute really does expose `getaddrinfo` — and
// breaks `WIFEXITED`, because <sys/wait.h> defines the `W*` macros only when <stdlib.h> has not already
// been read under a feature set that would have defined them, and <stdlib.h> HAD been, under the old one.
// Eighty fixtures. A feature set is a property of a translation unit, not of a header.
#if defined(__linux__) && !defined(_GNU_SOURCE) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif

// A platform port's hooks (KR-463 decision C; docs/targets.md *A platform's runtime hooks*). A target that names a
// `platformInclude` folder is built with it on `-I` and `-DKAMA_PLATFORM_HEADER`, and its `kama_platform.h` is read here,
// ahead of everything kama declares. It defines `KAMA_PLATFORM_<SEAM>` for each seam the platform replaces; kama then
// declares that seam's function instead of defining it, and the platform package's C defines it, with C linkage. Mbed
// TLS's `_ALT` macros and Godot's per-platform headers have the shape.
#if defined(KAMA_PLATFORM_HEADER)
#include <kama_platform.h>
#endif

#include <stdint.h>    // int32_t … (types only — no callable C functions)
#include <stdbool.h>   // bool       (type only)
#include <stddef.h>    // size_t, ptrdiff_t, NULL (types only) — ptrdiff_t IS kama's `isize`, so this is
                       // load-bearing for every length/index in the runtime, not just for NULL
#include <limits.h>    // CHAR_BIT   (freestanding header — C11 §4.6, so MCU-safe)

// The premises kama's scalar sizes rest on, checked by the C compiler for the ACTUAL target on every
// build. kama folds `sizeof` for fixed-width scalars (CEmitter::scalarByteSize) and hardcodes the same
// widths in two other places — `emitBitcast`'s union type-pun table and the kama_f32_bits/kama_f64_bits
// reinterprets below, which the binary serializer's wire format depends on. Those were silent
// assumptions; these three lines make them verified facts. kama accepts arbitrary triples and any `--cc`
// you hand it, so a per-build assert is the only thing that can police a wrong flag or a changed
// toolchain default — a curated target list cannot.
_Static_assert(CHAR_BIT == 8,       "kama: a byte must be 8 bits — scalar sizeof folding assumes it "
                                    "(ISO C fixes int32_t at 32 BITS; sizeof counts chars)");
_Static_assert(sizeof(float)  == 4, "kama: float32 maps to C float and must be 4 bytes");
_Static_assert(sizeof(double) == 8, "kama: float64 maps to C double and must be 8 bytes "
                                    "(avr-gcc defaults to -mdouble=32 — build that target with -mdouble=64)");

// A fatal path NEVER RETURNS, and the C compiler has to be told so — otherwise a kama function whose last
// statement is `panic(msg: …)` looks like it falls off the end, and clang's -Werror=return-type rejects it
// even though kama's own fall-off-the-end analysis (CEmitter::alwaysExits) correctly accepted it. The two
// analyses have to agree; this is what makes them.
#ifndef KAMA_NORETURN
#  if defined(__GNUC__) || defined(__clang__)
#    define KAMA_NORETURN __attribute__((noreturn))
#  elif defined(_MSC_VER)
#    define KAMA_NORETURN __declspec(noreturn)
#  else
#    define KAMA_NORETURN _Noreturn
#  endif
#endif

// A function whose FRAME IS LARGE must not be folded into its caller, and that is a correctness property
// here rather than a tuning knob. kama_os.h's Windows path wrappers each hold a ~64 KB wide-path buffer
// (kama__wpathbuf), and `std::fs::removeDirAll` / `createDirAll` RECURSE — once per directory level. Were
// such a buffer inlined into the recursing frame, a ~32-deep tree would exhaust a 2 MB stack inside
// `rm -rf`: at runtime, with no diagnostic. gcc declines the inline on its own (`--param
// large-stack-frame`, 256 bytes), but kama's C is built by gcc, clang and `zig cc` across several -O
// levels, and a stack-overflow property should not rest on anyone's default. Saying it costs one call per
// syscall — unmeasurable beside the syscall — and bounds peak stack at ONE such frame whatever the depth.
//
// It carries `unused` alongside the `noinline`, and not for tidiness. A function marked this way is
// `static` rather than `static inline`, because `noinline` on an `inline` function is a contradiction gcc
// reports (-Wattributes) — and a plain `static` that this TU never calls is -Wunused-function. kama's own
// builds pass neither flag, but these headers SHIP and are compiled by whoever includes them. Measured
// clean on gcc and clang at -Wall -Wextra, and still emitting a real call rather than an inlined body.
#ifndef KAMA_NOINLINE
#  if defined(__GNUC__) || defined(__clang__)
#    define KAMA_NOINLINE __attribute__((noinline, unused))
#  elif defined(_MSC_VER)
#    define KAMA_NOINLINE __declspec(noinline)
#  else
#    define KAMA_NOINLINE
#  endif
#endif

// A file-scope object a unit may define without referencing: an `@onPanic` program's disarm guards (KR-494) are defined in
// every unit, and only the unit holding the body reads one, so the rest would be -Wunused-variable under `-Wall`.
#ifndef KAMA_UNUSED
#  if defined(__GNUC__) || defined(__clang__)
#    define KAMA_UNUSED __attribute__((unused))
#  else
#    define KAMA_UNUSED
#  endif
#endif

// What the kernel wrote into a caller's memory where MemorySanitizer cannot see it: through a raw `syscall()`, since its
// interceptors model libc's wrappers and not the call beneath them, or in a completion an io_uring ring delivered. Left
// unmarked, those bytes read as never written, and MSan reports every reader: through 0.9.1344 each CPU count read its
// affinity mask that way, so every pool, `parallel_for` and job failed the MSan leg. Nothing outside an MSan build.
#if defined(__has_feature)
#  if __has_feature(memory_sanitizer)
#    include <sanitizer/msan_interface.h>
#    define KAMA__KERNEL_WROTE(p, n) __msan_unpoison((p), (size_t)(n))
#  endif
#endif
#ifndef KAMA__KERNEL_WROTE
#  define KAMA__KERNEL_WROTE(p, n) ((void)(p), (void)(n))
#endif

// `.as<T>()`'s identity fallback: does a boxed error's vtbl name the type `T`? A byte compare rather than
// `strcmp` because this header calls no libc (see the includes above). The pointer compare that precedes
// it is not enough on its own — a prelude enum's vtbl is `static` in the shared header, one copy per unit
// (CEmitter::emitAsDowncast).
static inline bool kama_type_name_eq(const char* a, const char* b) {
    if (!a) return false;
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}


// KAMA_EXPORT — the kama→host boundary decoration for an `expose fn`. It gives the
// (unmangled, bare-named) function stable C-ABI linkage a host can resolve: `dlsym`
// on a `--shared` native `.so`/`.dylib`/`.dll`, or `Module._name` on a wasm build.
// emscripten: KEEPALIVE marks it `used` + exports it (survives -Oz DCE). Native ELF/
// Mach-O: `visibility("default"), used` keeps it past --gc-sections/-dead_strip and
// -fvisibility=hidden (so ONLY exposed symbols leak from a shared lib). Windows: dllexport, from the DLL a `--shared`
// build links (the driver defines KAMA_OUTPUT_SHARED) and from nothing else. In an executable it gave the `.exe` an
// export table, and on the MSVC ABI `link.exe` wrote a `.lib` and `.exp` beside it; an ELF executable exports nothing
// without `-rdynamic`, and rustc's export nothing either.
#if defined(__EMSCRIPTEN__)
  #include <emscripten.h>
  #define KAMA_EXPORT EMSCRIPTEN_KEEPALIVE
#elif defined(_WIN32)
  #if defined(KAMA_OUTPUT_SHARED)
    #define KAMA_EXPORT __declspec(dllexport)
  #else
    #define KAMA_EXPORT
  #endif
#else
  #define KAMA_EXPORT __attribute__((visibility("default"), used))
#endif

// KAMA_C_KIND — the arithmetic CLASS of an expression's type, as an integer constant: 1 bool, 2 integer,
// 3 floating, 0 anything else (a pointer, a struct, an array). A `type extern value` binds a C header's
// struct, and the kama field list is a CLAIM about that header; the emitter checks each field with
// `sizeof` AND this class, so `int32` against a `short` or a `float` fails the build instead of truncating.
// Signedness is deliberately not a class: a C enum's compatible type is `int` or `unsigned int` by
// implementation, and `int32` is the one spelling a binding uses for it. The operand is never evaluated.
#define KAMA_C_KIND(x) _Generic((x), _Bool: 1, float: 3, double: 3, long double: 3,                  \
    char: 2, signed char: 2, short: 2, int: 2, long: 2, long long: 2,                                \
    unsigned char: 2, unsigned short: 2, unsigned int: 2, unsigned long: 2, unsigned long long: 2,   \
    default: 0)

// KAMA_ISOLATE_LOCAL — the per-isolate storage class for a module-level `static` (MCU campaign step 1).
// A module `static` is per-isolate BY CONSTRUCTION (concurrency spec, "three sharing seams"): it cannot be
// seen by another isolate, so it cannot race; cross-isolate sharing stays on the `Atomic<T>` seam.
//  - native   : `_Thread_local` → each isolate (pthread) gets its own const/zero-initialized copy. C11 does
//               the per-isolate init automatically — no synthesized startup hook, because the init is const.
//  - wasm      : `_Thread_local` too. kama's wasm isolates are emscripten pthreads (`-sPROXY_TO_PTHREAD
//               -pthread`) that SHARE one linear memory (SharedArrayBuffer), exactly like native pthreads
//               share an address space — so a plain `static` would be shared/racy; TLS makes it per-isolate.
//  - embedded  : empty → one core = one isolate; a plain C `static`, zero cost (set when `--target embedded` lands).
// ⚠️ A thread kama did NOT create (a C callback) is a fresh isolate too: it sees every static at its
// declared initialiser. The compiler checks that at compile time inside `@foreignEntry` regions — SPEC,
// "Foreign entry points" — so the state a callback needs travels through the pointer the C API hands it.
#if defined(KAMA_TARGET_EMBEDDED)
  #define KAMA_ISOLATE_LOCAL
#else
  #define KAMA_ISOLATE_LOCAL _Thread_local
#endif

// The runtime needs a few libc functions (malloc/free/memcpy/…) for collections,
// strings, and the bounds trap. It declares them at BLOCK scope inside these
// wrappers, NOT via <stdlib.h>/<string.h>/<stdio.h> — so those declarations stay
// invisible to user code. Consequence (and the point): EVERY C function a kama
// program calls must be brought in explicitly with `extern "<header.h>";`. The
// runtime's own dependencies never leak. (All raw memory access is confined here.)
// THE ALLOCATION FUNNEL. `kama_alloc`/`kama_free` are the ways a kama program's C obtains and releases heap
// memory, and `kama_realloc` resizes a block it holds; all three carry the block's LAYOUT — its size and its
// alignment — because that is what the prelude's `Allocator` contract promises (`allocate(bytes, align)` /
// `reallocate(pointer, bytes, newBytes, align)` / `deallocate(pointer, bytes, align)`), and the global allocator is
// one. A pool trusts the size it is given back; SIMD storage needs its alignment honoured.
//  - `align` is a power of two. Up to the fundamental alignment, plain `malloc` already provides it.
//  - Beyond it the block comes from the platform's aligned allocator, and must go back to ITS release: on
//    Windows `_aligned_malloc` pairs only with `_aligned_free` — which is why `kama_free` takes `align` too.
//    C11 `aligned_alloc` (POSIX, emscripten, newlib) wants a size that is a multiple of `align`.
// Two layers. The IMPLEMENTATION is where a block comes from: the platform allocator below, or — when the program
// declares `@globalAllocator` (SPEC *Global allocator*) — the declared pool, reached through two entries the entry
// TU defines over its one instance. The CHECK, when on, wraps whichever implementation is active, so the sanitizer
// leg proves a declared pool's layouts exactly as it proves the default's.
#if defined(KAMA_GLOBAL_ALLOCATOR)
extern void* kama__global_allocate(size_t n, size_t align);
extern void* kama__global_reallocate(void* p, size_t n, size_t newN, size_t align);
extern void  kama__global_deallocate(void* p, size_t n, size_t align);
static inline void* kama__impl_alloc(size_t n, size_t align) { return kama__global_allocate(n, align); }
static inline void* kama__impl_realloc(void* p, size_t n, size_t newN, size_t align) { return kama__global_reallocate(p, n, newN, align); }
static inline void  kama__impl_free(void* p, size_t n, size_t align) { kama__global_deallocate(p, n, align); }
#else
static inline void* kama__impl_alloc(size_t n, size_t align) {
    if (align <= _Alignof(max_align_t)) { extern void* malloc(size_t); return malloc(n); }
#if defined(_WIN32)
    extern void* _aligned_malloc(size_t, size_t); return _aligned_malloc(n, align);
#else
    extern void* aligned_alloc(size_t, size_t); return aligned_alloc(align, (n + align - 1) & ~(align - 1));
#endif
}
static inline void kama__impl_free(void* p, size_t n, size_t align) {
    (void)n;   // the default allocator keeps its own header; a replacement may not, which is why callers pass it
#if defined(_WIN32)
    if (align > _Alignof(max_align_t)) { extern void _aligned_free(void*); _aligned_free(p); return; }
#else
    (void)align;
#endif
    extern void free(void*); free(p);
}
// Resize keeping the first min(n, newN) bytes, moving the block if it must; NULL on exhaustion, with `p` untouched
// and still owned — C's `realloc` contract, which `Allocator.reallocate` restates. This is what makes a growing
// container cheap: glibc extends a block in place or REMAPS its pages to a new address, so nothing is copied and
// nothing is handed back to the kernel to be faulted in again. Growing by allocate + copy + free instead was the
// whole of a 5x gap to C and Rust on Linux (bench `bulk`): freed multi-megabyte blocks went back to the kernel and
// every round re-faulted them. C has no aligned `realloc` outside Windows, so an over-aligned block takes a fresh
// aligned block, the bytes, and the old one back.
static inline void* kama__impl_realloc(void* p, size_t n, size_t newN, size_t align) {
    if (align <= _Alignof(max_align_t)) { extern void* realloc(void*, size_t); return realloc(p, newN); }
#if defined(_WIN32)
    (void)n; extern void* _aligned_realloc(void*, size_t, size_t); return _aligned_realloc(p, newN, align);
#else
    void* q = kama__impl_alloc(newN, align);
    if (!q) return NULL;
    { extern void* memcpy(void*, const void*, size_t); memcpy(q, p, n < newN ? n : newN); }
    kama__impl_free(p, n, align);
    return q;
#endif
}
#endif
#if defined(KAMA_ALLOC_CHECK)
// THE PROOF THAT EVERY RELEASE TELLS THE TRUTH. The sanitizer leg (run_tests.sh, KAMA_SAN) compiles with this
// defined: each block carries the layout it was allocated with in a header just before it, and `kama_free`
// panics when the layout it is handed differs. So a green `./dev test san` means every free in the corpus —
// emitted, runtime, stdlib, OS seam — passed exactly the size and alignment its block was allocated with,
// which is what a replacement allocator trusting `deallocate(pointer, bytes, align)` relies on. The header's own
// block is released with the layout IT was allocated with, so a declared pool is held to the same promise.
static inline void kama__alloc_check_fail(size_t n, size_t align, size_t wantN, size_t wantAlign);   // below kama_panic
static inline size_t kama__alloc_check_pad(size_t align) {                  // header bytes, rounded to the block's alignment
    size_t a = align > _Alignof(max_align_t) ? align : _Alignof(max_align_t);
    return (2 * sizeof(size_t) + a - 1) & ~(a - 1);
}
static inline size_t kama__alloc_check_total(size_t n, size_t align) {      // the whole block, header included
    size_t a = align > _Alignof(max_align_t) ? align : _Alignof(max_align_t);
    return (kama__alloc_check_pad(align) + n + a - 1) & ~(a - 1);
}
static inline void* kama_alloc(size_t n, size_t align) {
    size_t a = align > _Alignof(max_align_t) ? align : _Alignof(max_align_t);
    size_t pad = kama__alloc_check_pad(align);
    char* raw = (char*)kama__impl_alloc(kama__alloc_check_total(n, align), a);
    if (!raw) return NULL;
    size_t* h = (size_t*)(void*)(raw + pad - 2 * sizeof(size_t));
    h[0] = n; h[1] = align;
    return raw + pad;
}
static inline void kama_free(void* p, size_t n, size_t align) {
    if (!p) return;
    size_t* h = (size_t*)(void*)((char*)p - 2 * sizeof(size_t));
    if (h[0] != n || h[1] != align) kama__alloc_check_fail(n, align, h[0], h[1]);
    size_t a = align > _Alignof(max_align_t) ? align : _Alignof(max_align_t);
    kama__impl_free((char*)p - kama__alloc_check_pad(align), kama__alloc_check_total(n, align), a);
}
// A resize is held to the same promise as a release — the layout it is handed must be the block's — and the header
// travels with the block: the implementation moves header and payload together, so only the new size is written.
static inline void* kama_realloc(void* p, size_t n, size_t newN, size_t align) {
    size_t* h = (size_t*)(void*)((char*)p - 2 * sizeof(size_t));
    if (h[0] != n || h[1] != align) kama__alloc_check_fail(n, align, h[0], h[1]);
    size_t a = align > _Alignof(max_align_t) ? align : _Alignof(max_align_t);
    size_t pad = kama__alloc_check_pad(align);
    char* raw = (char*)kama__impl_realloc((char*)p - pad, kama__alloc_check_total(n, align),
                                          kama__alloc_check_total(newN, align), a);
    if (!raw) return NULL;
    ((size_t*)(void*)(raw + pad - 2 * sizeof(size_t)))[0] = newN;
    return raw + pad;
}
#else
static inline void* kama_alloc(size_t n, size_t align) { return kama__impl_alloc(n, align); }
static inline void* kama_realloc(void* p, size_t n, size_t newN, size_t align) { return kama__impl_realloc(p, n, newN, align); }
static inline void  kama_free(void* p, size_t n, size_t align) { kama__impl_free(p, n, align); }
#endif
static inline void  kama_copy(void* d, const void* s, size_t n) { extern void* memcpy(void*, const void*, size_t); memcpy(d, s, n); }
// The overlapping twin: a container shifting its own elements (`insertAt`, `remove`) moves a range onto itself.
static inline void  kama_move(void* d, const void* s, size_t n) { extern void* memmove(void*, const void*, size_t); memmove(d, s, n); }
static inline void* kama_alloc_zeroed(size_t n, size_t align) {
    extern void* memset(void*, int, size_t);
    void* p = kama_alloc(n, align); if (p) memset(p, 0, n); return p;
}
static inline int   kama_cmp(const void* a, const void* b, size_t n) { extern int memcmp(const void*, const void*, size_t); return memcmp(a, b, n); }

// IEEE-754 bit reinterpretation (for the binary serializer's exact float encoding — a value cast would
// round, these preserve the bit pattern). memcpy is the portable, strict-aliasing-safe reinterpret.
static inline uint32_t kama_f32_bits(float v)        { uint32_t b; kama_copy(&b, &v, 4); return b; }
static inline float    kama_f32_from_bits(uint32_t b){ float v;    kama_copy(&v, &b, 4); return v; }
/* The place of the lowest set bit; x is not 0. */
static inline int32_t kama_ctz_u64(uint64_t x)       { return (int32_t)__builtin_ctzll(x); }
static inline uint64_t kama_f64_bits(double v)       { uint64_t b; kama_copy(&b, &v, 8); return b; }
static inline double   kama_f64_from_bits(uint64_t b){ double v;   kama_copy(&v, &b, 8); return v; }

// A call through a function pointer the no-heap analysis has PROVEN from a declaration — a contract or
// virtual member declared `@noheap` (every implementation is checked against it), a `@noheap fnptr`
// signature, or a destructor slot that cannot run anything allocating. It expands to its argument and
// changes no code: it exists so the call graph, which is read back out of this C, can tell a proven slot
// from an unproven one.
#define KAMA_NOHEAP_SLOT(f) (f)
// A call through a `@noparks fnptr` (KR-3 decision 5): every function bound to the signature was held to a job's rule
// where it was bound, so the job walk counts no blind call here. One marker for a signature that promises both, since
// two nested would put `))(` after the member, and the call graph reads a member call by the `)(` that follows it.
#define KAMA_NOPARKS_SLOT(f) (f)
#define KAMA_NOHEAP_NOPARKS_SLOT(f) (f)
// A call through slot `f` of a vtable of type `V` (KR-39) — a contract member, a virtual method, a destructor
// behind a handle. Also changes no code. The call graph reads every vtable INSTANCE this C defines (a
// `const V Impl__as_C = { .k_m = &Impl__m, … }`), so the slot is an edge to each function any instance of `V`
// installs there: the program's whole callee set, which is sound because nothing else can be in it (only a host
// that forges a vtable across `expose`, which kama cannot see). A member call with no marker resolves to the
// same slot across every vtable type, a superset; one no vtable has — a `fnptr` field — stays an allocation fact
// for the body containing it, the default that fails safe — see buildCallGraph.
#define KAMA_SLOT(V, f) (f)

// ---- Collections ----------------------------------------------------------
// Generic collections are monomorphized per element type from these templates.
// The kama surface stays pointer-free and safe. Indexing is bounds-checked.

// Per-element copy. A bitwise-copyable element (owns nothing) copies memberwise; a
// `Copyable` resource element deep-copies via its own `Elem__copy(&e)`. Given an element POINTER,
// both yield the copied element BY VALUE, so `NAME##__copy` assigns `r.kama_data[i] = ELEM_COPY(&src[i])`.
#define KAMA_ELEM_MEMBERWISE(e) (*(e))

// Owned<I> over a CONTRACT — a unique-owning fat pointer: the handle IS the contract
// fat pointer {obj, vtbl}, with `obj` the heap-owned CONCRETE object. Drop dispatches the concrete
// destructor through the vtable's `__dtor` slot (NULL for a non-destructible impl), then frees obj.
//
// ⚠️ ONLY THE STRUCT IS HERE. The drop and the handle ops for every contract smart pointer (and for
// BindableFunctionPtr) are written out by the COMPILER — CEmitter::emitIfaceHandleFuncs — because the
// no-heap call graph is read back out of the emitted C, and a macro body is not in it: the slot call and
// the free were invisible, so dropping a polymorphic box whose object frees passed a `@noheap` region
// (0.9.353). Put a body back in here and it stops being analysed. The `_TYPE` halves stay: a struct
// declaration calls nothing.
#define KAMA_OWNED_IFACE_TYPE(NAME, VTBL) typedef struct NAME { void* kama_obj; const VTBL* kama_vtbl; } NAME;

// Allocator-aware Owned<I> (M11d): the fat handle carries its own copy of the caller's allocator value
// `alloc` (a lightweight value handle over externally-owned state, e.g. an arena) + the concrete pointee's
// `objsize`, so the drop frees `obj` through THAT allocator instead of libc. Selected only for a stateful
// allocator; a default GlobalAllocator box keeps the plain layout above (byte-identical).
#define KAMA_OWNED_IFACE_ALLOC_TYPE(NAME, VTBL, ATYPE) \
    typedef struct NAME { void* kama_obj; const VTBL* kama_vtbl; ATYPE kama_alloc; size_t kama_objsize; } NAME;

// The one-block layout (KR-399). A box that keeps a header beside its object — a `Shared`'s counts; any box that
// `implements HeapHeader<H>` — draws ONE block, laid out [pad][H][object]: the header sits immediately before the
// object, so each is found from the other by a constant, and the object keeps its own alignment. `hsize` is
// sizeof(H), a multiple of H's alignment; `align` is the object's. There is a pad only when the object's alignment
// exceeds the header's size. Every `new` into such a box and every release of one goes through these, so the size
// and alignment a block is freed with are the ones it was drawn with (KAMA_ALLOC_CHECK holds that down).
static inline size_t kama_head_offset(size_t hsize, size_t align) { return (hsize + align - 1) & ~(align - 1); }
static inline size_t kama_head_bytes(size_t hsize, size_t n, size_t align) { return kama_head_offset(hsize, align) + n; }
static inline size_t kama_head_align(size_t halign, size_t align) { return halign > align ? halign : align; }
// The object's address in a block just drawn (a failed draw stays NULL), and the block's start from the object.
static inline void* kama_head_place(void* block, size_t hsize, size_t align) {
    return block ? (void*)((char*)block + kama_head_offset(hsize, align)) : (void*)0;
}
static inline void* kama_head_block(void* obj, size_t hsize, size_t align) { return (char*)obj - kama_head_offset(hsize, align); }

// The control block behind every shared handle (`Shared<I>`, and the library `Shared<T>`'s layout-compatible
// `Ctrl`): the header of the object's own block, so making a `Shared` is one allocation. A `Weak` that outlives the
// object keeps the whole block until it goes, as Rust's `Weak` and `make_shared` do. (The concrete `Owned<T>`/
// `Shared<T>`/`Weak<T>` are library types in lib/std/memory; only the CONTRACT handles below are the runtime's.)
typedef struct kama_ctrl { size_t kama_strong; size_t kama_weak; } kama_ctrl;
#include "kama_ctrl.h"   // M6.2: the strong/weak count ops (plain + atomic flavor) — needs kama_ctrl above
// Shared<I> over a CONTRACT — ref-counted fat pointer {obj, vtbl} + ctrl. Retain/release
// on the shared count; the last strong handle drops the concrete object via the vtable's `__dtor`.
#define KAMA_SHARED_IFACE_TYPE(NAME, VTBL) typedef struct NAME { void* kama_obj; const VTBL* kama_vtbl; kama_ctrl* kama_ctrl; } NAME;

// Allocator-aware Shared<I> (M11d): fat handle carries its own `alloc` value copy + pointee `objsize`.
// Both the pointee AND the ctrl block are drawn from `alloc` at the new-site, so the last strong drop frees
// both through it (cycle-safe order preserved: release AFTER the pointee dtor). A Weak that outlives the
// Shared frees the ctrl through its OWN equal `alloc` copy (all copies are equal — a value handle over
// externally-owned state). Default GlobalAllocator boxes keep the plain layout above (byte-identical).
#define KAMA_SHARED_IFACE_ALLOC_TYPE(NAME, VTBL, ATYPE) \
    typedef struct NAME { void* kama_obj; const VTBL* kama_vtbl; kama_ctrl* kama_ctrl; ATYPE kama_alloc; size_t kama_objsize; } NAME;

// Weak<I> over a CONTRACT — same fat layout as Shared<I>; counts `weak`, never touches
// the concrete object. `upgrade()` yields a live Shared<I> (obj/vtbl/ctrl) or an empty one.
#define KAMA_WEAK_IFACE_TYPE(NAME, VTBL) typedef struct NAME { void* kama_obj; const VTBL* kama_vtbl; kama_ctrl* kama_ctrl; } NAME;

// Allocator-aware Weak<I> (M11d): same fat layout as Shared + `alloc`/`objsize`; counts `weak`, never
// touches the concrete object. Frees the ctrl (through its own `alloc` copy) when BOTH counts reach 0.
// `__upgrade` MUST propagate `alloc`+`objsize` into the returned Shared so the upgraded strong handle frees
// through the right allocator (init `= {0}` so the empty/expired case leaves them zeroed) — emitted by the
// compiler beside the drop, see the Owned<I> note above.
#define KAMA_WEAK_IFACE_ALLOC_TYPE(NAME, VTBL, ATYPE) \
    typedef struct NAME { void* kama_obj; const VTBL* kama_vtbl; kama_ctrl* kama_ctrl; ATYPE kama_alloc; size_t kama_objsize; } NAME;

// BindableFunctionPtr<Sig> — a callable that optionally OWNS its bound
// receiver (RAII). Fully type-erased, so one definition serves every signature:
//   obj      — the bound receiver (NULL => a free function, no object)
//   ctrl     — refcount block, set only when the object was bound from a Shared<T>
//   fn       — the callable, stored type-erased; invoked as ret(void*,P…) when
//              obj!=NULL (a bound method, object passed first) else ret(P…) (free)
//   release  — gives the object back to the handle it was bound from: rebuilds that `Owned`/`Shared` from
//              (obj, ctrl) and runs its destructor, so the drop, the refcount, the allocator and the block
//              size are the owner's (NULL for a free function)
// Move-only (it may uniquely own the object). The drop, which calls through `release`, is emitted by the
// compiler (see the Owned<I> note).
#define KAMA_BINDABLE_TYPE(NAME)                                              \
typedef struct NAME { void* kama_obj; kama_ctrl* kama_ctrl;                  \
                      void (*kama_fn)(void); void (*kama_release)(void*, kama_ctrl*); } NAME;

// Raw byte write to a standard fd with NO <stdio.h> — the one place that spells the platform's
// write syscall. Everything below (bounds trap, panic, assert, print/log floor) goes through here.
// Not compiled on the freestanding path: every caller's KAMA_TARGET_EMBEDDED branch routes to the
// weak kama_panic_handler / kama_log_sink instead, because a bare-metal target has no fd.
//   - POSIX/emscripten spell it `write`; Windows (MSVC/UCRT/MinGW) spell it `_write`.
//   - macOS needs the __asm("_write") label: <unistd.h> declares write with __DARWIN_ALIAS_C, and a
//     later include of it (kama_isolate.h pulls <unistd.h> for sysconf) would otherwise be "cannot
//     apply asm label to function after its first use". Carrying the SAME label here makes that a
//     consistent redeclaration. (The Windows `_write` spelling does NOT substitute: macOS `write`
//     mangles to object symbol `_write`, so declaring `_write` in C would mangle to `__write`.)
#if !defined(KAMA_TARGET_EMBEDDED)
static inline long kama_raw_write(int fd, const void* bytes, size_t n) {
#if defined(_WIN32)
    extern int _write(int, const void*, unsigned int);
    return _write(fd, bytes, (unsigned int)n);
#elif defined(__APPLE__)
    extern long write(int, const void*, size_t) __asm("_write");
    long r = write(fd, bytes, n);
    if (r < 0 && (fd == 1 || fd == 2)) { extern void kama__stdio_write_failed(void); kama__stdio_write_failed(); }
    return r;
#else
    extern long write(int, const void*, size_t);
    long r = write(fd, bytes, n);
#if !defined(__EMSCRIPTEN__)
    if (r < 0 && (fd == 1 || fd == 2)) { extern void kama__stdio_write_failed(void); kama__stdio_write_failed(); }
#endif
    return r;
#endif
}
#endif

// Bounds-check trap: a clean panic (not undefined behavior) on out-of-range.
// Formats its own message and writes to stderr (fd 2) so it needs no <stdio.h>.
// `unsigned long long`, not `size_t`: the widest value these messages carry is a 64-bit one, and a
// `size_t` parameter would silently truncate it to 32 bits on wasm32 / thumbv6m. 20 digits is UINT64_MAX.
static inline void kama_u64_to_buf(char* buf, size_t* p, unsigned long long v) {
    char tmp[20]; int t = 0;
    if (v == 0) tmp[t++] = '0';
    while (v) { tmp[t++] = (char)('0' + (v % 10)); v /= 10; }
    while (t) buf[(*p)++] = tmp[--t];
}
// The signed twin. Negating LLONG_MIN would itself overflow, so the magnitude is taken in unsigned math.
static inline void kama_i64_to_buf(char* buf, size_t* p, long long v) {
    unsigned long long m;
    if (v < 0) { buf[(*p)++] = '-'; m = (unsigned long long)(-(v + 1)) + 1ULL; }
    else       { m = (unsigned long long)v; }
    kama_u64_to_buf(buf, p, m);
}
// ── Recoverable regions: `@onPanic(recover: <literal>)` (ROADMAP row 2) ─────────────────────────────
// A panic inside a region declared `@onPanic` does not terminate the process: the fault leaf (bounds,
// narrowing, arithmetic, division, shift, float cast, `panic`, `assert`, OOM) writes its message, then
// `kama_try_recover` longjmps to the region's prologue, which returns the literal the region named. The
// slot is PER THREAD (`KAMA_ISOLATE_LOCAL`), so a foreign audio thread's region never sees another
// isolate's; regions nest (each saves the previous slot). The process-level panic hook is NOT run for a
// recovered panic — the region's declared recovery IS the handling, and the hook keeps its contract of
// running only when the process is about to terminate.
//
// The compiler admits a region only when it is `@noheap` and no frame it reaches owns a destructible
// local, so the longjmp skips no destructor. `<setjmp.h>` is hosted-only (not in C11's freestanding
// list), so it is included — and KAMA_ONPANIC defined by the emitted C — only for a program that declares a
// region; every other program keeps this header dependency-light and the recovery path empty. ⚠️ Included
// HERE, after the feature-test block at the top of this file, never by the emitted C above it: read first, it
// latched glibc's strict set and hid kama_os.h's POSIX declarations.
// KR-211, Swift's exclusivity model. An access to the storage of an object a `Shared` may hold that lasts — a window
// for its extent, a call handed a field's interior for the call — links a node from its own frame into this thread's
// list, and every access checks the list first. A mutable `Shared` never crosses an isolate, so one thread's list sees
// every access to its value. A node holds the storage it protects, the part it HANDED OUT (the receiver, the argument,
// the alias's referent: an object inside it, working there, is this access's own work), and where it began.
typedef struct kama_access {
    const char* lo; size_t len;      // the storage held
    const char* hlo; size_t hlen;    // the part handed out
    const char* hcls;                // ...its class, when it is an object (see kama_access_scan), else NULL; "*": a `match`'s part
    const char* at;                  // "file:line" of the access, for a conflict's message
    int modify;                      // KAMA_ACC_*
    struct kama_access* next;
    const char* plo; const char* phi;   // the envelope before this access began, put back when it ends
} kama_access;
// What an access keeps out, and how it began. A `scope` child on another thread that may write what it was lent (KR-753)
// keeps out every read too, a plain one included, since it writes while the code beside it runs: LENT. What it was lent may
// be in a buffer an object this isolate's callers hold owns, and that object is not named here: FROM asks each of those that
// handed the place out (`hlo`, or any opened to write when it is a view, whose storage has no address here). What a child is
// lent stays held while its parent waits, where another fiber may run: CHILD. Every other access has ended by then.
// A call handed a place that owns nothing, a number, is held against nothing but that: no change frees it, and a child
// that writes it beside the callee races. PLAIN: only a lend asks (`modify` 2 to write what it lends, -2 to read it).
// A view a call may write through is read around freely, but not by a child it runs beside: VIEW. And a read a call holds
// beside a writable operand it cannot trace to an object (a window's name, a parameter) is kept out by any access that
// writes, a window's included: `modify` -3.
enum { KAMA_ACC_HOLDS = 1, KAMA_ACC_WRITES = 2, KAMA_ACC_LENT = 4, KAMA_ACC_FROM = 8, KAMA_ACC_CHILD = 16, KAMA_ACC_PLAIN = 32,
       KAMA_ACC_VIEW = 64 };
// The open accesses, and the bytes they span between them: a check outside that envelope — the common case inside a
// window, a write to some other object — is two compares, and only one inside it walks the list. Empty: lo = hi = 0.
typedef struct kama_access_state { kama_access* head; const char* lo; const char* hi; } kama_access_state;
extern KAMA_ISOLATE_LOCAL kama_access_state kama_accesses;   /* defined in the entry TU */
// What a place or a view a call hands back is in, past what its caller can name (KR-634, KR-714): `fn View<int32> all() {
// return this.h.items().viewMut(); }` hands back a view of a buffer in the object `this.h` holds. The callee writes the
// part of each such object here as it returns, after its own cleanup, and the caller takes them at the call, before
// anything else runs, so its window, its hold or its call's access begins on them. A part with no `at` is none. Defined in
// the entry TU, as long as the program's longest path needs, and only when some caller holds what a call hands back.
typedef struct kama_handed_part { const void* at; size_t len; } kama_handed_part;
extern KAMA_ISOLATE_LOCAL kama_handed_part kama_handed[];
// The locks this thread holds (KR-226, kama_locked.h). A lock window takes no other lock — the compiler's walk proves it
// for every call it can read — so an acquire while one is held came through C calling back into kama, and traps.
// `exclusive` counts the holds that may write their value: a panic while one is open is never recovered (KR-502 D6).
struct kama_lockgroup;
typedef struct kama_lock_state { int32_t held; struct kama_lockgroup* group; int32_t exclusive; } kama_lock_state;
extern KAMA_ISOLATE_LOCAL kama_lock_state kama_locks;   /* defined in the entry TU */

// What a panic handler is handed (KR-179): the message stderr shows — the text after `kama: ` and before the
// location — and the location when one is known (`kama_file` is "" and `kama_line` 0 when not). It lives on the
// panicking thread's stack and points into that thread's message buffer, so nothing allocates on the way to
// `abort()`, and two isolates panicking at once share nothing. kama names it `core::PanicInfo`.
typedef struct kama_panic_info { const char* kama_msg; size_t kama_len; const char* kama_file; int32_t kama_line; } kama_panic_info;
#if defined(KAMA_ONPANIC)
#include <setjmp.h>
// KR-502: a recovery runs the destructors of every frame it leaves. Each body a region reaches links one record onto
// this thread's chain at entry and unlinks it at every exit: `entries` holds, for each owner the body declares, its
// place while it is live and 0 before it is built and after it is dropped or moved, and `drop` (generated for that
// body, a typed call per entry) drops every live one, newest first. The chain is kama's own, one C shape on every
// target: the toolchain's unwinder runs no cleanup under native wasm EH, MSVC's C or bare metal.
typedef struct kama_frame { struct kama_frame* prev; void** entries; void (*drop)(void**); } kama_frame;
extern KAMA_ISOLATE_LOCAL kama_frame* kama_frame_top;   /* defined in the entry TU */
// A run of elements placed into raw storage nobody owns yet (`copyElements`): an entry that points at one drops `n` from `p`.
typedef struct kama_frame_range { void* p; ptrdiff_t n; } kama_frame_range;
// A `new`'s block before its object is built and adopted: freed whole on a recovery, through the allocator `a` it came
// from when there is one (KR-502; C++ frees the storage of a `new` whose constructor throws).
typedef struct kama_frame_block { void* p; void* a; } kama_frame_block;
// A recovery abandons every frame the region entered, and with them every access those frames began: `access` is the
// newest the region found, where the walk stops. `frames` is the chain as the region found it: its walk stops there.
typedef struct kama_recover { jmp_buf jb; struct kama_recover* prev; kama_access* access; kama_frame* frames; } kama_recover_t;
extern KAMA_ISOLATE_LOCAL kama_recover_t* kama_recover_top;   /* defined in the entry TU */
// KR-502 step 2: an isolate whose entry is `@onPanic` ends at a panic, and its handle keeps how. The entry's trampoline
// puts this mark in the recovery slot before it calls the entry, so the entry's own region is the one whose `prev` is
// the mark: that region, and no other, is the isolate's boundary. A region opened where recovery is off (a destructor's
// callee) finds the slot empty instead, so it is never taken for the boundary. The mark is never landed on: nothing
// between the trampoline's write and the entry's prologue can panic, and the trampoline clears it when the entry returns.
#define KAMA_RECOVER_BOUNDARY ((kama_recover_t*)1)
// KR-734: recovery is off, in a body that writes through cells in two steps or one C called, which its prologue marks so:
// a panic is no more recovered there than in a destructor, whose slot is empty, but a fiber of a landing isolate waiting
// there cannot end once the body returns, as a destructor's does (kama_sched.h's kama__park_ending). Never landed on.
// Where a region would have recovered it, the panic says why it did not (KR-763): the mark then carries the body's guard,
// whose text says so, and which a fiber's switch keeps with the slot. Inside no region there is nothing to say.
#define KAMA_RECOVER_DISARMED ((kama_recover_t*)2)
#if defined(KAMA_TARGET_EMBEDDED)
#define KAMA_DISARM_WHY(text) ""
#else
#define KAMA_DISARM_WHY(text) text
#endif
static inline int kama__is_disarmed(const kama_recover_t* r) {
#if defined(KAMA_TARGET_EMBEDDED)
    return r == KAMA_RECOVER_DISARMED;   // no mark carries a guard there, and a pointer may be aligned to one byte
#else
    return ((uintptr_t)r & 2) != 0;
#endif
}
static inline kama_recover_t* kama__disarm(const char* const* why) {
#if !defined(KAMA_TARGET_EMBEDDED)
    if ((uintptr_t)kama_recover_top > 2) return (kama_recover_t*)((uintptr_t)why | 2);
#else
    (void)why;
#endif
    return KAMA_RECOVER_DISARMED;
}
// What the boundary keeps, in the isolate's own record (kama_isolate.h): the message and the place, copied out of the
// panicking thread's buffer as the boundary lands, since that buffer is gone once it has. A fixed block, so recording a
// panic allocates nothing (the panic may be the heap's). It holds the longest message the fault leaf writes (its
// 1024-byte line less `kama: `) beside a file of up to 512 bytes, so a long message never costs the place. `seq` is 0
// while no panic has ended the isolate, and otherwise the order the panic was recorded in, process-wide, so a `scope`
// whose children panicked raises the first.
#define KAMA_PANIC_END_FILE 512
#define KAMA_PANIC_END_TEXT (1024 + KAMA_PANIC_END_FILE)
typedef struct kama_panic_end {
    uint64_t seq;
    int32_t  line;
    uint32_t msgLen;                  /* text[0..msgLen) is the message; the file follows it, NUL-terminated */
    char     text[KAMA_PANIC_END_TEXT];
} kama_panic_end;
extern KAMA_ISOLATE_LOCAL kama_panic_end* kama_isolate_end;   /* this isolate's record, a boundary's alone; in the entry TU */
extern uint64_t kama_panic_seq;                               /* the last `seq` handed out; defined in the entry TU */
// KR-502 step 2 item 3: on an isolate that runs fibers, its scheduler's landing (kama_sched.h), set when the scheduler is
// made. A panic its boundary recovers, on any fiber, calls it before a single drop runs: every other fiber of the isolate
// is woken to end where it waits (F1), so none runs on while the panicking fiber's drops wait (F3).
extern KAMA_ISOLATE_LOCAL void (*kama_isolate_land)(void);   /* defined in the entry TU */
// `n` bytes of `s`, less a character a cut left incomplete: the fault leaf's buffer stops at a byte count, and the
// record is read back as a `string`, which holds whole UTF-8 characters.
static inline size_t kama__utf8_whole(const char* s, size_t n) {
    size_t i = n, back = 0;
    while (i > 0 && back < 4 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) { --i; ++back; }   /* continuation bytes */
    if (i == 0) return n;
    const unsigned char lead = (unsigned char)s[i - 1];
    const size_t want = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : (lead & 0xF8) == 0xF0 ? 4 : 1;
    return back + 1 < want ? i - 1 : n;
}
static inline void kama__panic_record(kama_panic_end* e, const kama_panic_info* info) {
    size_t m = info ? info->kama_len : 0, f = 0;
    const char* file = info && info->kama_file ? info->kama_file : "";
    while (file[f]) ++f;
    if (f > KAMA_PANIC_END_FILE - 1) f = kama__utf8_whole(file, KAMA_PANIC_END_FILE - 1);
    if (m > KAMA_PANIC_END_TEXT - 1 - f) m = kama__utf8_whole(info->kama_msg, KAMA_PANIC_END_TEXT - 1 - f);
    else if (m) m = kama__utf8_whole(info->kama_msg, m);
    for (size_t i = 0; i < m; ++i) e->text[i] = info->kama_msg[i];
    for (size_t i = 0; i < f; ++i) e->text[m + i] = file[i];
    e->text[m + f] = 0;
    e->msgLen = (uint32_t)m;
    e->line = info ? info->kama_line : 0;
    e->seq = __atomic_add_fetch(&kama_panic_seq, 1, __ATOMIC_RELAXED);
}
// Leave every frame `r` did not find, newest first, dropping what each owns while its stack is still there, and land on
// `r` (the longjmp comes after). Recovery is off meanwhile: a panic in one of these drops ends the process (KR-502 D10),
// as one in any destructor does. Every access window the panic left is closed first, since a longjmp runs no `cleanup`:
// a drop may touch the storage such a window held, and may wait, which no fiber does with a window open. What a child on
// another thread was lent is the frame's to end, once its drop has joined that child (kama_access_children). On an isolate
// that runs fibers `access` may have ended meanwhile, or another fiber's children have begun theirs: a region that was
// inside an access of its own cannot have waited, so it is there to stop at, and otherwise every one that is no child's
// is this fiber's and newer.
static inline KAMA_NORETURN void kama__land(kama_recover_t* r) {
    kama_recover_top = 0;
    for (kama_access** p = &kama_accesses.head; *p && *p != r->access; )
        if ((*p)->modify & KAMA_ACC_CHILD) p = &(*p)->next; else *p = (*p)->next;
    for (kama_frame* f = kama_frame_top; f && f != r->frames; f = f->prev) {
        kama_frame_top = f->prev;   // a frame whose drops have begun is never walked again
        f->drop(f->entries);
    }
    kama_frame_top = r->frames;
    kama_recover_top = r->prev; longjmp(r->jb, 1);
}
// A panic while this thread holds a lock that may write its value is never recovered (KR-502 D6). The panic may have
// left that value half-written, and the value is shared: every isolate holding a handle reads it once the window
// closes, so no boundary short of the process discards it. Through 0.9.1129 a region called inside a window recovered
// there, the window closed normally, and another isolate read the half-written value. A shared window cannot write,
// so it does not count, as Rust poisons an RwLock only in write mode.
// `info` is what the panic said, which an isolate's boundary keeps; null where the runtime knows nothing to say (bare
// metal, which starts no isolate).
static inline void kama__recover(const kama_panic_info* info) {
    kama_recover_t* r = kama_recover_top;
    if (!r || r == KAMA_RECOVER_BOUNDARY) return;
    if (kama__is_disarmed(r)) {
#if !defined(KAMA_TARGET_EMBEDDED)
        if (r != KAMA_RECOVER_DISARMED) {
            const char* why = *(const char* const*)((uintptr_t)r & ~(uintptr_t)2);
            size_t n = 0;
            while (why[n]) ++n;
            (void)kama_raw_write(2, "kama: not recovered: ", 21);
            (void)kama_raw_write(2, why, n);
            (void)kama_raw_write(2, "\n", 1);
        }
#endif
        return;
    }
    if (kama_locks.exclusive > 0) {
#if !defined(KAMA_TARGET_EMBEDDED)
        static const char note[] = "kama: not recovered: this thread holds a lock whose value the panic may have left "
                                   "half-written\n";
        (void)kama_raw_write(2, note, sizeof note - 1);
#endif
        return;
    }
    // The isolate's boundary keeps what the panic said first, while the buffer it is in is alive. A fiber's own landing
    // (kama_fiber.h) is the boundary's on that fiber's stack: it records the same way, and so does whichever panics first.
    if (r->prev == KAMA_RECOVER_BOUNDARY && kama_isolate_end) {
        if (!kama_isolate_end->seq) kama__panic_record(kama_isolate_end, info);
        if (kama_isolate_land) kama_isolate_land();
    }
    // A panic in a mint of a `borrow` that takes several locks (an index out of bounds in `return this.shards[i].lock();`)
    // lands while the group is still collecting, when none of its locks is taken yet. Left set, the next lone `borrow` on
    // this thread would only record its cell, into the landed frame's group, and run its window unlocked (KR-226).
    kama_locks.group = 0;
    kama__land(r);
}
static inline void kama_try_recover(void) { kama__recover(0); }
// Would a panic raised now be recovered? Runtime code that holds a value nobody else does drops it before such a panic
// (KR-502), and only then: before a panic that ends the process, a destructor's effects would be seen.
static inline int kama_recovering(void) {
    return kama_recover_top && kama_recover_top != KAMA_RECOVER_BOUNDARY && !kama__is_disarmed(kama_recover_top)
        && kama_locks.exclusive <= 0;
}
// KR-502 step 2 item 3, F5: the end of a statement, in safe code, whose drop may have waited; the emitter writes it there
// behind a byte the call graph sets (emitLandCheck), so a statement that cannot wait carries nothing. A fiber whose wait
// in a destructor outlived its isolate's landing finishes the destructor and ends here, where every frame entry is set
// or cleared and every temporary dropped: its frames drop what they own and it lands, as at a wait (kama_sched.h's
// kama__park_leave). Not sooner: a destructor's return is no point a landing may start from. Recovery is off in a
// destructor and in what it calls, and the isolate records its panic before its landing wakes a fiber.
// Only on the fiber's own landing, or the boundary's for its root (the record whose `prev` is the boundary): a plain
// region's record above it (one a destructor called during the landing, recovery off below it) is no landing, and its
// region returns as it would. Nor while a lock that may write its value is held (D6): the fiber ends past the window.
static inline int kama__land_pending(void) {
    return kama_isolate_end && kama_isolate_end->seq && kama_recover_top && kama_recover_top != KAMA_RECOVER_BOUNDARY
        && !kama__is_disarmed(kama_recover_top) && kama_recover_top->prev == KAMA_RECOVER_BOUNDARY
        && kama_locks.exclusive <= 0;
}
static inline void kama_land_check(void) {
    if (kama__land_pending()) kama__land(kama_recover_top);
}
// The same at a held fiber's start, the statement that called its entry: an entry that returned after its isolate's
// landing began (a drop as it returned waited past it) ends there, as every fiber the landing reached before it returned
// does, with nothing to join. The value it returned is dropped, with recovery off as in any drop, and the fiber lands.
static inline void kama_land_returned(void* v, void (*drop)(void*)) {
    if (!kama__land_pending()) return;
    kama_recover_t* r = kama_recover_top;
    kama_recover_top = 0;
    if (drop) drop(v);
    kama__land(r);
}
#else
static inline void kama__recover(const kama_panic_info* info) { (void)info; }
static inline void kama_try_recover(void) { }
static inline int kama_recovering(void) { return 0; }
#endif

// The bounded appends every trap message is written with: a stack buffer of `cap` bytes, never overrun — an
// over-long message or path truncates. A number needs at most 20 digits and a sign.
static inline void kama_fail_puts(char* buf, size_t* p, size_t cap, const char* s) {
    while (s && *s && *p < cap) buf[(*p)++] = *s++;
}
static inline void kama_fail_putu(char* buf, size_t* p, size_t cap, unsigned long long v) {
    char t[24]; size_t n = 0; kama_u64_to_buf(t, &n, v);
    for (size_t i = 0; i < n && *p < cap; ++i) buf[(*p)++] = t[i];
}
static inline void kama_fail_puti(char* buf, size_t* p, size_t cap, long long v) {
    char t[24]; size_t n = 0; kama_i64_to_buf(t, &n, v);
    for (size_t i = 0; i < n && *p < cap; ++i) buf[(*p)++] = t[i];
}

#if defined(KAMA_TARGET_EMBEDDED)
// Freestanding trap policy (MCU campaign step 3). On a bare-metal target there is no fd 2 to write
// to and no `abort` under `-nostdlib`, so every fatal condition (bounds/slice/panic/OOM) funnels
// through one OVERRIDABLE weak hook. The default spins in a `__builtin_trap` loop (a debugger breaks
// here / the MCU resets); a firmware author provides a strong `kama_panic_handler` to blink an SOS,
// reset, or log over a peripheral. Weak symbols are supported by clang/gcc = the embedded toolchains.
// A board's `@panicHandler` (KR-341 R2) is reached through `kama__board_panic`, which the compiler defines beside the
// handler when a program declares one; a WEAK reference otherwise, whose address is null, so the default traps.
extern void kama__board_panic(void) __attribute__((weak));
__attribute__((weak)) KAMA_NORETURN void kama_panic_handler(void) {
    if (kama__board_panic) kama__board_panic();
    for (;;) __builtin_trap();
}
static inline KAMA_NORETURN void kama_bounds_fail(ptrdiff_t i, size_t len, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)i; (void)len;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}   // kama_panic_handler must not return; belt-and-suspenders if a user override does
}
static inline KAMA_NORETURN void kama_narrow_fail_s(long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)v; (void)lo; (void)hi;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_narrow_fail_u(unsigned long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)v; (void)lo; (void)hi;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_arith_fail(long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)v; (void)lo; (void)hi;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_simd_arith_fail(int lane, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)lane;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_sdiv_fail(const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_div_zero_fail(const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_shift_fail(long long n, int width, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)n; (void)width;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_fcast_fail(const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_cast_fail(const char* conv, const char* kama_f, int32_t kama_l) {
    (void)conv; (void)kama_f; (void)kama_l;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_wide_arith_fail(const char* op, int width, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)op; (void)width;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_utf8_split_fail(size_t off, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)off;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
static inline KAMA_NORETURN void kama_char_fail(long long v, const char* kama_f, int32_t kama_l) {
    (void)kama_f; (void)kama_l;
    (void)v;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
// Two elements of one container handed to one call, at least one written (kama_args_distinct, below): the one handler.
static inline KAMA_NORETURN void kama_args_alias_fail(const char* a, const char* b, const char* kama_f, int32_t kama_l) {
    (void)a; (void)b; (void)kama_f; (void)kama_l;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
// A `@disjoint` case built with two of its views overlapping (kama_views_disjoint, below): the one handler.
static inline KAMA_NORETURN void kama_views_overlap_fail(const char* variant, const char* a, const char* b,
                                                         const char* kama_f, int32_t kama_l) {
    (void)variant; (void)a; (void)b; (void)kama_f; (void)kama_l;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
// ...and with one view inside an element of the other (kama_view_holds, below).
static inline KAMA_NORETURN void kama_views_nested_fail(const char* variant, const char* a, const char* b,
                                                        const char* kama_f, int32_t kama_l) {
    (void)variant; (void)a; (void)b; (void)kama_f; (void)kama_l;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
}
// On embedded the fatal handler IS the weak `kama_panic_handler` symbol (firmware provides a strong
// override at link time), so a runtime setter doesn't apply — this stub lets the prelude `setPanicHandler`
// surface still compile on --target embedded (a no-op; use the weak-symbol mechanism instead).
static inline void kama_set_panic_handler(void (*h)(kama_panic_info*)) { (void)h; }
#else
// Hosted analogue of the embedded weak `kama_panic_handler`: a settable fatal handler for cleanup/exhibition
// (a shipped game/GUI with no terminal shows a dialog / flushes a save instead of a bare stderr `abort`).
// Contract (baked in): SET-ONCE (first registration wins — register at startup before spawning isolates,
// same rule as the argv stash, so the read-only slot is race-free); RE-ENTRANCY-GUARDED (a panic while
// already handling one skips the hook and hard-aborts — no infinite recursion); and the runtime ALWAYS
// TERMINATES after it (it is not a resume point — recovery is `Result`, or a declared `@onPanic` region,
// which recovers BEFORE the hook and never reaches it). Covers every hosted fatal path (bounds / panic /
// assert), matching the embedded "one hook for all fatal conditions" policy.
//
// EXTERNAL LINKAGE (single definition in the entry TU, emitted by the compiler — see `isEntry` in
// kama.cemit.cpp). This handler is PROCESS-GLOBAL by contract, not per-isolate, so it must be ONE object: a
// panic path is `static inline` and inlined into EVERY TU, and `setPanicHandler` writes the slot from the
// entry TU — a per-TU `static` slot would leave a panic that ORIGINATES in another TU (e.g. a bounds-check
// failure in stdlib/library code) reading its own empty copy and silently taking the default abort instead
// of the user's handler. The re-entrancy flag is likewise one global (a re-entrant panic from any TU during
// handling skips the hook). (Genuinely isolate-local state uses KAMA_ISOLATE_LOCAL, not plain `static`.)
extern void (*kama_panic_hook)(kama_panic_info*);
// ONE thread runs the hook. The first to panic CLAIMS it (an atomic exchange — it was a plain `int`, so two isolates
// panicking together both ran it, or the second's `abort()` ended the process while the first was still in its
// hook); any other thread that panics meanwhile WAITS, so the hook finishes and its own `abort()` ends the process.
// A panic raised INSIDE the hook is re-entrant: that thread already holds the claim, so it skips the hook and
// hard-aborts — told apart by `kama__panicking_here`, per thread, defined once in the entry TU.
extern int kama_in_panic_hook;
extern KAMA_ISOLATE_LOCAL int kama__panicking_here;
static inline void kama_set_panic_handler(void (*h)(kama_panic_info*)) { if (!kama_panic_hook) kama_panic_hook = h; }
#if defined(KAMA_TEST_PROGRAM)
extern void kama__test_panicked(const kama_panic_info*);   // `kama test`'s program says which panic ended it (kama_test.h)
#endif
static inline void kama_run_panic_hook(kama_panic_info* info) {
    kama__recover(info);   /* an armed `@onPanic` region recovers here and never reaches the hook */
#if defined(KAMA_TEST_PROGRAM)
    kama__test_panicked(info);
#endif
    if (!kama_panic_hook || kama__panicking_here) return;
    kama__panicking_here = 1;
    if (__atomic_exchange_n(&kama_in_panic_hook, 1, __ATOMIC_ACQ_REL)) {
        for (;;) { __atomic_signal_fence(__ATOMIC_SEQ_CST); }   /* another thread reports; its abort() ends us */
    }
    kama_panic_hook(info);
}
// THE failure path. `buf[0..p)` holds the line stderr shows, whose message starts at `msg` (after a `kama: `
// prefix, when there is one). The location, when `file` names one, goes after it — ` (main.kama:7)` — then the
// line is written to fd 2, the hook is handed the message and the location, and the process aborts. An empty `file`
// is a site built with `release.locations: false` (KR-548): the message stands alone, and the hook gets `""` and 0.
static inline KAMA_NORETURN void kama__fail(char* buf, size_t cap, size_t msg, size_t p, const char* file,
                                            int32_t line) {
    extern void abort(void);
    kama_panic_info info;
    const int located = file && *file;
    info.kama_msg = buf + msg; info.kama_len = p - msg;
    info.kama_file = located ? file : ""; info.kama_line = located ? line : 0;
    if (located) {
        kama_fail_puts(buf, &p, cap - 1, " (");
        kama_fail_puts(buf, &p, cap - 1, file);
        kama_fail_puts(buf, &p, cap - 1, ":");
        kama_fail_putu(buf, &p, cap - 1, (unsigned long long)(line < 0 ? 0 : line));
        kama_fail_puts(buf, &p, cap - 1, ")");
    }
    buf[p++] = '\n';   /* `cap - 1` above keeps room for it */
    (void)kama_raw_write(2, buf, p);
#if defined(__ANDROID__)
    /* ...and to bionic, whose crash report (and logcat's) carries it: an app the launcher starts has no stderr of its
       own, and the thread copying it to logcat may not run again before the abort (kama_android_app.h). */
    { extern void android_set_abort_message(const char*); buf[p - 1] = 0; android_set_abort_message(buf); }   /* over the '\n' */
#endif
    kama_run_panic_hook(&info);
    abort();
}
#define KAMA__FAIL_BUF char buf[1024]; size_t p = 0; const size_t cap = sizeof buf - 1; \
                       kama_fail_puts(buf, &p, cap, "kama: ")
#if defined(KAMA_ONPANIC)
// KR-502 D5: a panic that ended an isolate, raised again in the thread that joins it. It carries the child's message and
// place as they were (S4), so the joiner's own boundary keeps the original fault and the process's hook is handed it;
// stderr's line adds `how` the join raised it and, when there is one, where (` at file:line`): an empty `file` is a join
// built with `release.locations: false` (KR-548), as it is to `kama__fail`. The child's own line was written where it
// happened. `e` is the caller's copy, alive while the hook runs.
static inline KAMA_NORETURN void kama__raise_again(const kama_panic_end* e, const char* how, const char* file, int32_t line) {
    extern void abort(void);
    char buf[KAMA_PANIC_END_TEXT + 256]; size_t p = 0; const size_t cap = sizeof buf - 1;
    const char* efile = e->text + e->msgLen;
    kama_fail_puts(buf, &p, cap, "kama: ");
    for (uint32_t i = 0; i < e->msgLen && p < cap; ++i) buf[p++] = e->text[i];
    if (*efile) {
        kama_fail_puts(buf, &p, cap, " (");
        kama_fail_puts(buf, &p, cap, efile);
        kama_fail_puts(buf, &p, cap, ":");
        kama_fail_putu(buf, &p, cap, (unsigned long long)(e->line < 0 ? 0 : e->line));
        kama_fail_puts(buf, &p, cap, ")");
    }
    kama_fail_puts(buf, &p, cap, how);
    if (file && *file) {
        kama_fail_puts(buf, &p, cap, " at ");
        kama_fail_puts(buf, &p, cap, file);
        kama_fail_puts(buf, &p, cap, ":");
        kama_fail_putu(buf, &p, cap, (unsigned long long)(line < 0 ? 0 : line));
    }
    buf[p++] = '\n';   /* `cap` keeps room for it */
    (void)kama_raw_write(2, buf, p);
#if defined(__ANDROID__)
    { extern void android_set_abort_message(const char*); buf[p - 1] = 0; android_set_abort_message(buf); }
#endif
    kama_panic_info info;
    info.kama_msg = e->text; info.kama_len = e->msgLen; info.kama_file = efile; info.kama_line = e->line;
    kama_run_panic_hook(&info);
    abort();
}
// KR-502's frame check (hosted only, where `abort` is declared) (`KAMA_CHECK_FRAMES=1` at build time): every body keeps a frame, linked only where it
// would be without the check, and each one's entries are checked against the drops the program makes, so the corpus's normal paths prove the list
// a recovery walks.
// A drop or move of an owner whose entry was never set would leak on a recovery; an entry still set at an exit would
// be dropped a second time.
static inline void kama__frame_fault(const char* body, unsigned i, const char* what) {
    char buf[512]; size_t p = 0;
    kama_fail_puts(buf, &p, sizeof buf, "kama: frame check: `");
    kama_fail_puts(buf, &p, sizeof buf, body);
    kama_fail_puts(buf, &p, sizeof buf, "` entry ");
    kama_fail_putu(buf, &p, sizeof buf, i);
    kama_fail_puts(buf, &p, sizeof buf, what);
    kama_fail_puts(buf, &p, sizeof buf, "\n");
    (void)kama_raw_write(2, buf, p);
    abort();
}
static inline int kama__frame_moved(void** e, const char* body, unsigned i) {
    if (!*e) kama__frame_fault(body, i, " was not set at a move (a missed set)");
    *e = 0;
    return 0;
}
static inline void kama__frame_exit(void** e, unsigned n, const char* body) {
    for (unsigned i = 0; i < n; ++i) if (e[i]) kama__frame_fault(body, i, " is still set at an exit (a missed clear)");
}
#endif
static inline KAMA_NORETURN void kama_bounds_fail(ptrdiff_t i, size_t len, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "index ");                     kama_fail_puti(buf, &p, cap, (long long)i);
    kama_fail_puts(buf, &p, cap, " is out of bounds for length "); kama_fail_putu(buf, &p, cap, len);
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// Two elements of one container handed to one call, at least one of them writable, whose indices the compiler could
// not tell apart (`f(a: ref xs[i], b: ref xs[j])`): the call traps when they name the same storage, as `xs[i]` traps
// out of range, rather than hand the callee two borrows of one element. Compared by address range, so an element
// beside a field of the same element (`rows[i]`, `rows[j].pos`) is caught too.
static inline KAMA_NORETURN void kama_args_alias_fail(const char* a, const char* b, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, a);  kama_fail_puts(buf, &p, cap, " and ");  kama_fail_puts(buf, &p, cap, b);
    kama_fail_puts(buf, &p, cap, " name the same element in one call, and the callee may write one of them");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A case of a `@disjoint` enum built with two of its views overlapping (KR-459): the line that builds it traps, as an
// index out of range does, rather than hand two children one buffer.
static inline KAMA_NORETURN void kama_views_overlap_fail(const char* variant, const char* a, const char* b,
                                                         const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "`");                 kama_fail_puts(buf, &p, cap, variant);
    kama_fail_puts(buf, &p, cap, "` built with `");    kama_fail_puts(buf, &p, cap, a);
    kama_fail_puts(buf, &p, cap, "` and `");           kama_fail_puts(buf, &p, cap, b);
    kama_fail_puts(buf, &p, cap, "` overlapping");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// ...and with one view inside an element of the other (KR-705): `all: s1.rows.viewMut()` beside `one:
// s2.rows[0].viewMut()`, `s2` a second handle to `s1`'s object, would let a write through `all` free what `one` views.
// Their byte ranges never overlap, so the container `one` views is tested against `all`'s bytes instead.
static inline KAMA_NORETURN void kama_views_nested_fail(const char* variant, const char* a, const char* b,
                                                        const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "`");                 kama_fail_puts(buf, &p, cap, variant);
    kama_fail_puts(buf, &p, cap, "` built with `");    kama_fail_puts(buf, &p, cap, b);
    kama_fail_puts(buf, &p, cap, "` viewing storage an element of `"); kama_fail_puts(buf, &p, cap, a);
    kama_fail_puts(buf, &p, cap, "` holds");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A `cast<T>` whose runtime value does not FIT `T`. Distinct from kama_bounds_fail: nothing is indexed,
// so the message names the value and the range it missed. Same clean abort, same overridable hook.
static inline KAMA_NORETURN void kama_narrow_fail_s(long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "value ");                         kama_fail_puti(buf, &p, cap, v);
    kama_fail_puts(buf, &p, cap, " does not fit the target range ["); kama_fail_puti(buf, &p, cap, lo);
    kama_fail_puts(buf, &p, cap, ", ");                             kama_fail_putu(buf, &p, cap, hi);
    kama_fail_puts(buf, &p, cap, "]");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// The unsigned-source twin: the value cannot be printed as signed (it may exceed LLONG_MAX), while the
// target's floor still can be. Splitting the two is what keeps both ends of the message exact.
static inline KAMA_NORETURN void kama_narrow_fail_u(unsigned long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "value ");                         kama_fail_putu(buf, &p, cap, v);
    kama_fail_puts(buf, &p, cap, " does not fit the target range ["); kama_fail_puti(buf, &p, cap, lo);
    kama_fail_puts(buf, &p, cap, ", ");                             kama_fail_putu(buf, &p, cap, hi);
    kama_fail_puts(buf, &p, cap, "]");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A sub-`int` SIGNED arithmetic result outside its own type's range. Distinct from kama_narrow_fail_s:
// a narrowing `cast<int8>(300)` is a conversion the author WROTE, while this is an arithmetic result the
// author did not — so the message names the operation, not a target.
static inline KAMA_NORETURN void kama_arith_fail(long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "arithmetic overflow -- the result "); kama_fail_puti(buf, &p, cap, v);
    kama_fail_puts(buf, &p, cap, " does not fit the operand type [");   kama_fail_puti(buf, &p, cap, lo);
    kama_fail_puts(buf, &p, cap, ", ");                                kama_fail_putu(buf, &p, cap, hi);
    kama_fail_puts(buf, &p, cap, "]");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A signed integer LANE that overflowed. Named separately from kama_arith_fail because the lane index is
// the thing a reader needs — the other lanes are fine, and "which one" is not otherwise recoverable.
static inline KAMA_NORETURN void kama_simd_arith_fail(int lane, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "arithmetic overflow in Simd lane "); kama_fail_puti(buf, &p, cap, (long long)lane);
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// `TYPE_MIN / -1`. Named separately because it can report no value: the result is `-TYPE_MIN`, the one
// number the type cannot hold, and at 64 bits no wider signed type can hold it either.
static inline KAMA_NORETURN void kama_sdiv_fail(const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "arithmetic overflow -- TYPE_MIN / -1 has no representable result");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// The three faults that used to be `-fsanitize-trap` — a bare `ud2` that printed nothing, ran no hook and
// could not be recovered from. Each is now kama's own check (KAMA_DIV/KAMA_MOD/KAMA_SHL/KAMA_SHR and
// kama_f2i_chk below), so every fault a kama program can raise takes ONE path: a message, the panic hook,
// and — inside an `@onPanic` region — recovery. It is also what lets the driver pass no `-fsanitize` at
// all, which is what emscripten's Wasm Workers (an AudioWorklet) required.
static inline KAMA_NORETURN void kama_div_zero_fail(const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "division by zero");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
static inline KAMA_NORETURN void kama_shift_fail(long long n, int width, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "shift by ");        kama_fail_puti(buf, &p, cap, n);
    kama_fail_puts(buf, &p, cap, " is outside the "); kama_fail_puti(buf, &p, cap, (long long)width);
    kama_fail_puts(buf, &p, cap, "-bit width");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
static inline KAMA_NORETURN void kama_fcast_fail(const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "float -> int conversion is out of range (or NaN)");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A conversion through a `Castable` type's member (KR-504) whose member answered `None`: `conv` is the conversion
// as written, `cast<Fixed>(…)`, since the value is a type the runtime cannot print.
static inline KAMA_NORETURN void kama_cast_fail(const char* conv, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, conv);
    kama_fail_puts(buf, &p, cap, " is out of range (or NaN)");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A signed `+ - *` or negation that overflowed a 32/64-bit type (debug tier). Like kama_sdiv_fail it can
// report no result — the result is the one number the type cannot hold — so it names the operation.
static inline KAMA_NORETURN void kama_wide_arith_fail(const char* op, int width, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "arithmetic overflow -- int"); kama_fail_puti(buf, &p, cap, (long long)width);
    kama_fail_puts(buf, &p, cap, " "); kama_fail_puts(buf, &p, cap, op);
    kama_fail_puts(buf, &p, cap, " overflowed");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A byte offset that lands INSIDE a UTF-8 character. Distinct from kama_bounds_fail: the offset is in
// range, so "out of bounds" would name the wrong problem.
static inline KAMA_NORETURN void kama_utf8_split_fail(size_t off, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "byte offset "); kama_fail_putu(buf, &p, cap, off);
    kama_fail_puts(buf, &p, cap, " splits a UTF-8 character");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
// A surrogate passed to `cast<char>` (KR-441): inside `char`'s range, and no Unicode scalar value.
static inline KAMA_NORETURN void kama_char_fail(long long v, const char* kama_f, int32_t kama_l) {
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "value "); kama_fail_puti(buf, &p, cap, v);
    kama_fail_puts(buf, &p, cap, " is a surrogate (55296 to 57343), not a Unicode scalar value a `char` holds");
    kama__fail(buf, sizeof buf, 6, p, kama_f, kama_l);
}
#endif

// The comparisons a call runs over what it is handed, on every target: only how a failure is reported differs, and
// each branch above defines that. Through 0.9.1098 this one was the hosted branch's alone, so a call handing two
// elements of one container to a bare-metal build named a function the freestanding runtime never declared.
static inline void kama_args_distinct(const void* a, size_t na, const void* b, size_t nb, const char* an,
                                      const char* bn, const char* kama_f, int32_t kama_l) {
    const uintptr_t pa = (uintptr_t)a, pb = (uintptr_t)b;
    if (pa < pb + nb && pb < pa + na) kama_args_alias_fail(an, bn, kama_f, kama_l);
}
// Two views of a `@disjoint` case, compared as it is built (KR-459), by byte range: an empty view covers nothing, so it
// overlaps nothing, wherever it points.
static inline void kama_views_disjoint(const void* a, size_t na, const void* b, size_t nb, const char* variant,
                                       const char* an, const char* bn, const char* kama_f, int32_t kama_l) {
    const uintptr_t pa = (uintptr_t)a, pb = (uintptr_t)b;
    if (na && nb && pa < pb + nb && pb < pa + na) kama_views_overlap_fail(variant, an, bn, kama_f, kama_l);
}
static inline void kama_view_holds(const void* lo, size_t n, const void* at, const char* variant, const char* an,
                                   const char* bn, const char* kama_f, int32_t kama_l) {
    const uintptr_t p = (uintptr_t)lo, q = (uintptr_t)at;
    if (n && q >= p && q - p < n) kama_views_nested_fail(variant, an, bn, kama_f, kama_l);
}

// A NARROWING CAST TRAPS. `cast<T>(x)` preserves the VALUE, so a runtime value that does not fit `T` is
// not a conversion but a different number — the same reasoning that already rejects the constant
// `cast<int8>(300)` at compile time, and the same policy C's out-of-range float->int conversion already
// gets (`-fsanitize-trap=float-cast-overflow`, every build). The escapes are `truncate<T>(x)` (keep the
// low bits) and `try cast<T>(x)` (`Optional<T>`), which emit no check.
//
// TWO checkers, not one per target: the target's bounds arrive as ARGUMENTS the way `kama_bounds_fail`
// takes a length, so the range table stays in the compiler (`cNumRangeText`) and is stated once. They
// split on the SOURCE's signedness, which is what a single checker cannot do: a `uint64_t` above
// LLONG_MAX cannot be examined as `long long`, and a negative source cannot be examined as unsigned.
//
// `lo`/`hi` are compile-time constants at every call site, so the comparison that cannot fail folds away
// -- an `int32 -> int64` widening costs nothing and a `uint64 -> int32` narrowing costs one branch. That
// is why there is no hand-written one-sided variant: `-O2` already emits it.
static inline long long kama_narrow_chk_s(long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    if (v < lo) kama_narrow_fail_s(v, lo, hi, kama_f, kama_l);
    if (v >= 0 && (unsigned long long)v > hi) kama_narrow_fail_s(v, lo, hi, kama_f, kama_l);
    return v;
}
// No `lo` test: every numeric target in the language has a floor of 0 or below, so an unsigned source is
// never under it. `lo` is still carried, for the message.
static inline unsigned long long kama_narrow_chk_u(unsigned long long v, long long lo, unsigned long long hi,
                                                   const char* kama_f, int32_t kama_l) {
    if (v > hi) kama_narrow_fail_u(v, lo, hi, kama_f, kama_l);
    return v;
}
// A `char` is a Unicode scalar value (KR-441): 0 to U+10FFFF, less the surrogates U+D800 to U+DFFF. Its range half is
// the check above, with U+10FFFF as the top; this is the gap, tested on a value already inside that range. Its fail
// function is defined twice above, hosted and bare metal, as every fail function is.
static inline uint32_t kama_char_chk(long long v, const char* kama_f, int32_t kama_l) {
    if (v >= 0xD800 && v <= 0xDFFF) kama_char_fail(v, kama_f, kama_l);
    return (uint32_t)v;
}

// -- sub-`int` SIGNED arithmetic overflow -------------------------------------------------------------
//
// `int32`/`int64` get their overflow trap from `-fsanitize=signed-integer-overflow`. `int8`/`int16` do
// NOT, and not because the flag is missing: C promotes both operands to `int`, so `100 + 100` is
// computed as 200 where nothing overflows, and the narrowing back to `int8` is a *conversion*, which
// that check does not watch. The value silently became -56 while `int32 MAX + 1` trapped, and SPEC
// documented the split as a ⚠️ rather than the rule being wrong. It is the rule being wrong: 200 is not
// representable in the type kama says the expression has.
//
// The message says OVERFLOW rather than reusing `kama_narrow_fail_s`'s "does not fit": a narrowing
// `cast<int8>(300)` is a conversion the author asked for, while this is an arithmetic result the author
// did not. Same clean abort, same overridable hook.
static inline long long kama_arith_chk(long long v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
    if (v < lo) kama_arith_fail(v, lo, hi, kama_f, kama_l);
    if (v >= 0 && (unsigned long long)v > hi) kama_arith_fail(v, lo, hi, kama_f, kama_l);
    return v;
}
// -- TYPE_MIN / -1, the one signed overflow that is NOT `-fwrapv`'s to define ------------------------
//
// `-fwrapv` defines signed `+ - *` as two's-complement wrapping, and that is the whole of what it
// promises — division is not on its list, and `INT32_MIN / -1` stays undefined under it. On aarch64 the
// hardware quietly yields `INT32_MIN`; on x86 the same expression raises SIGFPE. SPEC says it traps in
// EVERY build, so it is checked here rather than left to a flag.
//
// This is why the driver was passing `-fsanitize=signed-integer-overflow` in RELEASE as well as debug —
// that one case was the only thing it was buying there. ⚠️ The price was much larger than the purchase:
// Apple clang 21 does not let `-fwrapv` suppress the sanitizer (Ubuntu clang 18.1.3 and gcc 13.3 do), so
// a macOS release build carried `adds; b.vs; brk` on every signed add and `smull; cmp; b.ne; brk` on
// every multiply — a compare and a branch on arithmetic that kama promises is at C parity. Checking the
// one case explicitly costs one predictable branch per signed DIVISION (already a 20-40 cycle
// instruction) and lets the release tier drop the sanitizer entirely.
//
// The test is on the OPERANDS, not the result: `INT64_MIN / -1` overflows the very `long long` a
// result-based check would have to compute it in. Divide-by-zero is the OTHER fault a division can raise,
// and the same helpers check it, in every build (it was `-fsanitize-trap` until 0.9.160).
// ⚠️ It reports NO value, and that is forced rather than lazy: the result of `TYPE_MIN / -1` is
// `-TYPE_MIN`, which is exactly the one number the type cannot hold — and at 64 bits it cannot be held
// by `long long` either, so there is no width to pass it in. The first version of this macro computed
// the bounds inline and made clang warn "overflow in expression" on its own definition, in every
// program. The message names the operation instead, which is the whole of what a reader needs.
// Division and remainder with no undefined behaviour, in EVERY build. Two faults: a zero divisor, and
// `TYPE_MIN / -1` (the one signed division that overflows; `TYPE_MIN % -1` is 0 by kama's rule, where C
// traps computing it). One predictable branch each on an instruction that already costs 20-40 cycles,
// then a cold noreturn leaf. `KAMA_DIV`/`KAMA_MOD` dispatch on the PROMOTED operand type — `_Generic`
// reads the type of `(a) / (b)` and never evaluates it — so a sub-`int` operand takes the `int` helper
// exactly as C promotes it, and the associations are C's builtin types, never the <stdint.h> typedefs
// (`long` and `unsigned long` are what `int64_t`/`size_t` spell on Linux). Float division is IEEE, takes
// no check, and keeps its own type. No `default:` on purpose: a type nobody listed is a compile error
// here, not a silently unchecked division.
#define KAMA_DIV_CHK(NAME, T, TMIN, SIGNED)                                     \
static inline T NAME(T a, T b, const char* kama_f, int32_t kama_l) {           \
    if (b == 0) kama_div_zero_fail(kama_f, kama_l);                             \
    if ((SIGNED) && b == (T)-1 && a == (TMIN)) kama_sdiv_fail(kama_f, kama_l);  \
    return a / b;                                                               \
}
#define KAMA_MOD_CHK(NAME, T, SIGNED)                                           \
static inline T NAME(T a, T b, const char* kama_f, int32_t kama_l) {           \
    if (b == 0) kama_div_zero_fail(kama_f, kama_l);                             \
    if ((SIGNED) && b == (T)-1) return 0;                                       \
    return a % b;                                                               \
}
KAMA_DIV_CHK(kama_div_i32, int32_t,  INT32_MIN, 1)
KAMA_DIV_CHK(kama_div_i64, int64_t,  INT64_MIN, 1)
KAMA_DIV_CHK(kama_div_u32, uint32_t, 0,         0)
KAMA_DIV_CHK(kama_div_u64, uint64_t, 0,         0)
KAMA_MOD_CHK(kama_mod_i32, int32_t,  1)
KAMA_MOD_CHK(kama_mod_i64, int64_t,  1)
KAMA_MOD_CHK(kama_mod_u32, uint32_t, 0)
KAMA_MOD_CHK(kama_mod_u64, uint64_t, 0)
static inline float  kama_div_f32(float a, float b, const char* kama_f, int32_t kama_l)   { (void)kama_f; (void)kama_l; return a / b; }
static inline double kama_div_f64(double a, double b, const char* kama_f, int32_t kama_l) { (void)kama_f; (void)kama_l; return a / b; }
#define KAMA_DIV(a, b, F, L) _Generic((a) / (b),                                      \
    int: kama_div_i32, long: kama_div_i64, long long: kama_div_i64,             \
    unsigned int: kama_div_u32, unsigned long: kama_div_u64,                    \
    unsigned long long: kama_div_u64,                                           \
    float: kama_div_f32, double: kama_div_f64)((a), (b), (F), (L))
#define KAMA_MOD(a, b, F, L) _Generic((a) % (b),                                \
    int: kama_mod_i32, long: kama_mod_i64, long long: kama_mod_i64,             \
    unsigned int: kama_mod_u32, unsigned long: kama_mod_u64,                    \
    unsigned long long: kama_mod_u64)((a), (b), (F), (L))

// A shift amount at or past the PROMOTED width, or negative, is UB in C and was `-fsanitize-trap`. Now one
// branch against the width, then the shift. A signed LEFT shift is done in the unsigned peer, because a
// shift into the sign bit is DEFINED in kama ("computed in the unsigned type — a defined bit pattern"),
// so `1 << 31` is legal and `3i8 << 7i8` is -128. The amount is widened to `long long`, so a huge unsigned
// amount reads as negative and fails the same test.
#define KAMA_SHL_CHK(NAME, T, UT, W)                                            \
static inline T NAME(T a, long long n, const char* kama_f, int32_t kama_l) {    \
    if (n < 0 || n >= (W)) kama_shift_fail(n, (W), kama_f, kama_l);             \
    return (T)((UT)a << n);                                                     \
}
#define KAMA_SHR_CHK(NAME, T, W)                                                \
static inline T NAME(T a, long long n, const char* kama_f, int32_t kama_l) {    \
    if (n < 0 || n >= (W)) kama_shift_fail(n, (W), kama_f, kama_l);             \
    return a >> n;                                                              \
}
KAMA_SHL_CHK(kama_shl_i32, int32_t,  uint32_t, 32)
KAMA_SHL_CHK(kama_shl_i64, int64_t,  uint64_t, 64)
KAMA_SHL_CHK(kama_shl_u32, uint32_t, uint32_t, 32)
KAMA_SHL_CHK(kama_shl_u64, uint64_t, uint64_t, 64)
KAMA_SHR_CHK(kama_shr_i32, int32_t,  32)
KAMA_SHR_CHK(kama_shr_i64, int64_t,  64)
KAMA_SHR_CHK(kama_shr_u32, uint32_t, 32)
KAMA_SHR_CHK(kama_shr_u64, uint64_t, 64)
#define KAMA_SHL(a, b, F, L) _Generic((a) + 0,                                  \
    int: kama_shl_i32, long: kama_shl_i64, long long: kama_shl_i64,             \
    unsigned int: kama_shl_u32, unsigned long: kama_shl_u64,                    \
    unsigned long long: kama_shl_u64)((a), (long long)(b), (F), (L))
#define KAMA_SHR(a, b, F, L) _Generic((a) + 0,                                  \
    int: kama_shr_i32, long: kama_shr_i64, long long: kama_shr_i64,             \
    unsigned int: kama_shr_u32, unsigned long: kama_shr_u64,                    \
    unsigned long long: kama_shr_u64)((a), (long long)(b), (F), (L))

// Whether a float converts to an integer of range [lo, hi]: C truncates toward zero, so the question is
// whether trunc(v) is in range, and it is exactly `lo - 1 < v < hi + 1`. `cast<uint8>(-0.5)` is 0 and
// `cast<int8>(-128.5)` is -128, as in C, Rust and Swift; through 0.9.1119 the low end tested `v >= lo` and
// trapped on both. Both bounds are exact doubles for every width: `hi + 1.0` is 2^8 … 2^64, and `lo - 1.0`
// is exact down to -2^31 - 1. At `lo == INT64_MIN` it rounds back to -2^63, so `v >= lo` takes that end,
// and no double lies strictly between -2^63 - 1 and -2^63 for it to miss. A NaN fails every comparison.
// `lo` is a constant at every call, so the choice folds and ONE compare is left at the low end: asking both,
// `v >= lo || v > lo - 1.0`, kept two in the machine code of every cast (through 0.9.1390).
static inline int kama_f2i_ok(double v, long long lo, unsigned long long hi) {
    return ((double)lo - 1.0 < (double)lo ? v > (double)lo - 1.0 : v >= (double)lo) && v < (double)hi + 1.0;
}
// An out-of-range (or NaN) float -> int conversion is UB in C and was `-fsanitize-trap`. The check is
// the range test above; the truncation toward zero is still C's own cast, applied by the caller to the
// value handed back.
//
// On x86-64 a target of 32 bits or fewer truncates FIRST and tests the integer, one compare where the test above is two
// floating-point ones, each with its own branch. `cvttsd2si` is defined where C's cast is not: a NaN and a value past
// int64 both give INT64_MIN, which is in no such target's range, so it fails exactly what the test above fails. It hands
// back the truncated value, which the caller's cast leaves alone. x86-64 only: AArch64's `fcvtzs` turns a NaN into 0,
// which is in range, and wasm's `i64.trunc_f64_s` faults by itself. A renderer that writes three `cast<uint8>`s a pixel
// ran 1.26 times as fast with it as with the test above (0.9.1392).
static inline double kama_f2i_chk(double v, long long lo, unsigned long long hi, const char* kama_f, int32_t kama_l) {
#if defined(__x86_64__) && defined(__SSE2__)
    if (lo >= INT32_MIN && hi <= UINT32_MAX) {
        typedef double kama__f64x2 __attribute__((vector_size(16)));
        const long long t = __builtin_ia32_cvttsd2si64((kama__f64x2){ v, 0.0 });
        if ((unsigned long long)t - (unsigned long long)lo > hi - (unsigned long long)lo) kama_fcast_fail(kama_f, kama_l);
        return (double)t;
    }
#endif
    if (!kama_f2i_ok(v, lo, hi)) kama_fcast_fail(kama_f, kama_l);
    return v;
}


// Signed overflow TRAPS in debug and WRAPS in release — the same two-tier rule `int32`/`int64` get from
// `-fsanitize=signed-integer-overflow` (debug only, since 0.9.125) + `-fwrapv`. `NDEBUG` is the release
// tier's marker; the driver passes it with `-O3`. The release arm is a plain truncation, which IS the
// defined two's-complement wrap, so this costs exactly nothing in a release build.
//
// ⚠️ NOT used for `/`. The only division that can overflow is `TYPE_MIN / -1`, which SPEC promises traps
// in EVERY build, so the emitter calls `kama_arith_chk` (sub-`int`, where the narrowing catches it) or
// `kama_sdiv_i32`/`_i64` (above) directly rather than through this macro.
#ifdef NDEBUG
#  define KAMA_ARITH_NARROW(T, LO, HI, V, F, L)  ((T)(V))
#else
#  define KAMA_ARITH_NARROW(T, LO, HI, V, F, L)  ((T)kama_arith_chk((long long)(V), (LO), (HI), (F), (L)))
#endif
// The emitter calls a checker DIRECTLY when it knows the source's signedness. When it does not — a type
// parameter, a `foreach` binding, an intrinsic with no recorded return type — it emits this instead, and
// C answers the question it could not: `_Generic` selects on the operand's static type and evaluates ONLY
// the selected branch, so a side-effecting operand (`cast<int8>(f())`) is still evaluated exactly once
// (`KAMA_DIV`/`KAMA_SHL` above lean on the same property). A statement expression would be the obvious
// alternative and is not available: kama emits strict ISO C11, where `({ … })` is a GNU extension.
//
// ⚠️ The associations are C's BUILTIN types, never the <stdint.h> typedefs: on Linux x86_64 `size_t` and
// `uint64_t` are both `unsigned long`, and two `_Generic` associations for one type does not compile.
// The 10 integer builtins + plain `char` cover every numeric type kama can emit.
//
// A float/double source takes the range test (kama_f2i_chk) and hands back a value of the same truncation, so the
// caller's cast still truncates toward zero (`cast<int32>(3.9f64) == 3`).
#define KAMA_NARROW(x, LO, HI, F, L) _Generic((x),                                    \
    signed char:        kama_narrow_chk_s((long long)(x), (LO), (HI), (F), (L)),          \
    char:               kama_narrow_chk_s((long long)(x), (LO), (HI), (F), (L)),          \
    short:              kama_narrow_chk_s((long long)(x), (LO), (HI), (F), (L)),          \
    int:                kama_narrow_chk_s((long long)(x), (LO), (HI), (F), (L)),          \
    long:               kama_narrow_chk_s((long long)(x), (LO), (HI), (F), (L)),          \
    long long:          kama_narrow_chk_s((long long)(x), (LO), (HI), (F), (L)),          \
    unsigned char:      kama_narrow_chk_u((unsigned long long)(x), (LO), (HI), (F), (L)), \
    unsigned short:     kama_narrow_chk_u((unsigned long long)(x), (LO), (HI), (F), (L)), \
    unsigned int:       kama_narrow_chk_u((unsigned long long)(x), (LO), (HI), (F), (L)), \
    unsigned long:      kama_narrow_chk_u((unsigned long long)(x), (LO), (HI), (F), (L)), \
    unsigned long long: kama_narrow_chk_u((unsigned long long)(x), (LO), (HI), (F), (L)), \
    _Bool:              kama_narrow_chk_u((unsigned long long)(x), (LO), (HI), (F), (L)), \
    float:  kama_f2i_chk((double)(x), (LO), (HI), (F), (L)),                              \
    double: kama_f2i_chk((double)(x), (LO), (HI), (F), (L)),                              \
    default: (x))

// Signed `+ - *` and negation at 32/64 bits: TRAP in debug, WRAP in release — kama's own check, not the
// toolchain's. Until 0.9.161 the debug half was `-fsanitize=signed-integer-overflow` with
// `-fsanitize-trap`: a bare `ud2` that named nothing and could not be recovered from, and the last
// `-fsanitize` flag standing between a wasm build and `-sWASM_WORKERS`. The release half is unchanged and
// costs nothing: under NDEBUG every macro below is the plain C operator, and `-fwrapv` (both tiers now,
// so the runtime's own C is defined too) makes that the defined two's-complement wrap —
// tools/check-release-arith.sh reads the release asm to keep it true.
//
// VALUE operators (`KAMA_ADD(a, b)`) dispatch on the promoted result type: signed `int`/`long`/`long long`
// take the checked helper; unsigned and float take an identity helper OF THEIR OWN TYPE, so the expression
// keeps its type. A sub-`int` operand never reaches these — it takes KAMA_ARITH_NARROW (range-checked
// against its own width) from the emitter, as before.
#define KAMA_WIDE_ARITH(SUF, T, TMIN, W)                                        \
static inline T kama_add_##SUF(T a, T b, const char* kama_f, int32_t kama_l) { \
    T o; if (__builtin_add_overflow(a, b, &o)) kama_wide_arith_fail("+", (W), kama_f, kama_l); return o; } \
static inline T kama_sub_##SUF(T a, T b, const char* kama_f, int32_t kama_l) { \
    T o; if (__builtin_sub_overflow(a, b, &o)) kama_wide_arith_fail("-", (W), kama_f, kama_l); return o; } \
static inline T kama_mul_##SUF(T a, T b, const char* kama_f, int32_t kama_l) { \
    T o; if (__builtin_mul_overflow(a, b, &o)) kama_wide_arith_fail("*", (W), kama_f, kama_l); return o; } \
static inline T kama_neg_##SUF(T a, const char* kama_f, int32_t kama_l) {      \
    if (a == (TMIN)) kama_wide_arith_fail("negation", (W), kama_f, kama_l); return (T)(-a); }
#define KAMA_PLAIN_ARITH(SUF, T)                                                \
static inline T kama_add_##SUF(T a, T b, const char* f, int32_t l) { (void)f; (void)l; return (T)(a + b); } \
static inline T kama_sub_##SUF(T a, T b, const char* f, int32_t l) { (void)f; (void)l; return (T)(a - b); } \
static inline T kama_mul_##SUF(T a, T b, const char* f, int32_t l) { (void)f; (void)l; return (T)(a * b); } \
static inline T kama_neg_##SUF(T a, const char* f, int32_t l)      { (void)f; (void)l; return (T)(-a); }
KAMA_WIDE_ARITH(i32, int32_t,            INT32_MIN, 32)
KAMA_WIDE_ARITH(i64, int64_t,            INT64_MIN, 64)
KAMA_WIDE_ARITH(l,   long,               LONG_MIN,  (int)(sizeof(long) * 8))
KAMA_WIDE_ARITH(ll,  long long,          LLONG_MIN, 64)
KAMA_PLAIN_ARITH(u32, uint32_t)
KAMA_PLAIN_ARITH(u64, uint64_t)
KAMA_PLAIN_ARITH(ul,  unsigned long)
KAMA_PLAIN_ARITH(ull, unsigned long long)
KAMA_PLAIN_ARITH(f32, float)
KAMA_PLAIN_ARITH(f64, double)
#define KAMA_VAL_SEL(OP, x) _Generic((x),                                       \
    int: kama_##OP##_i32, long: kama_##OP##_l, long long: kama_##OP##_ll,       \
    unsigned int: kama_##OP##_u32, unsigned long: kama_##OP##_ul,               \
    unsigned long long: kama_##OP##_ull, float: kama_##OP##_f32, double: kama_##OP##_f64)
#ifdef NDEBUG
#  define KAMA_ADD(a, b, F, L) ((a) + (b))
#  define KAMA_SUB(a, b, F, L) ((a) - (b))
#  define KAMA_MUL(a, b, F, L) ((a) * (b))
#  define KAMA_NEG(a, F, L)    (-(a))
#else
#  define KAMA_ADD(a, b, F, L) KAMA_VAL_SEL(add, (a) + (b))((a), (b), (F), (L))
#  define KAMA_SUB(a, b, F, L) KAMA_VAL_SEL(sub, (a) - (b))((a), (b), (F), (L))
#  define KAMA_MUL(a, b, F, L) KAMA_VAL_SEL(mul, (a) * (b))((a), (b), (F), (L))
#  define KAMA_NEG(a, F, L)    KAMA_VAL_SEL(neg, (a) + 0)((a), (F), (L))
#endif
// ...and the same operators with the type ALREADY KNOWN (`S` is a fixed-width suffix), which the emitter writes
// whenever it knows the operand type — see `arithCType` in kama.cemit.cpp. The `_Generic` forms above have
// to spell each operand TWICE, once to select on and once to pass, so nesting them doubles the C at every
// level: a 20-term `f() + f() + …` took 7 s to compile and 38 terms exhausted clang's source locations.
// Here each operand is written once, so the C grows linearly. Same two tiers, for every type — so a float
// `a * b + c` still cannot contract into an FMA in debug, exactly as under `KAMA_ADD`.
#ifdef NDEBUG
#  define KAMA_ADD_T(S, a, b, F, L) ((a) + (b))
#  define KAMA_SUB_T(S, a, b, F, L) ((a) - (b))
#  define KAMA_MUL_T(S, a, b, F, L) ((a) * (b))
#  define KAMA_NEG_T(S, a, F, L)    (-(a))
#else
#  define KAMA_ADD_T(S, a, b, F, L) kama_add_##S((a), (b), (F), (L))
#  define KAMA_SUB_T(S, a, b, F, L) kama_sub_##S((a), (b), (F), (L))
#  define KAMA_MUL_T(S, a, b, F, L) kama_mul_##S((a), (b), (F), (L))
#  define KAMA_NEG_T(S, a, F, L)    kama_neg_##S((a), (F), (L))
#endif

// PLACE operators — compound assignment and `++`/`--` — take the place BY ADDRESS, so `a[idx()] += 1`
// evaluates `idx()` exactly once (a rewrite to `x = x + 1` would not), and `x++` in value position hands
// back the old value. One helper per (op, storage type); `_Generic` keys on the POINTER type, which keeps
// a `volatile` (`static hardware`) place distinct and reachable. Three classes of arithmetic: a signed
// sub-`int` place computes in `long long` and range-checks against its own width (debug) or truncates
// (release) — the two-tier rule of KAMA_ARITH_NARROW, and the check C's `x += y` never had (it promoted,
// added and truncated silently — the one shape the D-arith rule missed); a wide signed place uses the
// value operators above; unsigned and float are the plain operator. `/= %= <<= >>=` check in EVERY tier.
#define KAMA_OPSYM_add +
#define KAMA_OPSYM_sub -
#define KAMA_OPSYM_mul *
#define KAMA_VAL_add(a, b, F, L) KAMA_ADD(a, b, F, L)
#define KAMA_VAL_sub(a, b, F, L) KAMA_SUB(a, b, F, L)
#define KAMA_VAL_mul(a, b, F, L) KAMA_MUL(a, b, F, L)
#define KAMA_KIND_NARROW(NAME, T, LO, HI, a, b, F, L) KAMA_ARITH_NARROW(T, LO, HI, (long long)(a) KAMA_OPSYM_##NAME (long long)(b), F, L)
#define KAMA_KIND_WIDE(NAME, T, LO, HI, a, b, F, L)   KAMA_VAL_##NAME((a), (b), F, L)
#define KAMA_KIND_PLAIN(NAME, T, LO, HI, a, b, F, L)  ((void)(F), (void)(L), (a) KAMA_OPSYM_##NAME (b))
#define KAMA_PLACE_ARITH(SUF, Q, T, LO, HI, KIND)                               \
static inline T kama_addeq_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { T v = (T)KIND(add, T, LO, HI, *p, b, kama_f, kama_l); *p = v; return v; } \
static inline T kama_subeq_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { T v = (T)KIND(sub, T, LO, HI, *p, b, kama_f, kama_l); *p = v; return v; } \
static inline T kama_muleq_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { T v = (T)KIND(mul, T, LO, HI, *p, b, kama_f, kama_l); *p = v; return v; } \
static inline T kama_postadd_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { T o = *p; kama_addeq_##SUF(p, b, kama_f, kama_l); return o; } \
static inline T kama_postsub_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { T o = *p; kama_subeq_##SUF(p, b, kama_f, kama_l); return o; }
#define KAMA_PLACE_INT(SUF, Q, T)                                               \
static inline T kama_diveq_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { T v = (T)KAMA_DIV(*p, b, kama_f, kama_l); *p = v; return v; } \
static inline T kama_modeq_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { T v = (T)KAMA_MOD(*p, b, kama_f, kama_l); *p = v; return v; } \
static inline T kama_shleq_##SUF(Q T* p, long long n, const char* kama_f, int32_t kama_l) { T v = (T)KAMA_SHL(*p, n, kama_f, kama_l); *p = v; return v; } \
static inline T kama_shreq_##SUF(Q T* p, long long n, const char* kama_f, int32_t kama_l) { T v = (T)KAMA_SHR(*p, n, kama_f, kama_l); *p = v; return v; }
#define KAMA_PLACE_FLOAT(SUF, Q, T)                                             \
static inline T kama_diveq_##SUF(Q T* p, T b, const char* kama_f, int32_t kama_l) { (void)kama_f; (void)kama_l; T v = (T)(*p / b); *p = v; return v; }
#define KAMA_PLACE_TYPES(Q, V)                                                                          \
KAMA_PLACE_ARITH(i8##V,  Q, signed char,        -128,       127,        KAMA_KIND_NARROW) KAMA_PLACE_INT(i8##V,  Q, signed char)        \
KAMA_PLACE_ARITH(i16##V, Q, short,              -32768,     32767,      KAMA_KIND_NARROW) KAMA_PLACE_INT(i16##V, Q, short)              \
KAMA_PLACE_ARITH(i32##V, Q, int,                0, 0,                   KAMA_KIND_WIDE)   KAMA_PLACE_INT(i32##V, Q, int)                \
KAMA_PLACE_ARITH(l##V,   Q, long,               0, 0,                   KAMA_KIND_WIDE)   KAMA_PLACE_INT(l##V,   Q, long)               \
KAMA_PLACE_ARITH(ll##V,  Q, long long,          0, 0,                   KAMA_KIND_WIDE)   KAMA_PLACE_INT(ll##V,  Q, long long)          \
KAMA_PLACE_ARITH(u8##V,  Q, unsigned char,      0, 0,                   KAMA_KIND_PLAIN)  KAMA_PLACE_INT(u8##V,  Q, unsigned char)      \
KAMA_PLACE_ARITH(u16##V, Q, unsigned short,     0, 0,                   KAMA_KIND_PLAIN)  KAMA_PLACE_INT(u16##V, Q, unsigned short)     \
KAMA_PLACE_ARITH(u32##V, Q, unsigned int,       0, 0,                   KAMA_KIND_PLAIN)  KAMA_PLACE_INT(u32##V, Q, unsigned int)       \
KAMA_PLACE_ARITH(ul##V,  Q, unsigned long,      0, 0,                   KAMA_KIND_PLAIN)  KAMA_PLACE_INT(ul##V,  Q, unsigned long)      \
KAMA_PLACE_ARITH(ull##V, Q, unsigned long long, 0, 0,                   KAMA_KIND_PLAIN)  KAMA_PLACE_INT(ull##V, Q, unsigned long long) \
KAMA_PLACE_ARITH(f32##V, Q, float,              0, 0,                   KAMA_KIND_PLAIN)  KAMA_PLACE_FLOAT(f32##V, Q, float)            \
KAMA_PLACE_ARITH(f64##V, Q, double,             0, 0,                   KAMA_KIND_PLAIN)  KAMA_PLACE_FLOAT(f64##V, Q, double)
KAMA_PLACE_TYPES(, )
KAMA_PLACE_TYPES(volatile, v)
#define KAMA_PSEL(OP, SUF, T) T*: kama_##OP##_##SUF, volatile T*: kama_##OP##_##SUF##v
#define KAMA_PLACE_SEL_INT(OP, p) _Generic((p),                                 \
    KAMA_PSEL(OP, i8, signed char), KAMA_PSEL(OP, i16, short), KAMA_PSEL(OP, i32, int),          \
    KAMA_PSEL(OP, l, long), KAMA_PSEL(OP, ll, long long),                                        \
    KAMA_PSEL(OP, u8, unsigned char), KAMA_PSEL(OP, u16, unsigned short),                        \
    KAMA_PSEL(OP, u32, unsigned int), KAMA_PSEL(OP, ul, unsigned long),                          \
    KAMA_PSEL(OP, ull, unsigned long long))
#define KAMA_PLACE_SEL(OP, p) _Generic((p),                                     \
    KAMA_PSEL(OP, i8, signed char), KAMA_PSEL(OP, i16, short), KAMA_PSEL(OP, i32, int),          \
    KAMA_PSEL(OP, l, long), KAMA_PSEL(OP, ll, long long),                                        \
    KAMA_PSEL(OP, u8, unsigned char), KAMA_PSEL(OP, u16, unsigned short),                        \
    KAMA_PSEL(OP, u32, unsigned int), KAMA_PSEL(OP, ul, unsigned long),                          \
    KAMA_PSEL(OP, ull, unsigned long long),                                                      \
    KAMA_PSEL(OP, f32, float), KAMA_PSEL(OP, f64, double))
#define KAMA_ADDEQ(p, b, F, L)   KAMA_PLACE_SEL(addeq, p)((p), (b), (F), (L))
#define KAMA_SUBEQ(p, b, F, L)   KAMA_PLACE_SEL(subeq, p)((p), (b), (F), (L))
#define KAMA_MULEQ(p, b, F, L)   KAMA_PLACE_SEL(muleq, p)((p), (b), (F), (L))
#define KAMA_DIVEQ(p, b, F, L)   KAMA_PLACE_SEL(diveq, p)((p), (b), (F), (L))
#define KAMA_MODEQ(p, b, F, L)   KAMA_PLACE_SEL_INT(modeq, p)((p), (b), (F), (L))
#define KAMA_SHLEQ(p, n, F, L)   KAMA_PLACE_SEL_INT(shleq, p)((p), (long long)(n), (F), (L))
#define KAMA_SHREQ(p, n, F, L)   KAMA_PLACE_SEL_INT(shreq, p)((p), (long long)(n), (F), (L))
// `&= |= ^=` cannot overflow, and a `bool` takes them as an integer does, so one form serves every type. The place's
// address is read first, then the value, and the place last, as the operators above read them: through 0.9.1253 they
// were C's own compounds, whose operands C leaves unsequenced, so `xs[idx()] |= f()` ran `f` first.
#define KAMA_BITEQ_(OP, p, b) ({ __typeof__(p) kama_bp_ = (p); __auto_type kama_bv_ = (b); *kama_bp_ OP##= kama_bv_; })
#define KAMA_ANDEQ(p, b, F, L)   ((void)(F), (void)(L), KAMA_BITEQ_(&, p, b))
#define KAMA_OREQ(p, b, F, L)    ((void)(F), (void)(L), KAMA_BITEQ_(|, p, b))
#define KAMA_XOREQ(p, b, F, L)   ((void)(F), (void)(L), KAMA_BITEQ_(^, p, b))
#define KAMA_POSTADD(p, b, F, L) KAMA_PLACE_SEL(postadd, p)((p), (b), (F), (L))
#define KAMA_POSTSUB(p, b, F, L) KAMA_PLACE_SEL(postsub, p)((p), (b), (F), (L))

// InlineArray<T,N> — a fixed-size, bounds-checked array stored in place (`struct { T kama_v[N]; }`). It never
// decays to a raw pointer. Over a value element it owns nothing: it copies by a plain struct blit and has no
// destructor. Over an element that owns something it owns its elements, and the compiler emits its per-element
// `__dtor`/`__copy`/`__fillCopy` beside these macros (emitOwningFixedFuncs) — `__get`/`__set`/`__fill` below are
// then never a hand-off of an element, only the bitwise reads and writes the emitted code builds on. This is how
// kama reintroduces raw arrays SAFELY — indexing is bounds-checked (a runtime trap), and the size is part of the
// type (monomorphized per (T,N)).
#define KAMA_FIXED_TYPE(T, N, NAME) typedef struct NAME { T kama_v[N]; } NAME;
// Indices are `ptrdiff_t` (kama's `isize`), not `size_t`: an index is a SIZE, and kama's size type is
// signed so that `len - 1` on an empty container is -1 rather than SIZE_MAX. That makes the negative case
// REACHABLE here, where an unsigned index made it merely unrepresentable, so each check tests it
// explicitly — the same `i < 0 || i >= len` shape the kama-side collections use.
#define KAMA_FIXED_FUNCS(T, N, NAME)                                           \
static inline T      NAME##__get(const NAME* self, ptrdiff_t i, const char* kama_f, int32_t kama_l) { \
    if (i < 0 || i >= (ptrdiff_t)(N)) kama_bounds_fail(i, (size_t)(N), kama_f, kama_l); \
    return self->kama_v[i];                                                          \
}                                                                               \
static inline void   NAME##__set(NAME* self, ptrdiff_t i, T x, const char* kama_f, int32_t kama_l) { \
    if (i < 0 || i >= (ptrdiff_t)(N)) kama_bounds_fail(i, (size_t)(N), kama_f, kama_l); \
    self->kama_v[i] = x;                                                             \
}                                                                               \
static inline T*     NAME##__at(NAME* self, ptrdiff_t i, const char* kama_f, int32_t kama_l) { \
    if (i < 0 || i >= (ptrdiff_t)(N)) kama_bounds_fail(i, (size_t)(N), kama_f, kama_l); \
    return &self->kama_v[i];                                                         \
}                                                                               \
static inline ptrdiff_t NAME##__length(const NAME* self) { (void)self; return (ptrdiff_t)(N); } \
/* The safe InlineArray->pointer bridge, matching FixedArray/DynamicArray: OBTAINING the buffer      \
   pointer is safe, DEREFERENCING it needs an `unsafe fn` — a rule that falls out of the `*`-suffixed \
   return type, not from anything special-cased here. This is the one container that is stack-        \
   allocated, fixed-size and allocation-free, so it is what a `@noheap` region has to hand to C.     */\
/* `dataPtr` is a `const fn` whose pointer is each caller's own (KR-532): read-only is the type's to say, not C's. */\
static inline T*     NAME##__dataPtr(NAME* self) { return self->kama_v; }                            \
static inline T*     NAME##__dataPtrMut(NAME* self) { return self->kama_v; }                         \
/* `[x; N]` written WHERE THE ARRAY LIVES — the local being declared, the field or element being assigned. The \
   value form below has to be built in a temporary and copied over, so a 1024-element local held two copies in \
   its frame (16 KB for an 8 KB array, at -O0 and at -O2) and a field assignment one more than it needed.     */\
static inline void   NAME##__fillInto(NAME* self, T x) {                         \
    for (size_t i = 0; i < (size_t)(N); ++i) self->kama_v[i] = x;                     \
}                                                                               \
static inline NAME   NAME##__fill(T x) {                                        \
    NAME r; for (size_t i = 0; i < (size_t)(N); ++i) r.kama_v[i] = x; return r;      \
}
#define KAMA_FIXED_DEFINE(T, N, NAME) KAMA_FIXED_TYPE(T, N, NAME) KAMA_FIXED_FUNCS(T, N, NAME)

// InlineStorage<T,N> — N places for a T, laid out and aligned as `T[N]`, that the compiler never constructs, copies
// as elements or drops: the in-place half of "unsafe core, safe API", which the type holding it (a bounded vector)
// keeps the books for. Zero-filled at construction, like every kama value; no element is live until its holder
// writes one through the pointer. Its only operations are the two pointers below, reached from an `unsafe fn`.
#define KAMA_STORAGE_TYPE(T, N, NAME) typedef struct NAME { _Alignas(T) unsigned char kama_b[sizeof(T) * (N)]; } NAME;
#define KAMA_STORAGE_FUNCS(T, N, NAME)                                         \
static inline T*       NAME##__dataPtr(NAME* self)    { return (T*)(void*)self->kama_b; }       \
static inline T*       NAME##__dataPtrMut(NAME* self) { return (T*)(void*)self->kama_b; }


// ---- Simd<T, comptime N> — a LANE BATCH, which is not an array ---------------------------------------
//
// `InlineArray<T,N>` above and this are both N values of T in 16 bytes, and they are different tools. An
// InlineArray is a container: lanes are addressed one at a time, indexing is bounds-checked, and `foreach`
// is the point. A Simd is a single VALUE the CPU operates on whole — `a + b` is one instruction, lanes are
// interchangeable, and iterating it scalar-at-a-time is the thing it exists to avoid. So this has no
// `foreach`, no `operator[]`, and no `set`.
//
// ⚠️ `vector_size`, never `ext_vector_type`. gcc IGNORES `ext_vector_type` with a warning and leaves a
// one-lane scalar, which under `--cc gcc` is a silent miscompile (three of four lanes vanish). Measured on
// gcc 13.3, clang 18.1.3, Apple clang 21 and emcc: `vector_size` gives sizeof 16 / alignof 16 on all four,
// with `+ - * /`, compound-literal init, lane subscript, compare-to-mask and `__builtin_shufflevector`
// behaving identically. That intersection is what this header is allowed to use.
//
// A target with no SIMD unit is NOT an error: `vector_size` lowers to scalar operations that are still
// correct, which is the whole reason kama exposes a type rather than per-ISA intrinsics.
#define KAMA_SIMD_TYPE(T, N, NAME) typedef T NAME __attribute__((vector_size(sizeof(T) * (N))));

// The lane index is a `ptrdiff_t` (kama's `isize`) and IS bounds-checked, like every other kama index —
// a vector subscript past the end is UB in C, and "fast but occasionally nonsense" is not a trade kama
// makes. The check costs nothing where it matters: `v.lane(index: 2)` folds both operands at `-O2` and
// the branch disappears entirely (measured).
// ⚠️ Every operation here is written as a PER-LANE LOOP over the vector, and none of them calls libm.
// Both are deliberate, and both were measured (2026-08-31, gcc 13.3 / clang 18.1.3 / Apple clang 21):
//
//   * the loop is not a fallback — the backends fold it to the branchless vector form. `abs` becomes
//     `fcmlt.4s; fneg.4s; bit.16b` and `min`/`max` become `fcmgt.4s; bif.16b`, identically on all three.
//     Writing them with per-compiler builtins would buy nothing and cost a seam, because clang has
//     `__builtin_elementwise_*` and gcc has NO equivalent — and gcc treats the unknown name as an
//     *implicit function declaration*, a warning, which is the same silent-miscompile shape that
//     disqualified `ext_vector_type`.
//   * no libm, because this header is FREESTANDING (stdint/stdbool/stddef/limits only — see the top) and
//     an MCU target may have no `<math.h>`. That is what confines this set to what arithmetic and
//     comparison can express. `sqrt`/`floor`/`ceil` genuinely need libm and are NOT here for that
//     reason: they are KAMA_SIMD_MATH in `kama_math.h`, which the compiler emits beside a FLOAT lane
//     batch's `_FUNCS` instance (an integer batch has no such methods).
//     ⚠️ `sqrt` also needs `-fno-math-errno` to vectorize at all: WITH it a per-lane `sqrtf` loop folds
//     to `fsqrt v0.4s` on both gcc and clang; WITHOUT it neither folds, because the errno side effect
//     makes the call unsinkable. The driver passes it on every C compile. Measured — do not re-derive.
#define KAMA_SIMD_FUNCS(T, N, NAME, ARR)                                        \
static inline NAME NAME##__splat(T x) {                                         \
    NAME r; for (int i = 0; i < (N); ++i) r[i] = x; return r;                    \
}                                                                               \
static inline T NAME##__lane(const NAME* self, ptrdiff_t i, const char* kama_f, int32_t kama_l) { \
    if (i < 0 || i >= (ptrdiff_t)(N)) kama_bounds_fail(i, (size_t)(N), kama_f, kama_l); \
    return (*self)[i];                                                          \
}                                                                               \
static inline ARR NAME##__toArray(const NAME* self) {                           \
    ARR r; for (int i = 0; i < (N); ++i) r.kama_v[i] = (*self)[i]; return r;         \
}                                                                               \
static inline NAME NAME##__abs(const NAME* self) {                              \
    NAME r; for (int i = 0; i < (N); ++i) {                                      \
        T x = (*self)[i]; r[i] = x < (T)0 ? (T)-x : x;                           \
    } return r;                                                                 \
}                                                                               \
static inline NAME NAME##__min(const NAME* self, NAME o) {                      \
    NAME r; for (int i = 0; i < (N); ++i) r[i] = (*self)[i] < o[i] ? (*self)[i] : o[i]; \
    return r;                                                                   \
}                                                                               \
static inline NAME NAME##__max(const NAME* self, NAME o) {                      \
    NAME r; for (int i = 0; i < (N); ++i) r[i] = (*self)[i] > o[i] ? (*self)[i] : o[i]; \
    return r;                                                                   \
}

#define KAMA_SIMD_DEFINE(T, N, NAME, ARR) KAMA_SIMD_TYPE(T, N, NAME) KAMA_SIMD_FUNCS(T, N, NAME, ARR)


// ---- Mask<T, N> — a lane mask as a VALUE, which is the other thing scalars cannot say ----------------
//
// ⚠️ A mask must carry its element type `T`, not just the lane count, and that is a MEASURED constraint
// rather than a stylistic one. A vector comparison yields an integer vector whose lane width follows the
// OPERAND's — identical on gcc 13.3 and clang 18:
//
//     f32x4 > f32x4  ->  4-byte lanes      i16x8 > i16x8  ->  2-byte lanes
//     f64x2 > f64x2  ->  8-byte lanes
//
// So a bare `Mask<4>` has no C type at all: it is one thing from a `float32` compare and another from an
// `int16` one. `Mask<T, N>` lowers to the signed integer vector of T's own width, which is exactly what
// the comparison produces. (Rust's portable_simd reached the same conclusion — its mask is parameterised
// by the element's mask type.)
//
// Lanes are all-ones or all-zeros BIT PATTERNS, not booleans, which is why a mask is its own type rather
// than a `Simd<bool, N>`: `*`, `/` and `reduceAdd` are meaningless on it, and `select` must not accept a
// data vector by mistake.
#define KAMA_MASK_TYPE(IT, N, NAME) typedef IT NAME __attribute__((vector_size(sizeof(IT) * (N))));

// `select` is spelled as mask AND/OR rather than the ternary `m ? a : b`, because GCC REJECTS a ternary
// on vector operands — clang accepts it, and taking clang's spelling would have made `--cc gcc` fail to
// build rather than silently miscompile, but failing to build is still failing. The memcpy round-trips
// are how a float lane batch is bit-manipulated without type-punning UB; both compilers fold them to
// nothing at -O2 (the object is register-sized).
#define KAMA_MASK_FUNCS(N, NAME, MNAME)                                         \
static inline NAME MNAME##__select(const MNAME* m, NAME ifTrue, NAME ifFalse) { \
    MNAME ti, fi, r; NAME out;                                                   \
    __builtin_memcpy(&ti, &ifTrue,  sizeof(NAME));                               \
    __builtin_memcpy(&fi, &ifFalse, sizeof(NAME));                               \
    r = (*m & ti) | (~*m & fi);                                                  \
    __builtin_memcpy(&out, &r, sizeof(NAME));                                    \
    return out;                                                                 \
}                                                                               \
static inline MNAME MNAME##__and(const MNAME* self, MNAME o) { return *self & o; } \
static inline MNAME MNAME##__or (const MNAME* self, MNAME o) { return *self | o; } \
static inline MNAME MNAME##__not(const MNAME* self)          { return ~*self;    } \
static inline bool  MNAME##__anyTrue(const MNAME* self) {                       \
    for (int i = 0; i < (N); ++i) if ((*self)[i]) return true;                   \
    return false;                                                               \
}                                                                               \
static inline bool  MNAME##__allTrue(const MNAME* self) {                       \
    for (int i = 0; i < (N); ++i) if (!(*self)[i]) return false;                 \
    return true;                                                                \
}

// ---- signed integer lanes obey kama's OVERFLOW rule, lane by lane -----------------------------------
//
// `int32 MAX + 1` traps in a debug build and wraps in release. A `Simd<int32,4>` whose lane 0 does the
// same arithmetic must behave the same way, or the language has two different answers for one operation
// depending on how the numbers were packed. Nothing in the toolchain provides this: UBSan's
// `signed-integer-overflow` check does NOT instrument vector arithmetic (measured — the scalar add
// trapped and the lane add wrapped to INT32_MIN, same build, same flags), so the check is emitted here.
//
// `__builtin_{add,sub,mul}_overflow` is the per-lane test: both gcc and clang have it, it is exact at
// every width including `int64` (where a widening check has no wider type to use), and it costs nothing
// in release because the whole thing compiles to the bare vector op there. UNSIGNED lanes are not
// checked — unsigned wrapping is defined and the language says so at every width.
#define KAMA_SIMD_ICHK(T, N, NAME)                                              \
static inline NAME NAME##__chkAdd(NAME a, NAME b, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) { T o;                                 \
        if (__builtin_add_overflow(a[i], b[i], &o)) kama_simd_arith_fail(i, kama_f, kama_l); \
        r[i] = o; } return r;                                                   \
}                                                                               \
static inline NAME NAME##__chkSub(NAME a, NAME b, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) { T o;                                 \
        if (__builtin_sub_overflow(a[i], b[i], &o)) kama_simd_arith_fail(i, kama_f, kama_l); \
        r[i] = o; } return r;                                                   \
}                                                                               \
static inline NAME NAME##__chkMul(NAME a, NAME b, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) { T o;                                 \
        if (__builtin_mul_overflow(a[i], b[i], &o)) kama_simd_arith_fail(i, kama_f, kama_l); \
        r[i] = o; } return r;                                                   \
}                                                                               \
static inline NAME NAME##__chkNeg(NAME a, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) { T o;                                 \
        if (__builtin_sub_overflow((T)0, a[i], &o)) kama_simd_arith_fail(i, kama_f, kama_l); \
        r[i] = o; } return r;                                                   \
}

// Division, remainder and shifts on EVERY integer lane, signed or not, in every build: the scalar's checks
// (KAMA_DIV_CHK, KAMA_MOD_CHK, KAMA_SHL_CHK), lane by lane. C's vector operators had none of them, so a zero
// divisor lane faulted with no message and a count of 40 shifted by 8 (`x86` masks it), through 0.9.1260. The
// count is judged against the LANE's width, not a promoted one: a vector lane is never promoted. A signed left
// shift is done in the unsigned peer `UT`, so shifting into the sign bit stays defined, as a scalar's does.
#define KAMA_SIMD_IOPS(T, UT, N, NAME, SIGNED, TMIN)                            \
static inline NAME NAME##__div(NAME a, NAME b, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) {                                      \
        if (b[i] == 0) kama_div_zero_fail(kama_f, kama_l);                      \
        if ((SIGNED) && b[i] == (T)-1 && a[i] == (TMIN)) kama_sdiv_fail(kama_f, kama_l); \
        r[i] = (T)(a[i] / b[i]); } return r;                                    \
}                                                                               \
static inline NAME NAME##__mod(NAME a, NAME b, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) {                                      \
        if (b[i] == 0) kama_div_zero_fail(kama_f, kama_l);                      \
        r[i] = (SIGNED) && b[i] == (T)-1 ? (T)0 : (T)(a[i] % b[i]); } return r;   \
}                                                                               \
static inline NAME NAME##__shl(NAME a, NAME b, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) { const long long n = (long long)b[i]; \
        if (n < 0 || n >= (long long)(sizeof(T) * 8)) kama_shift_fail(n, (int)(sizeof(T) * 8), kama_f, kama_l); \
        r[i] = (T)((UT)a[i] << n); } return r;                                  \
}                                                                               \
static inline NAME NAME##__shr(NAME a, NAME b, const char* kama_f, int32_t kama_l) { \
    NAME r; for (int i = 0; i < (N); ++i) { const long long n = (long long)b[i]; \
        if (n < 0 || n >= (long long)(sizeof(T) * 8)) kama_shift_fail(n, (int)(sizeof(T) * 8), kama_f, kama_l); \
        r[i] = (T)(a[i] >> n); } return r;                                      \
}

// Debug traps, release wraps — the same two-tier split the scalar types get, and the release arm is the
// bare vector operator, so a `--release` build's codegen is byte-identical to having no check at all.
#ifdef NDEBUG
#  define KAMA_SIMD_ADD(NAME, A, B, F, L) ((A) + (B))
#  define KAMA_SIMD_SUB(NAME, A, B, F, L) ((A) - (B))
#  define KAMA_SIMD_MUL(NAME, A, B, F, L) ((A) * (B))
#  define KAMA_SIMD_NEG(NAME, A, F, L)    (-(A))
#else
#  define KAMA_SIMD_ADD(NAME, A, B, F, L) NAME##__chkAdd((A), (B), (F), (L))
#  define KAMA_SIMD_SUB(NAME, A, B, F, L) NAME##__chkSub((A), (B), (F), (L))
#  define KAMA_SIMD_MUL(NAME, A, B, F, L) NAME##__chkMul((A), (B), (F), (L))
#  define KAMA_SIMD_NEG(NAME, A, F, L)    NAME##__chkNeg((A), (F), (L))
#endif

// The comparisons live with the DATA vector (they are `a.greaterThan(rhs: b)`) but produce the mask, so
// they need both names. A vector compare already yields the right lane width; the cast names the type.
#define KAMA_SIMD_CMP(T, N, NAME, MNAME)                                        \
static inline MNAME NAME##__greaterThan(const NAME* self, NAME o) { return (MNAME)(*self >  o); } \
static inline MNAME NAME##__lessThan   (const NAME* self, NAME o) { return (MNAME)(*self <  o); } \
static inline MNAME NAME##__atLeast    (const NAME* self, NAME o) { return (MNAME)(*self >= o); } \
static inline MNAME NAME##__atMost     (const NAME* self, NAME o) { return (MNAME)(*self <= o); } \
static inline MNAME NAME##__equals     (const NAME* self, NAME o) { return (MNAME)(*self == o); } \
static inline MNAME NAME##__notEquals  (const NAME* self, NAME o) { return (MNAME)(*self != o); }

// Horizontal reductions — the one place a lane batch is deliberately collapsed to a scalar. Written as a
// per-lane fold; the backends turn `reduceAdd` into `faddp`/`addv`-style pair reductions where the ISA
// has them. This is the ONLY operation here that is cheaper as a scalar loop over memory, which is why
// `docs/design/simd.md` §1c warns against reaching for `Simd` when a horizontal dot product is the goal.
#define KAMA_SIMD_REDUCE(T, N, NAME)                                            \
static inline T NAME##__reduceAdd(const NAME* self) {                           \
    T a = (*self)[0]; for (int i = 1; i < (N); ++i) a += (*self)[i]; return a;   \
}                                                                               \
static inline T NAME##__reduceMul(const NAME* self) {                           \
    T a = (*self)[0]; for (int i = 1; i < (N); ++i) a *= (*self)[i]; return a;   \
}                                                                               \
static inline T NAME##__reduceMin(const NAME* self) {                           \
    T a = (*self)[0]; for (int i = 1; i < (N); ++i) { T x = (*self)[i]; if (x < a) a = x; } return a; \
}                                                                               \
static inline T NAME##__reduceMax(const NAME* self) {                           \
    T a = (*self)[0]; for (int i = 1; i < (N); ++i) { T x = (*self)[i]; if (x > a) a = x; } return a; \
}


// kama `char` is ONE UNICODE CODEPOINT, not a byte and not a number — `s[i]` is a `uint8`, and
// codepoints are reached only through `.chars()`. Its representation is a 32-bit unsigned integer, but it
// is a DISTINCT TYPE, and this typedef is what makes that true for kama's own checker.
//
// It used to lower straight to `uint32_t`, and the consequence was not cosmetic: every rule in the
// compiler decides type identity by comparing lowered C spellings, so with `char` spelled `uint32_t`
// there was nothing left to compare and `uint32 n = c;`, `char d = u;` and `c == u` all crossed in
// silence. The codepoint/integer distinction was documented, believed, and unenforced — the same shape
// as the byte/codepoint bug AGENTS.md opens with. Giving it a name of its own is what enforces it; C
// behaviour is byte-for-byte unchanged, since this is a typedef and not a wrapper.
typedef uint32_t kama_char;
// `cchar` — C's own `char`, the element `UnsafePtr<cchar>`/`UnsafePtr<const cchar>` point at (`string.cstr()`
// returns one). A typedef for the same reason `kama_char` is one: identity is decided on lowered
// spellings, and a bare `char` would read as the codepoint key. Same C type, so it passes to any `char*`
// prototype unchanged; it is never a value in kama, only a pointee.
typedef char kama_cchar;

// kama `string` lowers to a fat, length-prefixed value. `cap == 0` means
// the bytes are BORROWED (e.g. a C string literal in static storage) and must
// never be written or freed; `cap > 0` means HEAP-OWNED (NUL-terminated) and is
// freed by RAII. All string ops read uniformly; only concat allocates. Raw
// memory stays confined here — the kama surface sees only a safe `string`.
typedef struct kama_string {
    char*  kama_data;   // UTF-8 bytes; borrowed (kama_cap==0) bytes are never mutated/freed
    size_t kama_len;    // byte length
    size_t kama_cap;    // 0 => borrowed/literal, >0 => heap-owned
} kama_string;

// Borrowed view of a string literal (static storage; valid for the whole run).
static inline kama_string kama_string_lit(const char* s, size_t n) {
    kama_string r;
    r.kama_data = (char*)s;   // never written/freed while cap==0
    r.kama_len  = n;
    r.kama_cap  = 0;
    return r;
}

// A string's buffer, or kama's "out of memory" panic, which is what every other allocation in this header answers
// an exhausted heap with. The string operations below used to write through the NULL `kama_alloc` returns — a full
// `@globalAllocator` pool, or a block larger than the pool serves — and crashed with a segfault at the first byte,
// with no message and no `@onPanic`. `kama_panic` is defined further down, after the types its body needs.
static inline KAMA_NORETURN void kama_panic(kama_string msg);
static inline char* kama__str_alloc(size_t n) {
    char* p = (char*)kama_alloc(n, 1);
    if (!p) kama_panic(kama_string_lit("out of memory", 13));
    return p;
}

// KR-502: what a recorded panic said, each an owned copy, since a `Panicked` keeps it past the isolate. The record is a
// joined isolate's (kama_isolate.h's `kama_isolate_end_of`), or this isolate's own (`kama_isolate_own_end`), which a
// fiber its landing ended answers its `joinResult()` from (step 2 item 3, F6). A program with no boundary records nothing.
#if defined(KAMA_ONPANIC)
static inline kama_string kama__panic_end_text(const char* s, size_t n) {
    if (!n) return kama_string_lit("", 0);
    char* d = kama__str_alloc(n + 1);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    d[n] = 0;
    kama_string r; r.kama_data = d; r.kama_len = n; r.kama_cap = n + 1;
    return r;
}
static inline void* kama_isolate_own_end(void) { return kama_isolate_end; }
static inline kama_string kama_panic_end_message(void* e) {
    const kama_panic_end* p = (const kama_panic_end*)e;
    return kama__panic_end_text(p->text, p->msgLen);
}
static inline kama_string kama_panic_end_file(void* e) {
    const kama_panic_end* p = (const kama_panic_end*)e;
    const char* f = p->text + p->msgLen;
    size_t n = 0; while (f[n]) ++n;
    return kama__panic_end_text(f, n);
}
static inline int32_t kama_panic_end_line(void* e) { return ((const kama_panic_end*)e)->line; }
#else
static inline void* kama_isolate_own_end(void) { return NULL; }
static inline kama_string kama_panic_end_message(void* e) { (void)e; return kama_string_lit("", 0); }
static inline kama_string kama_panic_end_file(void* e) { (void)e; return kama_string_lit("", 0); }
static inline int32_t kama_panic_end_line(void* e) { (void)e; return 0; }
#endif

// RAII: free only heap-owned strings; borrowed views are a no-op.
static inline void kama_string__kama_dtor(kama_string* self) {
    if (self->kama_cap) kama_free(self->kama_data, self->kama_cap, 1);
    self->kama_data = NULL; self->kama_len = 0; self->kama_cap = 0;
}
// `len`/`cap` stay `size_t` in the struct — they are ALLOCATION sizes, and this layout is the C-facing
// one. The ACCESSOR returns `ptrdiff_t`, because a length is kama's `isize`. The narrowing is safe by
// construction: no allocation may exceed PTRDIFF_MAX (the same bound Rust puts on a single allocation,
// for the same reason — a byte offset between two points in one object must be representable).
// Both readers take a CONST string, as every other collection's `__length`/`__get` already does: a `foreach` over
// a read-only place hands them a `kama_string const*`, which is what a `const ref string` result lowers to.
static inline ptrdiff_t kama_string__length(const kama_string* self) { return (ptrdiff_t)self->kama_len; }
// FFI: the underlying NUL-terminated bytes, for passing to a C `const char*`. Never NULL: a string computed empty (a
// substring, a copy, an argument) holds no buffer, and C reads a `const char*` as a string, so it gets a static "".
static inline const char* kama_string__cstr(kama_string* self) { return self->kama_data ? self->kama_data : ""; }
static inline bool kama_string__equals(kama_string* self, kama_string other) {
    return self->kama_len == other.kama_len &&
           (self->kama_len == 0 || kama_cmp(self->kama_data, other.kama_data, self->kama_len) == 0);
}
// Deep copy -> a fresh heap-owned string (even copying a borrowed literal).
static inline kama_string kama_string__kama_copy(const kama_string* self) {
    kama_string r; r.kama_len = self->kama_len;
    if (self->kama_len == 0) { r.kama_data = NULL; r.kama_cap = 0; return r; }
    char* buf = kama__str_alloc(self->kama_len + 1);
    kama_copy(buf, self->kama_data, self->kama_len);
    buf[self->kama_len] = '\0';
    r.kama_data = buf; r.kama_cap = self->kama_len + 1;   // heap-owned
    return r;
}
// Returns a fresh heap-owned string (the caller binds it -> RAII frees it).
static inline kama_string kama_string__concat(kama_string* self, kama_string other) {
    size_t n = self->kama_len + other.kama_len;
    char*  buf = kama__str_alloc(n + 1);
    if (self->kama_len) kama_copy(buf, self->kama_data, self->kama_len);
    if (other.kama_len) kama_copy(buf + self->kama_len, other.kama_data, other.kama_len);
    buf[n] = '\0';
    kama_string r; r.kama_data = buf; r.kama_len = n; r.kama_cap = n + 1; return r;
}
// Bounds-checked byte access: `s[i]` returns the i-th UTF-8 byte (a uint8). Traps on out-of-range.
// (Codepoints come from `.chars()`; this is the raw byte, honest to the UTF-8-bytes model.)
static inline uint8_t kama_string__get(const kama_string* self, ptrdiff_t i, const char* kama_f, int32_t kama_l) {
    if (i < 0 || (size_t)i >= self->kama_len) kama_bounds_fail(i, self->kama_len, kama_f, kama_l);
    return (uint8_t)self->kama_data[i];
}

// --- Strings Phase 3 (ergonomics) -------------------------------------------
// True when `off` is a character boundary: `len` is one (a range's exclusive end), and any other offset
// is a boundary unless it names a CONTINUATION byte (10xxxxxx). O(1), no decoding.
static inline bool kama_utf8_is_boundary(const kama_string* self, size_t off) {
    return off >= self->kama_len || ((unsigned char)self->kama_data[off] & 0xC0) != 0x80;
}
// The greatest character boundary <= `at` (Rust's `floor_char_boundary`). Total: never traps, clamps a
// negative offset to 0 and past-the-end to `len`. At most 3 bytes back, since a UTF-8 sequence is at most 4
// bytes long. This is
// THE primitive that makes an arithmetic offset safe — at either end of a range and at any position — so
// `substring` stays the one slicing operation instead of growing a safe twin.
static inline size_t kama_string__floorCharBoundary(kama_string* self, ptrdiff_t at) {
    if (at <= 0) return 0;                                   // before the start snaps to it, as past the end does
    size_t off = (size_t)at;
    if (off >= self->kama_len) return self->kama_len;
    while (off > 0 && ((unsigned char)self->kama_data[off] & 0xC0) == 0x80) --off;
    return off;
}
// Owned byte-range copy of `[start, end)` — a fresh heap-owned string (cap>0). Traps on
// `start > end || end > len` (kama_bounds_fail, the same clean abort as __get) and on an offset that
// SPLITS a character (kama_utf8_split_fail).
//
// The split check is what keeps `string`'s UTF-8 invariant total. Every other string operation preserves
// it by construction — literals are valid, `concat` of two valid strings is valid, `split`/`find` cut on
// whole needles, `trim` removes only ASCII, and casing leaves bytes >= 0x80 alone — so this was the one
// place the SAFE surface could produce an ill-formed string from well-formed input, with no `unsafe` and
// no error. Trapping matches how indexing already behaves (a bad index aborts rather than invoking UB)
// and how Rust's `&s[0..2]` panics on a non-char-boundary. For an offset from arithmetic rather than from
// a search, snap it with `floorCharBoundary` (or use `truncate`) — both are total.
static inline kama_string kama_string__substring(kama_string* self, ptrdiff_t start, ptrdiff_t end,
                                                 const char* kama_f, int32_t kama_l) {
    if (start < 0) kama_bounds_fail(start, self->kama_len, kama_f, kama_l);   // the offset at fault, as written
    if (start > end || (size_t)end > self->kama_len) kama_bounds_fail(end, self->kama_len, kama_f, kama_l);
    if (!kama_utf8_is_boundary(self, (size_t)start)) kama_utf8_split_fail((size_t)start, kama_f, kama_l);
    if (!kama_utf8_is_boundary(self, (size_t)end))   kama_utf8_split_fail((size_t)end, kama_f, kama_l);
    size_t n = (size_t)(end - start);
    kama_string r; r.kama_len = n;
    if (n == 0) { r.kama_data = NULL; r.kama_cap = 0; return r; }
    char* buf = kama__str_alloc(n + 1);
    kama_copy(buf, self->kama_data + start, n);
    buf[n] = '\0';
    r.kama_data = buf; r.kama_cap = n + 1;   // heap-owned
    return r;
}
// At most `maxBytes` bytes from the start, never splitting a character — the named form of the common
// case where an offset comes from a BUDGET (a wire field, a column limit, a log cap) rather than from a
// search. Total: never traps. One line over the primitive, kept because a caller who never discovers
// `floorCharBoundary` still writes correct code by reaching for the obvious name.
static inline kama_string kama_string__truncate(kama_string* self, ptrdiff_t maxBytes) {
    return kama_string__substring(self, 0, (ptrdiff_t)kama_string__floorCharBoundary(self, maxBytes), 0, 0);
}
// Byte offset of the first occurrence of `needle`; an empty needle matches at 0. Internal helper
// (raw found-flag + offset); the emitter wraps it as `Optional<usize>` for `.find()`. A plain
// borrowed-safe byte scan (no <string.h>).
static inline bool kama_string__find_raw(kama_string* self, kama_string needle, size_t* out) {
    if (needle.kama_len == 0) { *out = 0; return true; }
    if (needle.kama_len > self->kama_len) return false;
    for (size_t i = 0; i + needle.kama_len <= self->kama_len; ++i)
        if (kama_cmp(self->kama_data + i, needle.kama_data, needle.kama_len) == 0) { *out = i; return true; }
    return false;
}
// ...from byte `start` on (KR-223): the offset answered still counts from the start of the string. A start past the
// end finds nothing; a negative one is a bounds miss, as a negative index is. Bytes match exactly, any UTF-8.
static inline bool kama_string__findFrom_raw(kama_string* self, kama_string needle, ptrdiff_t start, size_t* out,
                                             const char* kama_f, int32_t kama_l) {
    if (start < 0) kama_bounds_fail(start, self->kama_len, kama_f, kama_l);
    const size_t s0 = (size_t)start;
    if (s0 > self->kama_len || needle.kama_len > self->kama_len - s0) return false;
    if (needle.kama_len == 0) { *out = s0; return true; }
    for (size_t i = s0; i + needle.kama_len <= self->kama_len; ++i)
        if (kama_cmp(self->kama_data + i, needle.kama_data, needle.kama_len) == 0) { *out = i; return true; }
    return false;
}
// ASCII case-insensitive comparison (KR-223): A–Z fold to a–z and every other byte must match exactly, so no
// allocation and no locale. Unicode case folding is a different, table-driven operation (std::unicode).
static inline int kama__ascii_fold_eq(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x >= 'A' && x <= 'Z') x = (unsigned char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (unsigned char)(y + 32);
        if (x != y) return 0;
    }
    return 1;
}
static inline bool kama_string__equalsIgnoringAsciiCase(kama_string* self, kama_string other) {
    return self->kama_len == other.kama_len && kama__ascii_fold_eq(self->kama_data, other.kama_data, other.kama_len);
}
static inline bool kama_string__startsWithIgnoringAsciiCase(kama_string* self, kama_string prefix) {
    return prefix.kama_len <= self->kama_len && kama__ascii_fold_eq(self->kama_data, prefix.kama_data, prefix.kama_len);
}
static inline bool kama_string__contains(kama_string* self, kama_string needle) {
    size_t o; return kama_string__find_raw(self, needle, &o);
}
static inline bool kama_string__startsWith(kama_string* self, kama_string prefix) {
    return prefix.kama_len <= self->kama_len &&
           (prefix.kama_len == 0 || kama_cmp(self->kama_data, prefix.kama_data, prefix.kama_len) == 0);
}
static inline bool kama_string__endsWith(kama_string* self, kama_string suffix) {
    return suffix.kama_len <= self->kama_len &&
           (suffix.kama_len == 0 || kama_cmp(self->kama_data + (self->kama_len - suffix.kama_len), suffix.kama_data, suffix.kama_len) == 0);
}
static inline bool kama_string__isEmpty(kama_string* self) { return self->kama_len == 0; }

// ASCII whitespace only (space, tab, LF, VT, FF, CR). Unicode whitespace is deferred to a Unicode module.
static inline int kama_string__is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}
// Owned copy of `[lo, hi)` (a heap string, or the empty string). Shared by the trim family.
static inline kama_string kama_string__slice_owned(kama_string* self, size_t lo, size_t hi) {
    size_t n = hi - lo;
    kama_string r; r.kama_len = n;
    if (n == 0) { r.kama_data = NULL; r.kama_cap = 0; return r; }
    char* buf = kama__str_alloc(n + 1);
    kama_copy(buf, self->kama_data + lo, n);
    buf[n] = '\0';
    r.kama_data = buf; r.kama_cap = n + 1;
    return r;
}
static inline kama_string kama_string__trimStart(kama_string* self) {
    size_t lo = 0;
    while (lo < self->kama_len && kama_string__is_ws(self->kama_data[lo])) ++lo;
    return kama_string__slice_owned(self, lo, self->kama_len);
}
static inline kama_string kama_string__trimEnd(kama_string* self) {
    size_t hi = self->kama_len;
    while (hi > 0 && kama_string__is_ws(self->kama_data[hi - 1])) --hi;
    return kama_string__slice_owned(self, 0, hi);
}
static inline kama_string kama_string__trim(kama_string* self) {
    size_t lo = 0, hi = self->kama_len;
    while (lo < hi && kama_string__is_ws(self->kama_data[lo])) ++lo;
    while (hi > lo && kama_string__is_ws(self->kama_data[hi - 1])) --hi;
    return kama_string__slice_owned(self, lo, hi);
}
// Owned copy with every non-overlapping occurrence of `old` replaced by `with` (byte-literal, greedy
// left-to-right). Two-pass: count matches, allocate exactly, fill. An empty (or too-long) `old`
// returns a copy of self — no infinite loop. `n = len - count*old.kama_len + count*with.kama_len` never
// underflows: non-overlapping matches guarantee `count*old.kama_len <= len`.
static inline kama_string kama_string__replace(kama_string* self, kama_string old, kama_string with) {
    if (old.kama_len == 0 || old.kama_len > self->kama_len) return kama_string__kama_copy(self);
    size_t count = 0, j = 0;
    while (j + old.kama_len <= self->kama_len) {
        if (kama_cmp(self->kama_data + j, old.kama_data, old.kama_len) == 0) { ++count; j += old.kama_len; }
        else ++j;
    }
    if (count == 0) return kama_string__kama_copy(self);
    size_t n = self->kama_len - count * old.kama_len + count * with.kama_len;
    kama_string r; r.kama_len = n;
    if (n == 0) { r.kama_data = NULL; r.kama_cap = 0; return r; }
    char* buf = kama__str_alloc(n + 1);
    size_t w = 0, i = 0;
    while (i + old.kama_len <= self->kama_len) {
        if (kama_cmp(self->kama_data + i, old.kama_data, old.kama_len) == 0) {
            if (with.kama_len) kama_copy(buf + w, with.kama_data, with.kama_len);
            w += with.kama_len; i += old.kama_len;
        } else buf[w++] = self->kama_data[i++];
    }
    while (i < self->kama_len) buf[w++] = self->kama_data[i++];
    buf[n] = '\0';
    r.kama_data = buf; r.kama_cap = n + 1;
    return r;
}
// ASCII-only case mapping — bytes >= 0x80 (signed char < 0) are left untouched, which is UTF-8-safe
// (an ASCII byte never occurs inside a multibyte sequence). Full Unicode casing is deferred.
static inline kama_string kama_string__toLower(kama_string* self) {
    if (self->kama_len == 0) { kama_string r; r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0; return r; }
    char* buf = kama__str_alloc(self->kama_len + 1);
    for (size_t i = 0; i < self->kama_len; ++i) {
        char c = self->kama_data[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    buf[self->kama_len] = '\0';
    kama_string r; r.kama_data = buf; r.kama_len = self->kama_len; r.kama_cap = self->kama_len + 1; return r;
}
static inline kama_string kama_string__toUpper(kama_string* self) {
    if (self->kama_len == 0) { kama_string r; r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0; return r; }
    char* buf = kama__str_alloc(self->kama_len + 1);
    for (size_t i = 0; i < self->kama_len; ++i) {
        char c = self->kama_data[i];
        buf[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    buf[self->kama_len] = '\0';
    kama_string r; r.kama_data = buf; r.kama_len = self->kama_len; r.kama_cap = self->kama_len + 1; return r;
}
// Is `src[start .. start+len)` well-formed UTF-8? Answers -1 for yes, or the byte OFFSET (relative to
// `start`) where the first ill-formed sequence BEGINS — the shape of Rust's `Utf8Error::valid_up_to`,
// which is what a caller needs to report where a file went wrong rather than just that it did.
//
// Why this exists. `kama_string_from_raw` below copies bytes and asks nothing, and until now nothing in
// the language asked either: `kama_utf8_is_boundary` only tests whether ONE offset names a continuation
// byte, and `.chars()` states outright that it ASSUMES well-formed input. The substring comment above
// argues the invariant is total because "every other string operation preserves it by construction" —
// true of the operations, but `std::io::readAll` hands back a `string` built from arbitrary reader bytes,
// so a file of `\xff\xfe\x80hello` became an 8-byte `string` whose `.chars()` yielded 5 bogus codepoints
// (measured). That is the hole this closes; the safe surface now has no way in.
//
// Full validation, not a byte scan: a continuation byte in the lead position, a truncated tail, an
// OVERLONG encoding (the classic `\xC0\x80` NUL smuggle), a UTF-16 surrogate (U+D800..DFFF, which is not
// a scalar value), and anything above U+10FFFF are each rejected. Those are exactly the five ways RFC 3629
// narrowed UTF-8, and skipping any of them is how a "validator" becomes a security bug.
//
// `ptrdiff_t` in and out, like every other offset into a string — kama's size type is `isize`, so taking
// them narrower would put a cast on every caller.
static inline ptrdiff_t kama_utf8_bad_offset(const uint8_t* src, ptrdiff_t start, ptrdiff_t len) {
    if (start < 0 || len < 0) return 0;                 // defensive: a bad range is not valid text
    const uint8_t* p = src + start;
    size_t n = (size_t)len, i = 0;
    while (i < n) {
        uint8_t c = p[i];
        size_t need; uint32_t cp, lo;
        if (c < 0x80u)               { ++i; continue; }                             // ASCII, the fast path
        else if ((c & 0xE0u) == 0xC0u) { need = 1; cp = c & 0x1Fu; lo = 0x80u;    }
        else if ((c & 0xF0u) == 0xE0u) { need = 2; cp = c & 0x0Fu; lo = 0x800u;   }
        else if ((c & 0xF8u) == 0xF0u) { need = 3; cp = c & 0x07u; lo = 0x10000u; }
        else return (ptrdiff_t)i;                        // a continuation byte, or 0xF8..0xFF: never a lead
        if (need >= n - i) return (ptrdiff_t)i;          // truncated: the tail runs past the end
        for (size_t k = 1; k <= need; ++k) {
            uint8_t cc = p[i + k];
            if ((cc & 0xC0u) != 0x80u) return (ptrdiff_t)i;                         // not a continuation
            cp = (cp << 6) | (uint32_t)(cc & 0x3Fu);
        }
        if (cp < lo) return (ptrdiff_t)i;                                           // overlong
        if (cp > 0x10FFFFu) return (ptrdiff_t)i;                                    // above the last scalar
        if (cp >= 0xD800u && cp <= 0xDFFFu) return (ptrdiff_t)i;                    // a surrogate half
        i += need + 1;
    }
    return -1;
}

// Whether two n-byte runs are equal, in a time that does not depend on where they first differ
// (`std::digest::constantTimeEquals`, KR-203). Every byte is read and folded in before the answer exists. The
// inputs are read through `volatile`, as OpenSSL's CRYPTO_memcmp reads them, so the compiler may neither skip a
// load nor decide early. A plain OR-folding loop has no early exit at clang -O2 today (measured: it vectorizes),
// but no compiler promises that, and a verifier's whole point is the promise. The barrier is in C because kama
// has no `volatile` local: `hardware` marks a module static, which every isolate would share.
static inline bool kama_ct_equal(const uint8_t* a, const uint8_t* b, ptrdiff_t n) {
    const volatile uint8_t* va = a;
    const volatile uint8_t* vb = b;
    uint8_t d = 0;
    for (ptrdiff_t i = 0; i < n; ++i) d |= (uint8_t)(va[i] ^ vb[i]);
    return d == 0;
}

// Zero n bytes so that the stores stay (`std::memory::wipe` and `Wiping`, KR-271). A plain zeroing of memory that is
// never read again is a dead store, and clang -O2 removes it: a stack key's zeroing loop before its function returned,
// and a `memset` before `free`, on x86-64, aarch64 and wasm32 (measured, 0.9.1143). The empty asm statement takes the
// pointer and clobbers memory, so the compiler must assume the zeros are read; that is BoringSSL's OPENSSL_cleanse and
// libsodium's own branch, and it kept the stores on all three targets. One rule on every target rather than the C
// library's calls, which differ by host and version (explicit_bzero, memset_s, memset_explicit) and are absent on bare
// metal. A compiler with no GNU asm (MSVC's own) writes through `volatile` instead, Zig's secureZero.
static inline void kama_wipe(void* p, size_t n) {
    if (!p || n == 0) return;
#if defined(__GNUC__) || defined(__clang__)
    extern void* memset(void*, int, size_t);
    memset(p, 0, n);
    __asm__ __volatile__("" : : "r"(p) : "memory");
#else
    volatile uint8_t* v = (volatile uint8_t*)p;
    for (size_t i = 0; i < n; ++i) v[i] = 0;
#endif
}

// Owned (heap) string from a raw byte range `base[start .. start+len)`. This lets the `.split()`
// iterator hold a borrowed `UnsafePtr<uint8>` (so it stays a POD `value` type, like Chars) yet yield OWNED
// pieces, without exposing raw allocation to kama source. Declared in the prelude as
// `extern fn string kama_string_from_raw(UnsafePtr<uint8> base, isize start, isize len);`. len<=0 -> "".
// The offsets are `ptrdiff_t`, not `int32_t`: they index a string, and a string's length is an `isize`
// (kama's size type), so taking them narrower would put a cast on every caller of the one runtime helper
// that exists precisely so `.split()` need not open-code allocation.
static inline kama_string kama_string_from_raw(const uint8_t* base, ptrdiff_t start, ptrdiff_t len) {
    kama_string r;
    if (start < 0 || len <= 0) { r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0; return r; }   // defensive: caller (Split) always passes >=0
    char* buf = kama__str_alloc((size_t)len + 1);
    kama_copy(buf, base + start, (size_t)len);
    buf[len] = '\0';
    r.kama_data = buf; r.kama_len = (size_t)len; r.kama_cap = (size_t)len + 1;
    return r;
}

// A heap string that ADOPTS a block instead of copying it (KR-261): `StringWriter.finish` hands its buffer over. `data`
// holds `len` bytes of UTF-8 and a NUL at `data[len]`, inside a block of `cap` bytes drawn through the allocation funnel
// with alignment 1 (a `DynamicArray<uint8>`'s, which is what `kama__str_alloc` draws), so the string's own drop frees it
// as it was allocated — the san leg's KAMA_ALLOC_CHECK holds that. `extern fn string kama_string_adopt(UnsafePtr<uint8>
// data, isize len, isize cap);` in streams.kama. len<=0 frees the block and is "".
static inline kama_string kama_string_adopt(uint8_t* data, ptrdiff_t len, ptrdiff_t cap) {
    kama_string r;
    if (len <= 0) {
        if (data && cap > 0) kama_free(data, (size_t)cap, 1);
        r.kama_data = NULL; r.kama_len = 0; r.kama_cap = 0; return r;
    }
    r.kama_data = (char*)data; r.kama_len = (size_t)len; r.kama_cap = (size_t)cap;
    return r;
}
// The reverse (KR-273): a string's bytes as a block a `DynamicArray<uint8>` takes over, `*s` left empty, for
// `give s.intoBytes()`. A heap string gives its own block up, and the NUL after its bytes becomes spare capacity. A
// literal has no block, so its bytes are copied into one, drawn as `kama__str_alloc` draws (a `DynamicArray<uint8>`'s
// alignment). The empty string answers NULL, 0, 0. Emptying `*s` in place keeps any later drop of it a no-op.
static inline uint8_t* kama_string_release(kama_string* s, ptrdiff_t* len, ptrdiff_t* cap) {
    uint8_t* d = NULL;
    *len = (ptrdiff_t)s->kama_len;
    *cap = 0;
    if (s->kama_cap > 0) {
        d = (uint8_t*)s->kama_data; *cap = (ptrdiff_t)s->kama_cap;
    } else if (s->kama_len > 0) {
        d = (uint8_t*)kama__str_alloc(s->kama_len);
        kama_copy(d, s->kama_data, s->kama_len); *cap = (ptrdiff_t)s->kama_len;
    }
    s->kama_data = NULL; s->kama_len = 0; s->kama_cap = 0;
    return d;
}

// ---- Number / char -> string -----------------------------------------------
// The formatting primitives behind `std::fmt` AND the prelude `Display`/`Formatter`. They live HERE (not
// in the opt-in kama_fmt.h) because the prelude — which is emitted into EVERY program and is NOT tree-shaken
// — binds them via `extern fn`, exactly like `kama_string_from_raw` above. Integer formatting is a pure
// digit loop (no libc). Float formatting finds the shortest digits that read back (kama__fmt_float_shortest) with
// `snprintf`'s help, and spells NaN, the infinities and zero itself (kama__fmt_float_word); `snprintf` is declared
// at BLOCK scope (the same pattern as `malloc`/`memcpy` at the top of this header), so this stays `<stdio.h>`-free and the freestanding property holds — a program links `snprintf` from libc
// only if it actually formats a float. Every result is a fresh heap-owned `kama_string`.
//
// ⚠️ STDIO — on a HOSTED target that changed at 0.9.524: a block-scope declaration of a libc function is only as
// good as its agreement with the libc's own header, and both of the ways it fails were met. glibc declares `sscanf`
// with an ASM LABEL (`__isoc99_sscanf`), which cannot be added after a first use, so a program's own
// `extern "<stdio.h>"` after the runtime failed to compile on Linux from 0.9.517 to 0.9.523 ("cannot apply asm label
// to function after its first use"); and macOS's hardened <stdio.h> makes `snprintf` a MACRO, which mangles a
// block-scope declaration that comes after it. So a hosted build includes <stdio.h> itself, first, and declares
// neither: the libc's declarations are the ones in force, label, macro and all. The freestanding path keeps the
// block-scope declarations — newlib and picolibc do neither — and stays <stdio.h>-free. tests/ffi_stdio_after_runtime.
#if !defined(KAMA_TARGET_EMBEDDED)
#include <stdio.h>
#define KAMA__STDIO_DECLS
#else
#define KAMA__STDIO_DECLS extern int snprintf(char*, size_t, const char*, ...); extern int sscanf(const char*, const char*, ...);
#endif

// Reversed digit loop for an unsigned 64-bit value into `buf` (no NUL); returns the digit count.
// `0` renders as a single '0'. buf must hold >= 20 bytes.
static inline int kama_fmt_u64_digits(char* buf, uint64_t v) {
    char tmp[20]; int t = 0;
    if (v == 0) tmp[t++] = '0';
    while (v) { tmp[t++] = (char)('0' + (int)(v % 10u)); v /= 10u; }
    int n = t, i = 0;
    while (t) buf[i++] = tmp[--t];
    return n;
}

// Unsigned decimal -> fresh heap-owned kama_string.
static inline kama_string kama_fmt_u64(uint64_t v) {
    char buf[24];
    int n = kama_fmt_u64_digits(buf, v);
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
}

// Signed decimal -> fresh heap-owned kama_string. INT64_MIN is handled by taking the magnitude in the
// unsigned domain (`0u - (uint64_t)v`), which is well-defined two's-complement and never overflows.
static inline kama_string kama_fmt_i64(int64_t v) {
    char buf[24]; int n = 0;
    if (v < 0) {
        buf[n++] = '-';
        n += kama_fmt_u64_digits(buf + n, (uint64_t)0 - (uint64_t)v);
    } else {
        n = kama_fmt_u64_digits(buf, (uint64_t)v);
    }
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
}

// Does decimal text `s` read back as exactly `v` — as a float64, or as a float32 when `f32` (parsed AS a
// float32: decimal -> double -> float can round twice and disagree)? Through `sscanf`, which every libc kama
// targets parses correctly rounded (declared per the ⚠️ note at the top of this block).
static inline int kama__float_reads_back(const char* s, double v, int f32) {
    KAMA__STDIO_DECLS
    if (f32) { float f = 0.0f; return sscanf(s, "%f", &f) == 1 && f == (float)v; }
    double d = 0.0;
    return sscanf(s, "%lf", &d) == 1 && d == v;
}

// Decimal digits `m` (exactly `nd` of them) times 10^(ex - nd + 1), written in printf's `%g` style: trailing zeros
// dropped, scientific (`1e+16`, two exponent digits at least) when the exponent is below -4 or at least `sciAt`,
// fixed otherwise. Returns the length.
static inline int kama__fmt_float_render(char* out, int cap, int neg, unsigned long long m, int nd, int ex, int sciAt) {
    KAMA__STDIO_DECLS
    char d[24];
    for (int i = nd - 1; i >= 0; --i, m /= 10ull) d[i] = (char)('0' + (int)(m % 10ull));
    while (nd > 1 && d[nd - 1] == '0') --nd;
    int k = 0;
    if (neg) out[k++] = '-';
    if (ex < -4 || ex >= sciAt) {
        out[k++] = d[0];
        if (nd > 1) { out[k++] = '.'; for (int i = 1; i < nd; ++i) out[k++] = d[i]; }
        k += snprintf(out + k, (size_t)(cap - k), "e%c%02d", ex < 0 ? '-' : '+', ex < 0 ? -ex : ex);
    } else if (ex < 0) {
        out[k++] = '0'; out[k++] = '.';
        for (int i = 0; i < -ex - 1; ++i) out[k++] = '0';
        for (int i = 0; i < nd; ++i) out[k++] = d[i];
        out[k] = 0;
    } else {
        for (int i = 0; i <= ex; ++i) out[k++] = i < nd ? d[i] : '0';
        if (nd > ex + 1) { out[k++] = '.'; for (int i = ex + 1; i < nd; ++i) out[k++] = d[i]; }
        out[k] = 0;
    }
    return k;
}

// Is there a `k`-digit decimal that reads back as `v`? Only the NEAREST one and its two neighbours can: the values
// that read back as `v` are an interval around it, which holds the nearest k-digit decimal if it holds any. The one
// exception is a power of two (`lopsided`), whose gap below is half the gap above, so the neighbour on the wide side
// may be in while the nearest, on the narrow side, is not; only there are the neighbours tried, from integer
// arithmetic on the digits (printf can only print the BINARY value, which is `v` again). The `%.{k-1}e` text is
// itself what strtod reads, so the common try is one format and one parse. Writes the first that reads back (the
// nearest first) when `out`, and returns its length; 0 when none does.
static inline int kama__fmt_float_try(char* out, int cap, double v, int f32, int k, int sciAt, int lopsided) {
    KAMA__STDIO_DECLS
    char e[48];
    snprintf(e, sizeof e, "%.*e", k - 1, v);                  // [-]d.ddd…e±XX — exactly k significant digits
    const int neg = e[0] == '-';
    const char* q = e + neg;
    unsigned long long m = 0;
    for (; *q && *q != 'e'; ++q) if (*q >= '0' && *q <= '9') m = m * 10ull + (unsigned long long)(*q - '0');
    int ex = 0, exNeg = 0;
    if (*q == 'e') { ++q; if (*q == '-' || *q == '+') { exNeg = *q == '-'; ++q; } while (*q >= '0' && *q <= '9') ex = ex * 10 + (*q++ - '0'); }
    if (exNeg) ex = -ex;
    // At P digits (17 / 9) the nearest decimal ALWAYS reads back — that is what P is — so it is not parsed.
    if (k == (f32 ? 9 : 17) || kama__float_reads_back(e, v, f32)) return out ? kama__fmt_float_render(out, cap, neg, m, k, ex, sciAt) : 1;
    if (!lopsided) return 0;
    unsigned long long lo = 1;                                  // [10^(k-1), 10^k): the k-digit mantissas
    for (int i = 0; i < k - 1; ++i) lo *= 10ull;
    const unsigned long long hi = lo * 10ull;
    for (int step = 1; step < 3; ++step) {
        unsigned long long m2; int ex2 = ex;
        if (step == 1) { m2 = m + 1ull; if (m2 == hi) { m2 = lo; ex2 = ex + 1; } }               // 9.99… + 1 = 1.00…e+1
        else           { m2 = m - 1ull; if (m2 < lo) { m2 = m2 * 10ull + 9ull; ex2 = ex - 1; } }  // 1.00… - 1 = 9.99…e-1
        char cand[48];
        snprintf(cand, sizeof cand, "%s%llue%d", neg ? "-" : "", m2, ex2 - (k - 1));
        if (kama__float_reads_back(cand, v, f32)) return out ? kama__fmt_float_render(out, cap, neg, m2, k, ex2, sciAt) : 1;
    }
    return 0;
}

// NaN, the infinities and zero, spelled by kama: the C libraries disagree (UCRT writes a NaN `-nan(ind)` or `nan(snan)`,
// glibc `-nan`), and kama's `parse` reads neither payload form back. `nan` for EVERY NaN, whatever its sign bit or
// payload: a NaN's sign is the hardware's choice (x86 makes 0/0 negative, ARM positive), so a printed one would differ
// by machine, which is why Rust, Go and Python print none. `inf`/`-inf` (`+inf` under `plus`), and `0`/`-0`. Written to
// `out` NUL-terminated as snprintf would, returning the word's length; 0 for any other value.
static inline int kama__fmt_float_word(char* out, int cap, double v, int plus) {
    const char* w;
    if (v != v) w = "nan";
    else if (v - v != 0.0) w = v < 0.0 ? "-inf" : (plus ? "+inf" : "inf");
    else if (v == 0.0) { uint64_t b; __builtin_memcpy(&b, &v, sizeof b); w = (b >> 63) ? "-0" : "0"; }
    else return 0;
    int n = 0;
    for (; w[n]; ++n) if (n + 1 < cap) out[n] = w[n];
    if (cap > 0) out[n < cap ? n : cap - 1] = '\0';
    return n;
}

// The SHORTEST decimal that reads back as `v` — the fewest significant digits, and among decimals that short the
// nearest (ties to even, as printf rounds) — in printf's `%g` style (`0.1`, `1e+16`, `nan`, `-inf`), written to
// `out`; returns its length. Rust, Go, JavaScript, Python and PostgreSQL all print this; `%.17g` printed `0.1` as
// `0.10000000000000001`. Exact, by search rather than Ryu. "Some k-digit decimal reads back" only
// becomes true as k grows (pad a shorter one with a zero), so the fewest digits are a binary search over k, up to
// P, which always reads back (17 for float64, 9 for float32). A NORMAL value starts at D (15 / 6, DBL_DIG /
// FLT_DIG): every decimal that short reads back, and the values that read back as `v` lie closer to it than half a
// D-digit step, so rounding `v` to D digits lands on its shortest form whenever that is D digits or fewer. A
// subnormal has fewer bits and a wider interval, and can need as little as one digit (`5e-324`), so it searches
// from 1. Scientific when the exponent is below -4 or at least D — `%.15g`'s rule, and PostgreSQL's for float8
// (FLT_DIG's for float4). Checked against Python's `repr` for float64 and an exact rational reference for float32.
// NaN, the infinities and zero are kama__fmt_float_word's, never the C library's.
static inline int kama__fmt_float_shortest(char* out, int cap, double v, int f32) {
    KAMA__STDIO_DECLS
    const int P = f32 ? 9 : 17, D = f32 ? 6 : 15;
    if (v != v || v - v != 0.0 || v == 0.0) return kama__fmt_float_word(out, cap, v, 0);
    int normal, lopsided;
    if (f32) {
        const float fv = (float)v; uint32_t b; kama_copy(&b, &fv, sizeof b);
        const uint32_t expo = (b >> 23) & 0xFFu;
        normal = expo != 0;
        lopsided = (b & 0x7FFFFFu) == 0 && expo > 1;          // a power of two above the smallest normal
    } else {
        uint64_t b; kama_copy(&b, &v, sizeof b);
        const uint64_t expo = (b >> 52) & 0x7FFull;
        normal = expo != 0;
        lopsided = (b & 0xFFFFFFFFFFFFFull) == 0 && expo > 1;
    }
    int lo = 1;
    if (normal) {
        const int n = kama__fmt_float_try(out, cap, v, f32, D, D, lopsided);
        if (n) return n;
        lo = D + 1;
    }
    int hiK = P;
    while (lo < hiK) {
        const int mid = (lo + hiK) / 2;
        if (kama__fmt_float_try((char*)0, cap, v, f32, mid, D, lopsided)) hiK = mid; else lo = mid + 1;
    }
    const int n = kama__fmt_float_try(out, cap, v, f32, hiK, D, lopsided);
    return n ? n : snprintf(out, (size_t)cap, "%.*g", P, v);
}

// float64 -> fresh heap-owned kama_string: the shortest decimal that reads back as `v` (kama__fmt_float_shortest).
static inline kama_string kama_fmt_f64(double v) {
    char buf[48];
    int n = kama__fmt_float_shortest(buf, (int)sizeof buf, v, 0);
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
}

// float32 -> fresh heap-owned kama_string: the shortest decimal that reads back as `v` AS A float32.
static inline kama_string kama_fmt_f32(float v) {
    char buf[48];
    int n = kama__fmt_float_shortest(buf, (int)sizeof buf, (double)v, 1);
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
}

// UTF-8 encode a single Unicode scalar (codepoint) -> fresh heap-owned kama_string of 1–4 bytes. The
// inverse of the prelude `Chars` decoder. A surrogate (0xD800..0xDFFF) or out-of-range value yields the
// U+FFFD replacement character rather than emitting ill-formed UTF-8.
static inline kama_string kama_fmt_char(uint32_t cp) {
    unsigned char b[4]; int n;
    if (cp <= 0x7Fu) { b[0] = (unsigned char)cp; n = 1; }
    else if (cp <= 0x7FFu) { b[0] = (unsigned char)(0xC0u | (cp >> 6)); b[1] = (unsigned char)(0x80u | (cp & 0x3Fu)); n = 2; }
    else if ((cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) { cp = 0xFFFDu; b[0] = (unsigned char)(0xE0u | (cp >> 12)); b[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu)); b[2] = (unsigned char)(0x80u | (cp & 0x3Fu)); n = 3; }
    else if (cp <= 0xFFFFu) { b[0] = (unsigned char)(0xE0u | (cp >> 12)); b[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu)); b[2] = (unsigned char)(0x80u | (cp & 0x3Fu)); n = 3; }
    else { b[0] = (unsigned char)(0xF0u | (cp >> 18)); b[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu)); b[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu)); b[3] = (unsigned char)(0x80u | (cp & 0x3Fu)); n = 4; }
    return kama_string_from_raw(b, 0, (int32_t)n);
}

// Formattable-specifier `flags` bitmask shared by the width/precision helpers below: bit0 zero-pad, bit1
// left-align (`-`), bit2 force a leading `+` on non-negatives. Assembled into a printf conversion — `0` is
// dropped when left-aligning (printf makes `-` win), matching C semantics. `+` is only emitted for the signed
// helpers (it is a no-op / ill-formed for `%u`).
#define KAMA_FMT_ZERO 1
#define KAMA_FMT_LEFT 2
#define KAMA_FMT_PLUS 4
// Write the flag chars for `%[-][+][0]` into `f` (after a leading '%' the caller already placed); `allowPlus`
// gates the `+` for unsigned conversions. Returns the number of chars written.
static inline int kama_fmt_flagchars(char* f, int32_t flags, int allowPlus) {
    int i = 0;
    if (flags & KAMA_FMT_LEFT) f[i++] = '-';
    if (allowPlus && (flags & KAMA_FMT_PLUS)) f[i++] = '+';
    if ((flags & KAMA_FMT_ZERO) && !(flags & KAMA_FMT_LEFT)) f[i++] = '0';
    return i;
}

// Fixed-precision float -> fresh heap-owned kama_string (the `${x:.N}` / `${x:W.N}` interpolation specifiers,
// with optional `+`/`-`/`0` flags). `prec` is clamped to [0,64] and `width` to [0,256]. `snprintf` is declared
// at block scope so this stays `<stdio.h>`-free (the same pattern as kama_fmt_f64). Buffer covers width 256.
// NaN and the infinities are kama__fmt_float_word's, space-padded to `width` (a `0` flag has no digits to pad, so it
// is ignored there, as C and Rust ignore it), with `+` only on an infinity.
static inline kama_string kama_fmt_f64_prec(double v, int32_t prec, int32_t width, int32_t flags) {
    KAMA__STDIO_DECLS
    if (prec < 0) prec = 0; if (prec > 64) prec = 64;
    if (width < 0) width = 0; if (width > 256) width = 256;
    char buf[512];
    int n = 0;
    if (v != v || v - v != 0.0) {
        char w[8];
        int wn = kama__fmt_float_word(w, (int)sizeof w, v, (flags & KAMA_FMT_PLUS) != 0);
        int pad = (int)width > wn ? (int)width - wn : 0;
        for (; !(flags & KAMA_FMT_LEFT) && n < pad; ++n) buf[n] = ' ';
        for (int i = 0; i < wn; ++i) buf[n++] = w[i];
        for (; (flags & KAMA_FMT_LEFT) && pad > 0; --pad) buf[n++] = ' ';
        return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
    }
    char fmt[12]; int fi = 0; fmt[fi++] = '%';
    fi += kama_fmt_flagchars(fmt + fi, flags, 1);
    fmt[fi++] = '*'; fmt[fi++] = '.'; fmt[fi++] = '*'; fmt[fi++] = 'f'; fmt[fi] = '\0';
    n = snprintf(buf, sizeof buf, fmt, (int)width, (int)prec, v);
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
}

// Decimal integer, minimum field width + `+`/`-`/`0` flags (the `${n:W}` / `${n:0W}` / `${n:+W}` specifiers).
// `width` is clamped to [0,256]; signed vs unsigned pick `lld`/`llu` (the `u` helper never emits `+`). The
// zero-pad keeps the sign ahead of the zeros (printf `%+0*lld`). Block-scope `snprintf` keeps this stdio-free.
static inline kama_string kama_fmt_i64_width(int64_t v, int32_t width, int32_t flags) {
    KAMA__STDIO_DECLS
    if (width < 0) width = 0; if (width > 256) width = 256;
    char fmt[12]; int fi = 0; fmt[fi++] = '%';
    fi += kama_fmt_flagchars(fmt + fi, flags, 1);
    fmt[fi++] = '*'; fmt[fi++] = 'l'; fmt[fi++] = 'l'; fmt[fi++] = 'd'; fmt[fi] = '\0';
    char buf[300];
    int n = snprintf(buf, sizeof buf, fmt, (int)width, (long long)v);
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
}
static inline kama_string kama_fmt_u64_width(uint64_t v, int32_t width, int32_t flags) {
    KAMA__STDIO_DECLS
    if (width < 0) width = 0; if (width > 256) width = 256;
    char fmt[12]; int fi = 0; fmt[fi++] = '%';
    fi += kama_fmt_flagchars(fmt + fi, flags, 0);
    fmt[fi++] = '*'; fmt[fi++] = 'l'; fmt[fi++] = 'l'; fmt[fi++] = 'u'; fmt[fi] = '\0';
    char buf[300];
    int n = snprintf(buf, sizeof buf, fmt, (int)width, (unsigned long long)v);
    if (n < 0) n = 0;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n);
}

// Integer rendered in a non-decimal base -> fresh heap-owned kama_string (the `${n:0x}` / `${n:x}` etc.
// interpolation specifiers). `v` is masked to `width_bits` (8/16/32/64) first, so the value is shown as the
// unsigned bit pattern of its declared width — a signed negative round-trips (`${x:0x}` on `-1i8` -> `0xff`).
// `base` is 16/8/2; `upper` uppercases the hex digits; `prefix` emits the matching `0x`/`0o`/`0b` marker so
// the output is itself a valid Kama literal. A base-16 uint64 is at most 16 digits + a 2-char prefix.
// `pad` is a minimum field width (0 = none) and `flags` the same `KAMA_FMT_*` bits the decimal path takes:
// ZERO pads the digit run with `0`s AFTER the prefix (`${n:08x}` -> `000000ff`, and with the echoed prefix
// `0x000000ff`), LEFT pads with spaces on the right, otherwise spaces on the left — printf's rules for `%#08x`.
// PLUS is never passed: a base shows an unsigned bit pattern, which has no sign. The buffer covers the
// emitter's width clamp (256) plus 16 digits and a prefix.
static inline kama_string kama_fmt_u64_radix(uint64_t v, int32_t base, int32_t width_bits, int32_t upper, int32_t prefix,
                                             int32_t pad, int32_t flags) {
    if (width_bits > 0 && width_bits < 64) v &= ((uint64_t)1 << width_bits) - 1u;
    const char* digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[64]; int t = 0;
    if (v == 0) tmp[t++] = '0';
    while (v) { tmp[t++] = digs[(int)(v % (uint64_t)base)]; v /= (uint64_t)base; }
    if (pad < 0) pad = 0;
    if (pad > 256) pad = 256;
    char buf[280]; int i = 0;
    const int plen = prefix ? 2 : 0;
    const int body = plen + t;
    const int fill = pad > body ? pad - body : 0;
    if (!(flags & KAMA_FMT_LEFT) && !(flags & KAMA_FMT_ZERO)) for (int k = 0; k < fill; ++k) buf[i++] = ' ';
    if (prefix) {
        buf[i++] = '0';
        buf[i++] = (base == 16) ? (upper ? 'X' : 'x') : (base == 8 ? 'o' : 'b');
    }
    if (!(flags & KAMA_FMT_LEFT) && (flags & KAMA_FMT_ZERO)) for (int k = 0; k < fill; ++k) buf[i++] = '0';
    while (t) buf[i++] = tmp[--t];
    if (flags & KAMA_FMT_LEFT) for (int k = 0; k < fill; ++k) buf[i++] = ' ';
    return kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)i);
}

// Amortized-growth append of `n` bytes onto an owned kama_string buffer used as a builder — the backing of
// the prelude `Formatter`. Repeated appends double the capacity, so building a string is amortized O(1) per
// byte (unlike `kama_string__concat`, which reallocates the WHOLE string every call → O(n²) for a chain). A
// fresh/empty buffer (`cap==0`, possibly a borrowed literal) is upgraded to a heap allocation on first push;
// an existing heap buffer (`cap>0`) is `realloc`-grown. The result stays a well-formed `kama_string` (NUL
// terminated, `cap>len`), so ordinary string RAII frees it — the `Formatter` needs no custom destructor.
static inline void kama_str_push(kama_string* s, const kama_string* add) {
    size_t n = add->kama_len;
    if (n == 0) return;
    size_t need = s->kama_len + n + 1;                         // +1 for the NUL
    if (s->kama_cap == 0 || need > s->kama_cap) {
        size_t ncap = s->kama_cap ? s->kama_cap : 16;
        while (ncap < need) ncap *= 2;
        char* nb = kama__str_alloc(ncap);
        if (s->kama_len) kama_copy(nb, s->kama_data, s->kama_len);
        if (s->kama_cap) kama_free(s->kama_data, s->kama_cap, 1);       // free the old heap buffer; a cap==0 literal isn't freed
        s->kama_data = nb; s->kama_cap = ncap;
    }
    kama_copy(s->kama_data + s->kama_len, add->kama_data, n);
    s->kama_len += n;
    s->kama_data[s->kama_len] = '\0';
}

// Move a builder's buffer OUT as an owned string, leaving the field empty (`{NULL,0,0}` — a safe no-op to
// drop). The zero-copy `Formatter.finish`: it hands off the accumulated heap buffer rather than copying it.
// An untouched buffer is still the empty literal (`cap==0`), which transfers harmlessly as a borrowed "".
static inline kama_string kama_str_take(kama_string* s) {
    kama_string r = *s;
    s->kama_data = NULL; s->kama_len = 0; s->kama_cap = 0;
    return r;
}

// User-triggerable trap for `panic(msg: …)` and a failed `assert(cond: …)` with no location: the runtime's own
// fatal conditions (out of memory, a bad copy range). Writes "kama: panic: <msg>" to stderr, runs the hook and
// `abort()`s — the same path as every trap. Never returns.
static inline KAMA_NORETURN void kama_panic(kama_string msg) {
#if defined(KAMA_TARGET_EMBEDDED)
    // Freestanding: no stderr, no `abort`. Route through the overridable weak hook (see kama_bounds_fail).
    (void)msg;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
#else
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "panic: ");
    for (size_t i = 0; i < msg.kama_len && p < cap; ++i) buf[p++] = ((const char*)msg.kama_data)[i];
    kama__fail(buf, sizeof buf, 6, p, 0, 0);
#endif
}

// `copyElements(ptr: d, from: s, count: n)` — the floor's range copy. The compiler lowers it per element type:
// `kama__copy_elements` (one memcpy) when the element copies bit for bit, and otherwise a loop of the element's own
// copy behind `kama__copy_elements_check`. Both preconditions hold in EVERY build, each one comparison against an O(n)
// copy: the count is not negative, and the ranges do not overlap — the destination is storage nobody owns, so an
// overlap would overwrite source elements that are still live, and no order of copying makes that right for an
// element with a destructor. Compared as integers: relational operators on pointers into different objects are
// undefined in C, and "different objects" is exactly the case being asked about.
static inline void kama__copy_elements_check(const void* d, const void* s, ptrdiff_t n, size_t size) {
    static const char neg[] = "copyElements: the count is negative";
    static const char ovl[] = "copyElements: the source and destination ranges overlap";
    if (n < 0) kama_panic(kama_string_lit(neg, sizeof neg - 1));
    const uintptr_t dl = (uintptr_t)d, sl = (uintptr_t)s, bytes = (uintptr_t)n * (uintptr_t)size;
    if (n > 0 && dl < sl + bytes && sl < dl + bytes) kama_panic(kama_string_lit(ovl, sizeof ovl - 1));
}
// `drop(ptr: p, count: n)`'s count, checked in every build like `copyElements`'s.
static inline ptrdiff_t kama__drop_count(ptrdiff_t n) {
    static const char neg[] = "drop: the count is negative";
    if (n < 0) kama_panic(kama_string_lit(neg, sizeof neg - 1));
    return n;
}
static inline void kama__copy_elements(void* d, const void* s, ptrdiff_t n, size_t size) {
    kama__copy_elements_check(d, s, n, size);
    if (n > 0) kama_copy(d, s, (size_t)n * size);   // n == 0 may come with a null pointer, which memcpy may not
}

#if defined(KAMA_ALLOC_CHECK)
static inline void kama__alloc_check_fail(size_t n, size_t align, size_t wantN, size_t wantAlign) {
    (void)n; (void)align; (void)wantN; (void)wantAlign;   // a debugger shows them; the message names the rule
    kama_panic(kama_string_lit("allocation check: a block was released with a different size or alignment than it was allocated with", 100));
}
#endif

// A value moved onto the heap for an owning contract handle — `Owned<Error> e = DeError.of(kind: k)`, a primitive into
// an `Owned<Hashable>` — as one expression, so the conversion needs no statement slot (a `?:` arm, a derived reader's
// boundary). A block of the value's own layout holding its bytes; the handle's vtable `__dtor` drops the value and
// releases the block with that same layout. Infallible: out of memory is kama's panic.
static inline void* kama_box_value(const void* v, size_t n, size_t align) {
    void* p = kama_alloc(n, align);
    if (!p) kama_panic(kama_string_lit("out of memory", 13));
    kama_copy(p, v, n);
    return p;
}
// The same into a `Shared<I>`: ONE block, the counts and then the value (KR-399), the counts at one strong reference.
// The handle's control block is `kama_ctrl_of` the address returned.
static inline void* kama_box_shared(const void* v, size_t n, size_t align) {
    void* p = kama_head_place(kama_alloc(kama_head_bytes(sizeof(kama_ctrl), n, align), kama_head_align(_Alignof(kama_ctrl), align)),
                              sizeof(kama_ctrl), align);
    if (!p) kama_panic(kama_string_lit("out of memory", 13));
    kama_ctrl_init(kama_ctrl_of(p), 0);
    kama_copy(p, v, n);
    return p;
}
// Both for a value with a destructor, in a program that declares a region: the value is a temporary nobody else holds,
// so when the block cannot be had and the panic will be recovered, it is dropped first (KR-502). Through 0.9.1145 the
// error a derived reader boxed on its way out was left to nobody.
static inline void* kama_box_value_d(void* v, size_t n, size_t align, void (*drop)(void*)) {
    void* p = kama_alloc(n, align);
    if (!p) { if (kama_recovering()) drop(v); kama_panic(kama_string_lit("out of memory", 13)); }
    kama_copy(p, v, n);
    return p;
}
static inline void* kama_box_shared_d(void* v, size_t n, size_t align, void (*drop)(void*)) {
    void* p = kama_head_place(kama_alloc(kama_head_bytes(sizeof(kama_ctrl), n, align), kama_head_align(_Alignof(kama_ctrl), align)),
                              sizeof(kama_ctrl), align);
    if (!p) { if (kama_recovering()) drop(v); kama_panic(kama_string_lit("out of memory", 13)); }
    kama_ctrl_init(kama_ctrl_of(p), 0);
    kama_copy(p, v, n);
    return p;
}

// ---- a wake source, by its operations (std::concurrent::Waker, KR-201) ---------------------------------------
// A waker's state (kama_os.h, one per `Poller.waker`) BEGINS with a pointer to these, so a header that must trigger
// one — the channel, on a send that makes its queue non-empty — calls through them and never includes the socket
// and OS headers that know what the waker is. `wake` answers 0, or -1 with errno set.
typedef struct kama_waker_ops {
    int32_t (*wake)(void* w);
    void (*retain)(void* w);
    void (*release)(void* w);
} kama_waker_ops;
static inline int32_t kama_waker_call_wake(void* w) { return (*(const kama_waker_ops* const*)w)->wake(w); }
static inline void kama_waker_call_retain(void* w) { (*(const kama_waker_ops* const*)w)->retain(w); }
static inline void kama_waker_call_release(void* w) { (*(const kama_waker_ops* const*)w)->release(w); }
// What std::concurrent::Waker calls. A wake fails only when the OS is out of the resources to take it (an eventfd or
// a pipe that is full is already set), which kama answers as it answers being out of memory: a panic.
static inline void kama_waker_wake(void* w) {
    if (kama_waker_call_wake(w) != 0) kama_panic(kama_string_lit("Waker.wake: the OS could not take the signal", 44));
}
static inline void kama_waker_retain(void* w) { kama_waker_call_retain(w); }
static inline void kama_waker_release(void* w) { kama_waker_call_release(w); }

// ---- Serialization graph substrate ------------------------------------------
// The id table / worklist behind the compiler's object-graph walker (a `@generate` type that transitively
// reaches a `Shared`/`Weak` — see `reachesPointer`). Pure C on purpose: the compiler's own graph machinery
// cannot lean on `std::collections`, because a collection is itself serializable and the dependency would
// be circular. The ENVELOPE is not here — the walker frames `{objects: [{id, type, value}], root}` in the
// ordinary `Serializer`/`Deserializer` token vocabulary, so every backend carries a graph. This holds only
// the two things tokens cannot: identity dedup, and a heterogeneous node list in id order.
//
// Nodes are identified by a compile-time `type_id` (its index in the program's closed set of node types),
// never by a function pointer: both passes dispatch through an emitted switch on it, so there is no jump
// table to keep in sync and no runtime type registry. Inert unless a program actually serializes a graph.

// An open-addressing uint64->uint64 map (linear probing, power-of-two capacity), used write-side as
// pointee-address -> id and read-side as id -> slot. Key 0 is the empty sentinel — safe because an interned
// address is never null and ids start at 1, so 0 is never a live key.
typedef struct kama_gmap {
    uint64_t* keys;   // 0 == empty slot
    uint64_t* vals;
    size_t    kama_cap;    // power of two, or 0 when unallocated
    size_t    kama_len;    // live entries
} kama_gmap;

static inline void kama_gmap_init(kama_gmap* m) { m->keys = NULL; m->vals = NULL; m->kama_cap = 0; m->kama_len = 0; }
static inline void kama_gmap_free(kama_gmap* m) {
    kama_free(m->keys, m->kama_cap * sizeof(uint64_t), _Alignof(uint64_t)); kama_free(m->vals, m->kama_cap * sizeof(uint64_t), _Alignof(uint64_t));
    kama_gmap_init(m);
}

// splitmix64's finalizer.
static inline uint64_t kama_gmap_hash(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static inline void kama_gmap_put(kama_gmap* m, uint64_t k, uint64_t v);   // fwd — rehash reinserts via put

// Both tables are drawn before the map changes, so one that cannot be leaves the map as it was, and whole.
static inline void kama_gmap_grow(kama_gmap* m, size_t newcap) {
    uint64_t* keys = (uint64_t*)kama_alloc_zeroed(newcap * sizeof(uint64_t), _Alignof(uint64_t));
    if (!keys) kama_panic(kama_string_lit("out of memory", 13));
    uint64_t* vals = (uint64_t*)kama_alloc_zeroed(newcap * sizeof(uint64_t), _Alignof(uint64_t));
    if (!vals) { kama_free(keys, newcap * sizeof(uint64_t), _Alignof(uint64_t)); kama_panic(kama_string_lit("out of memory", 13)); }
    kama_gmap old = *m;
    m->keys = keys; m->vals = vals; m->kama_cap = newcap; m->kama_len = 0;
    for (size_t i = 0; i < old.kama_cap; ++i)
        if (old.keys[i] != 0) kama_gmap_put(m, old.keys[i], old.vals[i]);
    kama_free(old.keys, old.kama_cap * sizeof(uint64_t), _Alignof(uint64_t)); kama_free(old.vals, old.kama_cap * sizeof(uint64_t), _Alignof(uint64_t));
}

// Insert or overwrite. Grows at ~0.7 load. A 0 key is the empty sentinel and is never inserted by the
// walker (addresses and ids are both nonzero), so no guard is needed.
static inline void kama_gmap_put(kama_gmap* m, uint64_t k, uint64_t v) {
    if (m->kama_cap == 0)                             kama_gmap_grow(m, 8);
    else if ((m->kama_len + 1) * 10 >= m->kama_cap * 7)    kama_gmap_grow(m, m->kama_cap * 2);
    size_t mask = m->kama_cap - 1;
    size_t i = (size_t)kama_gmap_hash(k) & mask;
    while (m->keys[i] != 0) {
        if (m->keys[i] == k) { m->vals[i] = v; return; }   // overwrite existing
        i = (i + 1) & mask;
    }
    m->keys[i] = k; m->vals[i] = v; m->kama_len++;
}

// Look up `k`; on hit store its value in *out and return 1, else 0.
static inline int kama_gmap_get(const kama_gmap* m, uint64_t k, uint64_t* out) {
    if (m->kama_cap == 0) return 0;
    size_t mask = m->kama_cap - 1;
    size_t i = (size_t)kama_gmap_hash(k) & mask;
    while (m->keys[i] != 0) {
        if (m->keys[i] == k) { *out = m->vals[i]; return 1; }
        i = (i + 1) & mask;
    }
    return 0;
}

// WRITE side. Objects are BORROWED — the caller's root handle keeps the live graph alive across a read-only
// traversal, so this owns nothing but its own arrays. `intern` is called during pass 1 (discovery, which
// grows the list under the loop) and again during pass 2 (write), where every address is already present.
#define KAMA_SER_GRAPH_NONE ((size_t)-1)
typedef struct kama_ser_graph {
    kama_gmap ids;      // pointee address -> id (1-based)
    void**    objs;     // node object pointers, in id order
    uint32_t* types;    // parallel: each node's compile-time type id
    size_t    kama_len, kama_cap;
    // KR-559: the table is written in an order where every node comes after each node its `Shared` edges reach, so a
    // reader resolves a strong edge as it reads it, to a node it has read whole. Discovery records each strong edge of
    // the node it is visiting (`cur`, KAMA_SER_GRAPH_NONE outside a visit); kama_ser_graph_order turns them into `ord`.
    size_t    cur;
    size_t*   esrc;     // the strong edges, by node index: esrc[i] reaches edst[i]
    size_t*   edst;
    size_t    elen, ecap;
    size_t*   ord;      // the write order, by node index, once made
    size_t    ocap;
} kama_ser_graph;

static inline void kama_ser_graph_init(kama_ser_graph* g) {
    kama_gmap_init(&g->ids); g->objs = NULL; g->types = NULL; g->kama_len = 0; g->kama_cap = 0;
    g->cur = KAMA_SER_GRAPH_NONE; g->esrc = NULL; g->edst = NULL; g->elen = 0; g->ecap = 0; g->ord = NULL; g->ocap = 0;
}
static inline void kama_ser_graph_free(kama_ser_graph* g) {
    kama_gmap_free(&g->ids); kama_free(g->ord, g->ocap * sizeof(size_t), _Alignof(size_t)); g->ocap = 0;
    kama_free(g->objs, g->kama_cap * sizeof(void*), _Alignof(void*)); kama_free(g->types, g->kama_cap * sizeof(uint32_t), _Alignof(uint32_t));
    kama_free(g->esrc, g->ecap * sizeof(size_t), _Alignof(size_t)); kama_free(g->edst, g->ecap * sizeof(size_t), _Alignof(size_t));
    g->objs = NULL; g->types = NULL; g->kama_len = 0; g->kama_cap = 0;
    g->esrc = NULL; g->edst = NULL; g->elen = 0; g->ecap = 0; g->ord = NULL; g->cur = KAMA_SER_GRAPH_NONE;
}
// Return the existing id for `addr`, or append a new node and return its fresh 1-based id.
static inline uint64_t kama_ser_graph_intern(kama_ser_graph* g, uint64_t addr, uint32_t type_id) {
    uint64_t id;
    if (kama_gmap_get(&g->ids, addr, &id)) return id;
    if (g->kama_len == g->kama_cap) {
        size_t nc = g->kama_cap ? g->kama_cap * 2 : 8;
        void**    no = (void**)   kama_alloc(nc * sizeof(void*), _Alignof(void*));
        if (!no) kama_panic(kama_string_lit("out of memory", 13));
        uint32_t* nt = (uint32_t*)kama_alloc(nc * sizeof(uint32_t), _Alignof(uint32_t));
        if (!nt) { kama_free(no, nc * sizeof(void*), _Alignof(void*)); kama_panic(kama_string_lit("out of memory", 13)); }
        for (size_t i = 0; i < g->kama_len; ++i) { no[i] = g->objs[i]; nt[i] = g->types[i]; }
        kama_free(g->objs, g->kama_cap * sizeof(void*), _Alignof(void*)); kama_free(g->types, g->kama_cap * sizeof(uint32_t), _Alignof(uint32_t));
        g->objs = no; g->types = nt; g->kama_cap = nc;
    }
    g->objs[g->kama_len] = (void*)(uintptr_t)addr; g->types[g->kama_len] = type_id; g->kama_len++;
    id = (uint64_t)g->kama_len;                                  // 1-based: the root is 1
    kama_gmap_put(&g->ids, addr, id);
    return id;
}
// A `Shared` edge: interned as any edge is, and recorded as the visited node's when discovery is visiting one.
static inline uint64_t kama_ser_graph_intern_strong(kama_ser_graph* g, uint64_t addr, uint32_t type_id) {
    const uint64_t id = kama_ser_graph_intern(g, addr, type_id);
    if (g->cur == KAMA_SER_GRAPH_NONE) return id;
    if (g->elen == g->ecap) {
        size_t nc = g->ecap ? g->ecap * 2 : 16;
        size_t* ns = (size_t*)kama_alloc(nc * sizeof(size_t), _Alignof(size_t));
        if (!ns) kama_panic(kama_string_lit("out of memory", 13));
        size_t* nd = (size_t*)kama_alloc(nc * sizeof(size_t), _Alignof(size_t));
        if (!nd) { kama_free(ns, nc * sizeof(size_t), _Alignof(size_t)); kama_panic(kama_string_lit("out of memory", 13)); }
        for (size_t i = 0; i < g->elen; ++i) { ns[i] = g->esrc[i]; nd[i] = g->edst[i]; }
        kama_free(g->esrc, g->ecap * sizeof(size_t), _Alignof(size_t)); kama_free(g->edst, g->ecap * sizeof(size_t), _Alignof(size_t));
        g->esrc = ns; g->edst = nd; g->ecap = nc;
    }
    g->esrc[g->elen] = g->cur; g->edst[g->elen] = (size_t)(id - 1); g->elen++;
    return id;
}
// The write order: a depth-first walk over the strong edges, each node written once every node it reaches is. Answers 0
// when the strong edges make a cycle, which no read can rebuild (each node would have to be read before the other).
static inline int kama_ser_graph_order(kama_ser_graph* g) {
    const size_t n = g->kama_len, n1 = n ? n : 1, e1 = g->elen ? g->elen : 1;
    size_t* ord = (size_t*)kama_alloc(n1 * sizeof(size_t), _Alignof(size_t));
    if (!ord) kama_panic(kama_string_lit("out of memory", 13));
    g->ord = ord; g->ocap = n1;   // the table's own from here: kama_ser_graph_free returns it
    size_t* at  = (size_t*)kama_alloc_zeroed((n + 1) * sizeof(size_t), _Alignof(size_t));   // at[v]..at[v+1]: v's edges in `to`
    size_t* to  = (size_t*)kama_alloc(e1 * sizeof(size_t), _Alignof(size_t));
    size_t* stk = (size_t*)kama_alloc(n1 * sizeof(size_t), _Alignof(size_t));   // fill cursors, then the path
    size_t* nxt = (size_t*)kama_alloc(n1 * sizeof(size_t), _Alignof(size_t));   // each node's next edge
    uint8_t* st = (uint8_t*)kama_alloc_zeroed(n1, 1);                           // 0 unseen, 1 on the path, 2 written
    if (!at || !to || !stk || !nxt || !st) {
        if (at) kama_free(at, (n + 1) * sizeof(size_t), _Alignof(size_t));
        if (to) kama_free(to, e1 * sizeof(size_t), _Alignof(size_t));
        if (stk) kama_free(stk, n1 * sizeof(size_t), _Alignof(size_t));
        if (nxt) kama_free(nxt, n1 * sizeof(size_t), _Alignof(size_t));
        if (st) kama_free(st, n1, 1);
        kama_panic(kama_string_lit("out of memory", 13));
    }
    for (size_t e = 0; e < g->elen; e++) at[g->esrc[e] + 1]++;
    for (size_t v = 0; v < n; v++) at[v + 1] += at[v];
    for (size_t v = 0; v < n; v++) stk[v] = at[v];
    for (size_t e = 0; e < g->elen; e++) to[stk[g->esrc[e]]++] = g->edst[e];
    size_t k = 0;
    int ok = 1;
    for (size_t s = 0; s < n && ok; s++) {
        if (st[s]) continue;
        size_t top = 0;
        stk[top++] = s; st[s] = 1; nxt[s] = at[s];
        while (top) {
            const size_t v = stk[top - 1];
            if (nxt[v] < at[v + 1]) {
                const size_t w = to[nxt[v]++];
                if (st[w] == 1) { ok = 0; break; }   // back on the path: a strong cycle
                if (st[w] == 0) { st[w] = 1; nxt[w] = at[w]; stk[top++] = w; }
            } else { st[v] = 2; ord[k++] = v; top--; }
        }
    }
    kama_free(st, n1, 1); kama_free(nxt, n1 * sizeof(size_t), _Alignof(size_t)); kama_free(stk, n1 * sizeof(size_t), _Alignof(size_t));
    kama_free(to, e1 * sizeof(size_t), _Alignof(size_t)); kama_free(at, (n + 1) * sizeof(size_t), _Alignof(size_t));
    return ok;
}
static inline size_t   kama_ser_graph_count(const kama_ser_graph* g)          { return g->kama_len; }
static inline void*    kama_ser_graph_obj(const kama_ser_graph* g, size_t i)  { return g->objs[i]; }
static inline uint32_t kama_ser_graph_type(const kama_ser_graph* g, size_t i) { return g->types[i]; }

// READ side. A SHELL is a node allocated and filled by pass 1. A `Shared` edge names an entry read before it (KR-559),
// so pass 1 resolves it as it reads it, to a node it holds whole; a `Weak` edge's id is stashed in the handle's own
// pointer slot with a NULL control block (its dtor, copy and `tryUpgrade` guard on that: it upgrades to nothing until
// the read ends) and wired in pass 2. The walker holds each shell with one construction-strong reference and drops it on
// the way out, so a node no live edge reaches is freed with the walker, and since no read builds a strong cycle, a forged
// wire cannot leak.
// `held`: its node's pass 1 ended with every field holding a value — a node whose read stopped drops what it held
// itself and holds nothing. A held node is whole: every `Shared` it holds holds a held node, so its destructor may run
// when a read fails (the constructor rule, KR-526).
typedef struct kama_de_box { void* ptr; kama_ctrl* kama_ctrl; uint32_t type_id; uint8_t held; } kama_de_box;

typedef struct kama_de_graph {
    kama_gmap     byid;    // wire id -> slot+1 into `boxes`
    kama_de_box** boxes;   // shells in READ order (which is also `order`'s order)
    uint64_t*     order;   // parallel: each shell's wire id
    size_t        kama_len, kama_cap;
    int           failed;  // sticky, walker-side: the reader has its own flag
    int           code;    // a DeErrorKind tag, translated at the boundary by emitted C
    kama_string   at;      // where the walker's failure is — a key it names or a field a node was missing — "" for none
    // KR-558: the first failure as the `Owned<Error>` a read built for it, returned whole at the boundary — a nested
    // value's own error, an enum's unknown case — or, once a field names it, the walker's (`code`, `at`) boxed. NULL for
    // none. Owned by the graph, so the emitted C that reports it or drops it (a failed read's boundary, a recovered panic).
    struct { void* kama_obj; const void* kama_vtbl; } err;   // an `Owned<Error>`, as its two words
} kama_de_graph;

static inline void kama_de_graph_init(kama_de_graph* g) {
    kama_gmap_init(&g->byid); g->boxes = NULL; g->order = NULL; g->kama_len = 0; g->kama_cap = 0;
    g->failed = 0; g->code = 0; g->at = kama_string_lit("", 0); g->err.kama_obj = NULL; g->err.kama_vtbl = NULL;
}
// The FIRST failure is the one a read reports: what follows it is fallout (pass 2 wires what pass 1 never read, and finds
// its edges unresolved). Through 0.9.1006 a later failure overwrote the code, so a forged class inside a node was reported
// as the `UnresolvedReference` it left behind.
static inline void kama_de_graph_fail(kama_de_graph* g, int code) { if (!g->failed) { g->failed = 1; g->code = code; } }
// ...naming the field it is about. The graph owns the `at` it takes (a literal, or a key's name the reader copied), so a
// caller handing it a copy asks first whether it has failed.
static inline void kama_de_graph_fail_at(kama_de_graph* g, int code, kama_string at) {
    if (!g->failed) { g->failed = 1; g->code = code; g->at = at; }
}

// A table id may appear once; id 0 and a repeat are both a forged wire. Returns 0 when the shell was NOT
// taken (the caller drops it), 1 when enrolled. Every allocation comes before the shell is stored: one that panics
// leaves the shell its caller's alone, which is what a recovered panic drops (KR-502).
static inline int kama_de_graph_enroll(kama_de_graph* g, uint64_t id, kama_de_box* b, int dup_code) {
    uint64_t slot;
    if (id == 0 || kama_gmap_get(&g->byid, id, &slot)) { kama_de_graph_fail(g, dup_code); return 0; }
    if (g->kama_len == g->kama_cap) {
        size_t nc = g->kama_cap ? g->kama_cap * 2 : 8;
        kama_de_box** nb = (kama_de_box**)kama_alloc(nc * sizeof(kama_de_box*), _Alignof(kama_de_box*));
        if (!nb) kama_panic(kama_string_lit("out of memory", 13));
        uint64_t*     no = (uint64_t*)    kama_alloc(nc * sizeof(uint64_t), _Alignof(uint64_t));
        if (!no) { kama_free(nb, nc * sizeof(kama_de_box*), _Alignof(kama_de_box*)); kama_panic(kama_string_lit("out of memory", 13)); }
        for (size_t i = 0; i < g->kama_len; ++i) { nb[i] = g->boxes[i]; no[i] = g->order[i]; }
        kama_free(g->boxes, g->kama_cap * sizeof(kama_de_box*), _Alignof(kama_de_box*)); kama_free(g->order, g->kama_cap * sizeof(uint64_t), _Alignof(uint64_t));
        g->boxes = nb; g->order = no; g->kama_cap = nc;
    }
    kama_gmap_put(&g->byid, id, (uint64_t)g->kama_len + 1);      // slot+1, so 0 stays "absent"
    g->boxes[g->kama_len] = b; g->order[g->kama_len] = id; g->kama_len++;
    return 1;
}
static inline kama_de_box* kama_de_graph_lookup(const kama_de_graph* g, uint64_t id) {
    uint64_t slot;
    if (!kama_gmap_get(&g->byid, id, &slot)) return NULL;
    return g->boxes[slot - 1];
}
static inline size_t        kama_de_graph_count(const kama_de_graph* g)         { return g->kama_len; }
static inline kama_de_box*  kama_de_graph_at(const kama_de_graph* g, size_t i)  { return g->boxes[i]; }
static inline void kama_de_graph_free(kama_de_graph* g) {
    kama_gmap_free(&g->byid); kama_free(g->boxes, g->kama_cap * sizeof(kama_de_box*), _Alignof(kama_de_box*)); kama_free(g->order, g->kama_cap * sizeof(uint64_t), _Alignof(uint64_t));
    g->boxes = NULL; g->order = NULL; g->kama_len = 0; g->kama_cap = 0;
}

// MERGE (KR-125). A merge into a value the program already holds must leave it untouched when the input turns out to
// be wrong, and a reader cannot rewind — so each new field value is staged here as it is read, and written into place
// only once the whole input has been read. `kama_merge_end(l, 1)` drops each replaced field's old value and moves the
// staged one in, in read order (a key given twice ends with the second); `kama_merge_end(l, 0)` drops every staged
// value and leaves the target as it was. `drop` is the field type's destructor, or NULL for one that owns nothing.
//
// A map merged PER KEY (KR-136) stages OPERATIONS as well: `apply(dst, val)` puts an entry into the map at `dst` or
// removes one, consuming `val`. They run after every plain write — a put may rehash, and a removal frees, the storage a
// plain write points into — and DEEPEST first, in read order within one depth: a map inside a map's entry is
// written before the outer map moves that entry. `kama_depth` is how many per-key maps the read is inside.
typedef struct kama_merge_entry { void* dst; void* val; size_t size, align; void (*drop)(void*); void (*apply)(void*, void*); size_t depth; } kama_merge_entry;
typedef struct kama_merge_log { kama_merge_entry* e; size_t kama_len, kama_cap; size_t kama_depth; } kama_merge_log;

// Staging takes `v`: when it cannot be staged and the panic will be recovered, `v` is dropped first (KR-502), as the
// caller holds it no longer.
static inline void kama_merge_stage(kama_merge_log* l, void* dst, const void* v, size_t size, size_t align, void (*drop)(void*),
                                    void (*apply)(void*, void*)) {
    if (l->kama_len == l->kama_cap) {
        size_t nc = l->kama_cap ? l->kama_cap * 2 : 8;
        kama_merge_entry* ne = (kama_merge_entry*)kama_alloc(nc * sizeof(kama_merge_entry), _Alignof(kama_merge_entry));
        if (!ne) { if (drop && kama_recovering()) drop((void*)v); kama_panic(kama_string_lit("out of memory", 13)); }
        for (size_t i = 0; i < l->kama_len; ++i) ne[i] = l->e[i];
        kama_free(l->e, l->kama_cap * sizeof(kama_merge_entry), _Alignof(kama_merge_entry));
        l->e = ne; l->kama_cap = nc;
    }
    void* b = kama_alloc(size, align);
    if (!b) { if (drop && kama_recovering()) drop((void*)v); kama_panic(kama_string_lit("out of memory", 13)); }
    kama_copy(b, v, size);
    kama_merge_entry en = { dst, b, size, align, drop, apply, l->kama_depth };
    l->e[l->kama_len++] = en;
}
static inline void kama_merge_put(kama_merge_log* l, void* dst, const void* v, size_t size, size_t align, void (*drop)(void*)) {
    kama_merge_stage(l, dst, v, size, align, drop, NULL);
}
// Was the key at `key` staged for removal from the map at `dst` earlier in this read? A value arriving for it after
// its `null` is a new entry, not a merge into the one being removed. `remove` is that map's removal thunk; `eq` its
// key equality.
static inline int kama_merge_removed(const kama_merge_log* l, void* dst, void (*remove)(void*, void*), const void* key,
                                     int (*eq)(const void*, const void*)) {
    int removed = 0;
    for (size_t i = 0; i < l->kama_len; ++i) {
        const kama_merge_entry* en = &l->e[i];
        if (en->dst != dst || !en->apply) continue;
        if (eq(en->val, key)) removed = en->apply == remove;   // the LAST staged operation on the key decides
    }
    return removed;
}
// Did this read already name the key at `key` for the map at `dst` — put, removed, or merged into (a merge in place
// stages its key as a no-op operation, so it is seen too)? A strict reader refuses a key an object gives twice (KR-359).
static inline int kama_merge_seen(const kama_merge_log* l, void* dst, const void* key, int (*eq)(const void*, const void*)) {
    for (size_t i = 0; i < l->kama_len; ++i) {
        const kama_merge_entry* en = &l->e[i];
        if (en->dst == dst && en->apply && eq(en->val, key)) return 1;
    }
    return 0;
}
// A recovered panic in the middle of a merge rolls its log back (KR-502): the staged values are dropped and the target is
// left as it was, as a merge that fails leaves it. Through 0.9.1145 the log and every value staged in it were left to nobody.
static inline void kama_merge_end(kama_merge_log* l, int commit);
static inline void kama__merge_log_drop(void** e) { if (e[0]) kama_merge_end((kama_merge_log*)e[0], 0); }
static inline void kama_merge_end(kama_merge_log* l, int commit) {
    size_t deepest = 0;
    for (size_t i = 0; i < l->kama_len; ++i) {
        kama_merge_entry* en = &l->e[i];
        if (en->apply) { if (en->depth > deepest) deepest = en->depth; continue; }
        if (commit) { if (en->drop) en->drop(en->dst); kama_copy(en->dst, en->val, en->size); }
        else if (en->drop) en->drop(en->val);
        kama_free(en->val, en->size, en->align);
    }
    for (size_t d = deepest + 1; d-- > 0; ) {
        for (size_t i = 0; i < l->kama_len; ++i) {
            kama_merge_entry* en = &l->e[i];
            if (!en->apply || en->depth != d) continue;
            if (commit) en->apply(en->dst, en->val);   // consumes what `val` holds
            else if (en->drop) en->drop(en->val);
            kama_free(en->val, en->size, en->align);
        }
    }
    kama_free(l->e, l->kama_cap * sizeof(kama_merge_entry), _Alignof(kama_merge_entry));
    l->e = NULL; l->kama_len = 0; l->kama_cap = 0; l->kama_depth = 0;
}

// --- Fatal diagnostics with source location (panic / assert) -----------------
// `panic(msg:)` → "kama: panic: <msg> (file:line)", through the one failure path (kama__fail).
static inline KAMA_NORETURN void kama_panic_at(kama_string msg, const char* file, int line);

// Two accesses to one `Shared` value's storage conflict (KR-211) when they overlap, either may change it, and the new
// one is not made from inside the part the live one handed out. `obj` is the object whose field the new access
// touches: a callee working on what it was handed has its own `this` inside that part, while another path to the
// same storage comes through the container's field, whose object is the container and does not fit inside the part
// — unless the container is nothing but that part (a one-field resource at offset 0, the same bytes), which the
// classes tell apart: the part's own object has the part's class. What a `match` hands its arms is the enum's payload,
// whichever case it holds, and never the container's bytes: the tag comes first. So everything in it is its own (KR-805).
// A window holds its storage against mutation only — reading a place a window is open over is legal, as it is
// statically — while a call handed a field holds it as the call does: a `ref` exclusively, a `const ref` against
// mutation. Traps in every build, as a bounds miss does, naming both sites.
static inline KAMA_NORETURN void kama_access_conflict(const kama_access* live, int modify, const char* file, int line) {
    char m[384]; size_t n = 0;
    // A site built with `release.locations: false` has an empty `at` (KR-548), and the message leaves the site out.
    const int located = !live->at || *live->at;
    const int lent = live->modify & KAMA_ACC_LENT, plain = live->modify & KAMA_ACC_PLAIN;
    const int reader = modify == -2, holds = live->modify & KAMA_ACC_HOLDS;   // `reader`: what a child is about to read
    const char* parts[5] = { lent ? "a `Shared` value is accessed while a child of a `scope` that may write it runs"
                             : plain ? "a `Shared` value is lent to a child of a `scope` while a call holds a place in it"
                             : reader ? "a `Shared` value is lent to a child of a `scope` while a call or a window may write it"
                             : holds ? "a `Shared` value is accessed while a mutation of it is in progress"
                                     : "a `Shared` value is mutated while a borrow into it is live",
                             !located ? "" : lent ? " (lent at " : holds && !reader ? " (begun at " : " (made at ",
                             !located ? "" : live->at ? live->at : "?",
                             !located ? "" : ")",
                             lent ? " — the two would race: use it after the `scope` joins the child"
                             : plain ? " — the two would race: pass the call a copy"
                             : reader ? " — the two would race: lend it once that ends, or lend a copy"
                             : holds ? " — the mutation may free what the access points into"
                                     : " — the mutation may free what the borrow points into" };
    for (int i = 0; i < 5; ++i) for (const char* s = parts[i]; *s && n + 1 < sizeof m; ++s) m[n++] = *s;
    m[n] = 0;
    kama_panic_at(kama_string_lit(m, n), file, line);
}
static inline int kama_access_own(const char* cls, const char* hcls) {   // the part's own object, not what holds it
    return hcls && (*hcls == '*' || (cls && kama_type_name_eq(cls, hcls)));
}
// Out of line: the check every field write of a payload class makes must stay a load and a branch, or a small method
// stops being a leaf and stops being inlined (measured: a two-write `step` called 80M times went 2.4x slower with this
// scan inlined into it).
#if defined(__GNUC__) || defined(__clang__)
__attribute__((cold))
#endif
static KAMA_NOINLINE void kama_access_scan(const void* obj, size_t objLen, const char* ocls, const void* lo, size_t len,
                                           int modify, const char* file, int line) {
    const char* o = (const char*)obj; const char* l = (const char*)lo;
    for (const kama_access* a = kama_accesses.head; a; a = a->next) {
        if (modify <= 0 && (a->modify & KAMA_ACC_FROM))   // a write meets those themselves
            for (const kama_access* b = a->next; b; b = b->next)
                if ((b->modify & KAMA_ACC_WRITES) && l < b->lo + b->len && b->lo < l + len
                    && (!a->hlo || (a->hlo >= b->hlo && a->hlo < b->hlo + b->hlen
                                    && !(b->hlo >= b->lo && b->hlo < b->lo + b->len))))
                    kama_access_conflict(a, modify, file, line);
        if (a->modify & KAMA_ACC_PLAIN) { if (modify != 2 && !(modify == -2 && (a->modify & KAMA_ACC_WRITES))) continue; }
        else if (modify <= 0 && !(a->modify & (modify == -1 ? KAMA_ACC_LENT : modify == -2 ? KAMA_ACC_HOLDS | KAMA_ACC_VIEW
                                               : modify == -3 ? KAMA_ACC_HOLDS | KAMA_ACC_WRITES : KAMA_ACC_HOLDS))) continue;
        if (!(l < a->lo + a->len && a->lo < l + len)) continue;
        if (o >= a->hlo && o + objLen <= a->hlo + a->hlen
            && (objLen < a->hlen || o != a->hlo || kama_access_own(ocls, a->hcls))) continue;
        kama_access_conflict(a, modify, file, line);
    }
}
// Does every open access that touches the object at `obj` hand that object out — its own work, as the conflict rule
// counts it? What a mutating method of a payload class asks once, at entry (KR-211): then none of its writes through
// `this` can conflict, and it runs its fast body. Outside the envelope, two compares.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((cold))
#endif
static KAMA_NOINLINE int kama_access_clean_scan(const void* obj, size_t len, const char* cls) {
    const char* o = (const char*)obj;
    for (const kama_access* a = kama_accesses.head; a; a = a->next) {
        if ((a->modify & KAMA_ACC_PLAIN) || !(o < a->lo + a->len && a->lo < o + len)) continue;
        if (o >= a->hlo && o + len <= a->hlo + a->hlen
            && (len < a->hlen || o != a->hlo || kama_access_own(cls, a->hcls))) continue;
        return 0;
    }
    return 1;
}
static inline int kama_access_clean(const void* obj, size_t len, const char* cls) {
    const char* o = (const char*)obj;
    if (__builtin_expect(!(o < kama_accesses.hi && kama_accesses.lo < o + len), 1)) return 1;
    return kama_access_clean_scan(obj, len, cls);
}
// An instant access: a field write, or with `modify` -1 a plain read where a child may be writing (KR-753). A lend's own
// begins as one with 2 or -2 (KAMA_ACC_PLAIN).
static inline void kama_access_check(const void* obj, size_t objLen, const char* ocls, const void* lo, size_t len,
                                     int modify, const char* file, int line) {
    const char* l = (const char*)lo;
    if (__builtin_expect(l < kama_accesses.hi && kama_accesses.lo < l + len, 0))
        kama_access_scan(obj, objLen, ocls, lo, len, modify, file, line);
}
// A write through `this` in a method whose object was not clean on entry: the cold path, out of line and handed only
// the object and its site, so a small method stays small enough for the C compiler to inline (KR-211).
typedef struct kama_write_site { size_t objLen; const char* cls; size_t at; size_t len; const char* file; int line; } kama_write_site;
#if defined(__GNUC__) || defined(__clang__)
__attribute__((cold))
#endif
static KAMA_NOINLINE void kama_access_write(const void* obj, const kama_write_site* s) {
    kama_access_check(obj, s->objLen, s->cls, (const char*)obj + s->at, s->len, 1, s->file, s->line);
}
// A lasting access begins: checked as `modify` says (a writable window is opened as a mutation would be), then linked
// from the caller's frame holding as `holds` says. `kama_access_end` unlinks it: accesses end in the order they
// began, so the node is the head.
static inline void kama_access_begin(kama_access* a, const void* obj, size_t objLen, const char* ocls, const void* lo,
                                     size_t len, const void* hlo, size_t hlen, const char* hcls, int modify, int holds,
                                     const char* at, const char* file, int line) {
    kama_access_check(obj, objLen, ocls, lo, len, modify, file, line);
    const char* l = (const char*)lo;
    a->lo = l; a->len = len; a->hlo = (const char*)hlo; a->hlen = hlen; a->hcls = hcls;
    a->at = at; a->modify = holds | (modify > 0 ? KAMA_ACC_WRITES : 0); a->next = kama_accesses.head;
    a->plo = kama_accesses.lo; a->phi = kama_accesses.hi;
    if (!a->next) { kama_accesses.lo = l; kama_accesses.hi = l + len; }
    else {
        if (l < kama_accesses.lo) kama_accesses.lo = l;
        if (l + len > kama_accesses.hi) kama_accesses.hi = l + len;
    }
    kama_accesses.head = a;
}
// kama_access_begin, checking only when `check` says so — its object found clean on entry needs none.
static inline void kama_access_begin_if(kama_access* a, int check, const void* obj, size_t objLen, const char* ocls,
                                        const void* lo, size_t len, const void* hlo, size_t hlen, const char* hcls,
                                        int modify, int holds, const char* at, const char* file, int line) {
    if (check) kama_access_check(obj, objLen, ocls, lo, len, modify, file, line);
    const char* l = (const char*)lo;
    a->lo = l; a->len = len; a->hlo = (const char*)hlo; a->hlen = hlen; a->hcls = hcls;
    a->at = at; a->modify = holds | (modify > 0 ? KAMA_ACC_WRITES : 0); a->next = kama_accesses.head;
    a->plo = kama_accesses.lo; a->phi = kama_accesses.hi;
    if (!a->next) { kama_accesses.lo = l; kama_accesses.hi = l + len; }
    else {
        if (l < kama_accesses.lo) kama_accesses.lo = l;
        if (l + len > kama_accesses.hi) kama_accesses.hi = l + len;
    }
    kama_accesses.head = a;
}
// A child on another thread is lent `len` bytes at `lo` until its `scope` joins it: to read (`how` 0), or to write
// (KAMA_ACC_LENT), and KAMA_ACC_FROM with it where a caller may hold what they are in. A view's (`lo` null) are found
// through those callers alone: the record spans nothing.
static inline void kama_access_lend(kama_access* a, const void* lo, size_t len, int how, const char* at) {
    const char* l = (const char*)lo;
    a->lo = l ? l : (const char*)a; a->len = l ? len : 0; a->hlo = l; a->hlen = 0; a->hcls = 0; a->at = at;
    a->modify = KAMA_ACC_CHILD | (how ? how | KAMA_ACC_HOLDS : 0); a->next = kama_accesses.head;
    a->plo = kama_accesses.lo; a->phi = kama_accesses.hi;
    if (l && !a->next) { kama_accesses.lo = l; kama_accesses.hi = l + len; }
    else if (l) {
        if (l < kama_accesses.lo) kama_accesses.lo = l;
        if (l + len > kama_accesses.hi) kama_accesses.hi = l + len;
    }
    kama_accesses.head = a;
}
// What a child is about to read (`how` -2) or write (2), against a window of the code beside the `scope` (`a`): a use of a
// window checks nothing, so the two would race unseen. One that only reads is no conflict with a child that does.
static inline void kama_access_beside(const kama_access* a, const void* lo, size_t len, int how, const char* file, int line) {
    const char* l = (const char*)lo;
    if (a->lo && (how > 0 || (a->modify & KAMA_ACC_WRITES)) && l < a->lo + a->len && a->lo < l + len) kama_access_conflict(a, how, file, line);
}
static inline void kama_access_end(kama_access* a) {
    kama_accesses.head = a->next; kama_accesses.lo = a->plo; kama_accesses.hi = a->phi;
}
// A call handed a field's interior: `KAMA_CALL_ACCESS` holds it for the call, a node from the caller's frame ended by
// `cleanup` once the call's value is taken. A callee that cannot reach the value by another path gets
// `KAMA_CALL_CHECK` instead (CEmitter::elideCallAccesses): nothing can meet the access while it runs, so only the
// check its beginning makes is left — against the accesses already open.
#define KAMA_CALL_ACCESS(ka, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line) \
    kama_access ka __attribute__((cleanup(kama_access_end))); \
    kama_access_begin(&ka, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line)
// An access taken only under `cond` (a `match` arm's payload, held through the subject while it is that arm's variant):
// declared apart from its begin, as a hold is, so one never begun ends as nothing (kama_hold_drop).
#define KAMA_CALL_ACCESS_IF(ka, cond, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line) \
    kama_access ka __attribute__((cleanup(kama_hold_drop))) = { 0 }; \
    if (cond) kama_access_begin(&ka, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line)
#define KAMA_CALL_CHECK(ka, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line) \
    kama_access_check(obj, olen, ocls, lo, len, mod, file, line)
// What a call holds of an object (`len` bytes at `lo`) for the place at `p` it is handed there: the place, where that lies
// in the object itself (`h.items()` returning a field), since nothing else can free what it owns; else all of it, since
// the place is in a buffer some field of it owns, and which one only the callee that handed it out knew.
static inline int kama_place_in(const void* p, size_t n, const void* lo, size_t len) {
    return (const char*)p >= (const char*)lo && (const char*)p + n <= (const char*)lo + len;
}
#define KAMA_PLACE_LO(lo, len, p, n) (kama_place_in(p, n, lo, len) ? (const void*)(p) : (const void*)(lo))
#define KAMA_PLACE_LEN(lo, len, p, n) (kama_place_in(p, n, lo, len) ? (size_t)(n) : (size_t)(len))
// A place in several objects (`this.h.items()`: the field `h`, and what it holds) is one access to all of them: each is
// checked before any is held, so two that are one object (a ring of one node) do not meet each other. The others are
// checked, then the first begins as a lone one does, then the others are held, unchecked; `KAMA_CALL_GONE` where the
// callee cannot reach them another way, and the checks are all that is left.
#define KAMA_CALL_CHECK_IF(cond, obj, olen, ocls, lo, len, mod, file, line) \
    ((cond) ? kama_access_check(obj, olen, ocls, lo, len, mod, file, line) : (void)0)
#define KAMA_CALL_LINK_IF(ka, cond, lo, len, hlo, hlen, hcls, holds, at, file, line) \
    kama_access ka __attribute__((cleanup(kama_hold_drop))) = { 0 }; \
    if (cond) kama_access_begin_if(&ka, 0, 0, 0, 0, lo, len, hlo, hlen, hcls, 0, holds, at, file, line)
#define KAMA_CALL_GONE(...) (void)0
// ...and a call on a field of `this` in a method whose object was found clean on entry (`kama_tclean`) checks only when
// it was not: `KAMA_CALL_HOLD` holds the field for a callee that may reach the value another way, and `KAMA_CALL_NONE`
// is all that is left for one that cannot.
#define KAMA_CALL_HOLD(ka, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line) \
    kama_access ka __attribute__((cleanup(kama_access_end))); \
    kama_access_begin_if(&ka, !kama_tclean, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line)
#define KAMA_CALL_NONE(ka, obj, olen, ocls, lo, len, hlo, hlen, hcls, mod, holds, at, file, line) \
    (__builtin_expect(kama_tclean, 1) ? (void)0 : kama_access_check(obj, olen, ocls, lo, len, mod, file, line))
// A place reached through a `Shared` that can move — an element, a place a method hands back — is reached before what
// is written after it runs: a compound's right side, the arguments after a `ref` argument or an element receiver. It is
// held against mutation until it is used (KR-608), handing nothing out, so a second handle to the same object that
// grows it meanwhile traps, as the same write through one handle is refused when it compiles. A read passes. Ended where
// it is used: by `KAMA_HOLD_END` at the close of a compound's statement, or by `kama_hold_drop` before a call's own
// accesses begin; on any other way out, by its own cleanup. Ending it twice is nothing, and one ended out of order is
// unlinked where it is (the bounds it leaves behind are wider, never narrower). It is declared apart from its begin, so
// a forward jump that skips the begin (an operand that runs only sometimes, a long `else if` ladder's taken arm) can
// sit after the declaration, as C requires of a variable with a cleanup: one never begun drops as nothing.
static inline void kama_hold_drop(kama_access* h) {
    if (!h->lo) return;
    if (kama_accesses.head == h) { kama_access_end(h); if (!h->next) kama_accesses.lo = kama_accesses.hi = 0; }
    else for (kama_access** p = &kama_accesses.head; *p; p = &(*p)->next) if (*p == h) { *p = h->next; break; }
    h->lo = 0;
}
#if defined(KAMA_ONPANIC)
// What a child was lent stays held through a landing until the landing has joined that child: every access begun since
// `was`, as one entry of the frame, older than the child's own. A destructor the landing runs before the join meets them.
static inline kama_frame_block kama_access_children(const kama_access* was) {
    uintptr_t n = 0;
    for (kama_access* a = kama_accesses.head; a && a != was; a = a->next) { a->modify |= KAMA_ACC_CHILD; ++n; }
    kama_frame_block b = { kama_accesses.head, (void*)n };
    return b;
}
static inline void kama_access_joined(kama_frame_block* b) {
    kama_access* a = (kama_access*)b->p;
    for (uintptr_t n = (uintptr_t)b->a; n > 0; --n) { kama_access* next = a->next; kama_hold_drop(a); a = next; }
}
#endif
#define KAMA_HOLD_DECL(h) kama_access h __attribute__((cleanup(kama_hold_drop))) = { 0 }
#define KAMA_HOLD(h, obj, olen, ocls, lo, len, at, file, line) \
    kama_access_begin(&h, obj, olen, ocls, lo, len, 0, 0, 0, 0, 0, at, file, line)
typedef struct kama_hold_end_t { kama_access* h; } kama_hold_end_t;
static inline void kama_hold_end_run(kama_hold_end_t* e) { kama_hold_drop(e->h); }
#define KAMA_HOLD_END(h) kama_hold_end_t h##_end __attribute__((cleanup(kama_hold_end_run))) = { &(h) }
// A place in the object a box holds (a field of what a `Shared` or `Owned` holds, or the box handed over as that object)
// moves only when the box is replaced. So it is not held, which a call through the box would meet: the box's pointer is
// read where the place is reached and compared where it is used, and a box that holds another object by then traps
// before the place is used (KR-608). Declared apart from its begin, as a hold is: a jump past the begin leaves it
// unchecked.
#define KAMA_BOX_DECL(b) const void* b = 0
#define KAMA_BOX(b, ptr) ((b) = (const void*)(ptr))
#if defined(__GNUC__) || defined(__clang__)
__attribute__((cold))
#endif
static KAMA_NOINLINE KAMA_NORETURN void kama_box_replaced(const char* box, const char* file, int line) {
    char m[384]; size_t n = 0;
    const char* parts[3] = { box, " was replaced while a place in the object it held was in use",
                             " — the place may point into what the replacement freed" };
    for (int i = 0; i < 3; ++i) for (const char* s = parts[i]; *s && n + 1 < sizeof m; ++s) m[n++] = *s;
    m[n] = 0;
    kama_panic_at(kama_string_lit(m, n), file, line);
}
static inline void kama_box_check(const void* now, const void* then, const char* box, const char* file, int line) {
    if (__builtin_expect(then != 0 && now != then, 0)) kama_box_replaced(box, file, line);
}

// The message's bytes, after `panic: ` or after `assertion failed[: cond] — `, into the failure's own buffer.
static inline void kama__fail_text(char* buf, size_t* p, size_t cap, kama_string msg) {
    for (size_t i = 0; i < msg.kama_len && *p < cap; ++i) buf[(*p)++] = ((const char*)msg.kama_data)[i];
}
static inline KAMA_NORETURN void kama_panic_at(kama_string msg, const char* file, int line) {
#if defined(KAMA_TARGET_EMBEDDED)
    (void)msg; (void)file; (void)line;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
#else
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "panic: ");
    kama__fail_text(buf, &p, cap, msg);
    kama__fail(buf, sizeof buf, 6, p, file, (int32_t)line);
#endif
}
// A message built for this panic alone (an interpolation, a call's result) is the panic's own: its bytes are copied into
// the failure's buffer and it is then dropped, as a call that takes a `string` drops it. Without that a region that
// recovers kept it forever: through 0.9.1188 every recovered `panic(msg: "… ${n}")` leaked its message. A named string
// is borrowed (`kama_panic_at`), and stays its owner's, which a frame drops. Two functions and not a flag, so the call
// graph, which reads these bodies, sees the drop's reach into the allocator only where a message was built: a
// `@globalAllocator` pool that panics with a literal does not reach itself.
static inline KAMA_NORETURN void kama_panic_own(kama_string msg, const char* file, int line) {
#if defined(KAMA_TARGET_EMBEDDED)
    (void)file; (void)line;
    kama_string__kama_dtor(&msg);
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
#else
    KAMA__FAIL_BUF;
    kama_fail_puts(buf, &p, cap, "panic: ");
    kama__fail_text(buf, &p, cap, msg);
    kama_string__kama_dtor(&msg);
    kama__fail(buf, sizeof buf, 6, p, file, (int32_t)line);
#endif
}
// A failed `assert`/`debugAssert` → "assertion failed: <cond>[ — <msg>] (file:line)". `cond` is the
// auto-stringified condition text (may be ""); `msg` is the user message (may be "").
static inline void kama__assert_text(char* buf, size_t* p, size_t cap, const char* cond, kama_string msg) {
    kama_fail_puts(buf, p, cap, "assertion failed");
    if (cond && *cond) { kama_fail_puts(buf, p, cap, ": "); kama_fail_puts(buf, p, cap, cond); }
    if (msg.kama_len) {
        kama_fail_puts(buf, p, cap, " \xE2\x80\x94 ");   // em dash (U+2014), UTF-8
        kama__fail_text(buf, p, cap, msg);
    }
}
static inline void kama_assert_fail(const char* cond, kama_string msg, const char* file, int line) {
#if defined(KAMA_TARGET_EMBEDDED)
    (void)cond; (void)msg; (void)file; (void)line;
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
#else
    char buf[1024]; size_t p = 0; const size_t cap = sizeof buf - 1;
    kama__assert_text(buf, &p, cap, cond, msg);
    kama__fail(buf, sizeof buf, 0, p, file, (int32_t)line);
#endif
}
// ...and one whose message was built for it, dropped once copied (`kama_panic_own`).
static inline void kama_assert_own(const char* cond, kama_string msg, const char* file, int line) {
#if defined(KAMA_TARGET_EMBEDDED)
    (void)cond; (void)file; (void)line;
    kama_string__kama_dtor(&msg);
    kama_try_recover();
    kama_panic_handler();
    for (;;) {}
#else
    char buf[1024]; size_t p = 0; const size_t cap = sizeof buf - 1;
    kama__assert_text(buf, &p, cap, cond, msg);
    kama_string__kama_dtor(&msg);
    kama__fail(buf, sizeof buf, 0, p, file, (int32_t)line);
#endif
}
// The accessors `core::PanicInfo` reads through. Each string is BORROWED (capacity 0, a no-op drop) — it points into
// the panicking thread's message buffer, alive for the hook's whole run.
static inline kama_string kama_panic_info_message(const kama_panic_info* i) { return kama_string_lit(i->kama_msg, i->kama_len); }
static inline kama_string kama_panic_info_file(const kama_panic_info* i) {
    size_t n = 0; while (i->kama_file[n]) ++n;
    return kama_string_lit(i->kama_file, n);
}
static inline int32_t kama_panic_info_line(const kama_panic_info* i) { return i->kama_line; }

// --- Floor console output (print / println / eprint / eprintln) --------------
// Raw unbuffered byte write to a standard fd (1 = stdout, 2 = stderr), no <stdio.h> — the same discipline as
// the panic path. On --target embedded there is no fd, so BOTH streams route to an OVERRIDABLE weak
// `kama_log_sink` that defaults to a no-op (zero cost on-chip; a firmware author overrides it once to pipe
// out a UART/RTT). Mirrors the weak kama_panic_handler. Unbuffered line writes in v1.
#if defined(KAMA_TARGET_EMBEDDED)
__attribute__((weak)) void kama_log_sink(const uint8_t* bytes, size_t n) { (void)bytes; (void)n; }
static inline void kama_print_write(int fd, const void* bytes, size_t n) {
    (void)fd;
    kama_log_sink((const uint8_t*)bytes, n);
}
#else
static inline void kama_print_write(int fd, const void* bytes, size_t n) {
    (void)kama_raw_write(fd, bytes, n);
}
#endif
// Write one LINE, its text and its newline, in ONE call — `println`/`eprintln` (KR-276). Two writes let a reader wake
// between them, so lines from two isolates, or from a parent and a child sharing a pipe, interleaved as `a`, `b`,
// `\n`, `\n`, and a reader expecting a line whole saw "tick" alone (a fiber fixture flaked on it). Go's `fmt.Println`
// and Rust's line-buffered stdout write a line whole.
//   - POSIX and emscripten gather both parts in one `writev`, which a pipe takes whole up to PIPE_BUF (512 bytes on
//     macOS, 4096 on Linux). A short count (a signal, a non-blocking fd) is finished in order. `kama__writev` and its
//     two-field `kama__iovec` (struct iovec's layout everywhere kama runs) name the libc symbol by asm label, so this
//     header still includes no system header and cannot clash with a later <sys/uio.h> — the `write` trick above.
//   - Windows has no gather write for a pipe, so a line that fits 4 KiB (Linux's PIPE_BUF) is joined on the stack for
//     one `_write`; the embedded sink gets one call for a line that fits 128 bytes, since on-chip stacks are KiB-sized.
//     A longer line goes as text then newline: no OS promises a longer write whole, and this path may not allocate.
#if defined(KAMA_TARGET_EMBEDDED)
static inline void kama_print_line(int fd, const void* bytes, size_t n) {
    (void)fd;
    uint8_t line[128];
    if (n >= sizeof line) { kama_log_sink((const uint8_t*)bytes, n); kama_log_sink((const uint8_t*)"\n", 1); return; }
    for (size_t i = 0; i < n; ++i) line[i] = ((const uint8_t*)bytes)[i];
    line[n] = '\n';
    kama_log_sink(line, n + 1);
}
#elif defined(_WIN32)
static inline void kama_print_line(int fd, const void* bytes, size_t n) {
    char line[4096];
    if (n >= sizeof line) { (void)kama_raw_write(fd, bytes, n); (void)kama_raw_write(fd, "\n", 1); return; }
    if (n) kama_copy(line, bytes, n);   // an empty string's bytes may be NULL, which memcpy may not take
    line[n] = '\n';
    (void)kama_raw_write(fd, line, n + 1);
}
#else
struct kama__iovec { const void* base; size_t len; };
#if defined(__APPLE__)
extern long kama__writev(int, const struct kama__iovec*, int) __asm("_writev");
#else
extern long kama__writev(int, const struct kama__iovec*, int) __asm("writev");
#endif
static inline void kama_print_line(int fd, const void* bytes, size_t n) {
    struct kama__iovec v[2] = { { bytes, n }, { "\n", 1 } };
    long r = kama__writev(fd, v, 2);
    if (r < 0) {
#if !defined(__EMSCRIPTEN__)
        if (fd == 1 || fd == 2) { extern void kama__stdio_write_failed(void); kama__stdio_write_failed(); }
#endif
        return;
    }
    size_t done = (size_t)r;   // a short count: the rest in order, as kama_raw_write would have written it
    if (done < n) { (void)kama_raw_write(fd, (const char*)bytes + done, n - done); done = n; }
    if (done == n) (void)kama_raw_write(fd, "\n", 1);
}
#endif

// Tiny tracing hook for tests/debugging: a folding accumulator that records a
// sequence of integer events (e.g. constructor/destructor order). Declare in
// kama with `extern void kama_trace(int code);` / `extern int kama_trace_get();`.
// Single-TU builds only (definition lives in this header).
static int kama_trace_acc = 0;
static inline void kama_trace(int code) { kama_trace_acc = kama_trace_acc * 31 + code; }
static inline int  kama_trace_get(void) { return kama_trace_acc; }

// ---- Command-line arguments + environment (prelude floor) -------------------
// argv/argc are stashed once by the synthesized `main` (kama.cemit) via kama_args_init BEFORE kama_main
// runs — so PLAIN globals (NOT KAMA_ISOLATE_LOCAL/_Thread_local): argv is process-wide, and every isolate
// must see the same vector. On Windows the vector is REPLACED once more, by the UTF-8 conversion the first
// reader triggers (kama__argv_ensure), so that write is guarded: the first reader converts and every other
// waits for it, and no reader sees a half-written vector. The prelude binds these via `extern fn`, exactly like kama_string_from_raw. The
// invocation (argv[0]) is NOT part of args(): kama_args_count/kama_args_at index argv[1..argc). Three separate
// program-identity accessors: kama_program_invocation (argv[0] VERBATIM — exactly how it was launched),
// kama_program_name (basename of argv[0] — "what was I invoked as", for usage text / applet dispatch,
// spoofable but conventional), and kama_program_path (the OS-RESOLVED absolute executable path — reliable
// for finding sibling files / re-exec). getenv/strlen/readlink/… are declared at
// BLOCK scope (the malloc/memcpy/snprintf pattern), so <stdlib.h>/<string.h>/<unistd.h> never leak to user
// code and the header stays dependency-light + `--no-std`-clean.
#if !defined(KAMA_TARGET_EMBEDDED)
// EXTERNAL LINKAGE (single definition in the entry TU — see `isEntry` in kama.cemit.cpp). argv must be ONE
// object program-wide: the reader accessors (kama_args_count/at, kama_program_*) are `static inline` and
// inlined into EVERY TU, but `kama_args_init` runs only in `main` (the entry TU). A per-TU `static` would
// leave the prelude floor `args()`/`programName()`/`programPath()` reading an EMPTY argv when called from any
// non-entry TU (a library/stdlib module) — the same multi-TU-static hazard as the panic hook / log sink. This
// realizes the "every isolate sees the same vector" intent documented above (it is written once on the main
// thread before any spawn, so a single shared object is race-free — not KAMA_ISOLATE_LOCAL/per-isolate).
extern int    kama_argc;
extern char** kama_argv;
extern int    kama__argv_state;   // Windows: 0 narrow CRT argv, 1 converting, 2 converted (see kama__argv_ensure)
#if defined(_WIN32) && defined(KAMA_SUBSYSTEM_WINDOWS)
// FILE scope, and that is the whole point: the console reattach below declares `CreateFileA` itself, whose
// `lpSecurityAttributes` is a pointer to THIS struct. A tag first named inside the block would be a
// different type from <windows.h>'s file-scope one, so the declaration would still conflict — which is
// exactly what the first attempt at this fix did. It defines nothing and includes nothing.
struct _SECURITY_ATTRIBUTES;

// Does this process already have a working fd here? `fd` is 0, 1 or 2.
//
// ⚠️ THE QUESTION IS ABOUT THE FD, NOT THE WIN32 HANDLE, and the difference is why a GUI build once went silent.
// `print` goes through kama_raw_write -> `_write(fd, ...)`; it never touches a HANDLE. In a
// GUI-subsystem process the two disagree: launched from a terminal, the CRT leaves fd 1 UNBOUND (-2)
// while a console handle is available. Worse, `AttachConsole` POPULATES the std handles as a side
// effect — so a handle test placed after the attach (which is where it has to go) reads back the
// handle the attach just installed, concludes the process was handed a stdout, and skips the rebind
// precisely when it is needed. That is what the fix for a clobbered redirect did, and it made a `--subsystem windows`
// build silent in a terminal where the pre-0.9.405 unconditional rebind printed. Measured both ways
// at 0.9.406: `_get_osfhandle(1)` = -2 and `_write` = -1/ERROR_INVALID_HANDLE with the handle test,
// fd = 260 and `_write` = 16 without it.
//
// Asking about the fd answers BOTH cases with one test, which is why it is the right question and not
// merely the fixed one:
//   * a redirect or a pipe — the CRT binds the fd from the inherited handle, so it is real, and the
//     rebind is skipped and the caller's `> log.txt` survives (that was the fix, and it still holds);
//   * a terminal launch — the fd is unbound whatever the handle says, so the rebind runs;
//   * Explorer, no console at all — the fd is unbound, and `AttachConsole` fails, so nothing happens.
//
// -2 is what the UCRT answers for an unassociated fd 0/1/2; -1 is a bad descriptor.
static inline int kama__fd_is_bound(int fd) {
    extern intptr_t _get_osfhandle(int);
    intptr_t h = _get_osfhandle(fd);
    return h != (intptr_t)-1 && h != (intptr_t)-2;
}
#endif
static inline void kama_args_init(int argc, char** argv) {
    kama_argc = argc; kama_argv = argv;
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    // A write to a closed peer or pipe returns `IoError::BrokenPipe` instead of killing the process —
    // defined beside the runtime slots, where <signal.h> is included; see kama__sigpipe_init there.
    { extern void kama__sigpipe_init(void); kama__sigpipe_init(); }
#endif
    // The Windows argv conversion used to run HERE, eagerly, and drew from the funnel before `main` — see
    // kama__argv_ensure below for why it now runs on first use instead.
#if defined(_WIN32) && defined(KAMA_SUBSYSTEM_WINDOWS)
    // A GUI-subsystem PE (`--subsystem windows`) is given NO console, so `print`/`eprintln` write to
    // handles that go nowhere. That is the cost that stops windows-subsystem being the default. Undo the
    // half that matters: if this program was launched FROM a terminal, borrow that terminal.
    //
    // ⚠️ AttachConsole ALONE IS NOT ENOUGH, and this is the whole trap. It gives the process a console,
    // but the CRT bound stdout/stderr to nothing back at startup — before `main` — so the FILE* streams
    // stay pointed at nothing and `print` is still silent. The streams have to be reopened onto the
    // console device by name. Double-clicked from Explorer there is no parent console, AttachConsole
    // fails, and the freopens are skipped: output goes nowhere, which is exactly right for a GUI app.
    //
    // ⚠️ AND IT IS THE FILE DESCRIPTORS THAT MUST BE REBOUND, NOT stdout/stderr. `print` goes through
    // kama_raw_write -> _write(fd, …) (see above); it never touches a FILE*. So the obvious spelling —
    // freopen("CONOUT$", "w", stdout) — fixes a stream kama does not use and leaves `print` silent. Open
    // the console device, wrap the HANDLE in a CRT fd, and _dup2 it over fd 1 and 2.
    //
    // SetStdHandle as well, because the two namespaces are independent: _dup2 moves the CRT fd and leaves
    // the Win32 std handle alone, so anything a user links that calls GetStdHandle/WriteConsole (a C
    // library, wgpu's logging) would still be writing nowhere.
    //
    // Ordered BEFORE the _setmode block below so the binary-mode calls act on the rebound descriptors.
    // ATTACH_PARENT_PROCESS is (DWORD)-1; the STD_*_HANDLE ids are -10/-11/-12; the CreateFileA constants
    // are GENERIC_READ|GENERIC_WRITE and FILE_SHARE_READ|FILE_SHARE_WRITE with OPEN_EXISTING. All declared
    // at block scope, like _setmode/_write below, so <windows.h> never leaks into user code.
    //
    // ⚠️ THE TYPES MUST MATCH <windows.h> EXACTLY, because the header is often already there. A block-scope
    // `extern` still declares an external-linkage identifier for the whole translation unit, so it must be
    // COMPATIBLE with every other declaration of that name in it — and a program that imports `std::fs` or
    // `std::net` pulls kama_os.h, which pulls <winsock2.h> -> <windows.h> -> <fileapi.h>. `hTemplateFile`
    // and the return are `HANDLE` (`void*`), but `lpSecurityAttributes` is `LPSECURITY_ATTRIBUTES` — a
    // pointer to a STRUCT, not `void*` — so spelling it `void*` made clang refuse `fileapi.h` itself with
    // *conflicting types for 'CreateFileA'*, and `--subsystem windows` could not compile any program that
    // touched a file or a socket. Naming the tag here forward-declares it and drags in nothing.
    {
        extern int   __stdcall AttachConsole(unsigned long);
        extern void* __stdcall CreateFileA(const char*, unsigned long, unsigned long,
                                           struct _SECURITY_ATTRIBUTES*,
                                           unsigned long, unsigned long, void*);
        extern int   __stdcall SetStdHandle(unsigned long, void*);
        extern int   _open_osfhandle(intptr_t, int);
        extern int   _dup2(int, int);
        extern int   _close(int);
        // ⚠️ READ BEFORE `AttachConsole`, because the attach installs std handles as a side effect and
        // so cannot be asked afterwards what the process arrived with. The fds it does not touch, but
        // deciding first is what keeps that true of any test added here later.
        //
        // PER STREAM, and only the ones that have no working fd. A redirect is the one case where
        // stdout was already going somewhere the caller chose, and overriding it is how this code
        // silently ate `> log.txt`. The three are independent: `app > out.txt` with stderr left on the
        // terminal must redirect ONE of them and reattach the other.
        const int given0 = kama__fd_is_bound(0);
        const int given1 = kama__fd_is_bound(1);
        const int given2 = kama__fd_is_bound(2);
        if ((!given0 || !given1 || !given2) && AttachConsole((unsigned long)-1)) {
            if (!given1 || !given2) {
                void* hOut = CreateFileA("CONOUT$", 0x80000000u | 0x40000000u, 0x1u | 0x2u,
                                         (void*)0, 3u, 0u, (void*)0);
                if (hOut != (void*)(intptr_t)-1) {
                    int fd = _open_osfhandle((intptr_t)hOut, 0);
                    if (fd >= 0) {
                        if (!given1) _dup2(fd, 1);
                        if (!given2) _dup2(fd, 2);
                        _close(fd);
                    }
                    if (!given1) SetStdHandle((unsigned long)-11, hOut);
                    if (!given2) SetStdHandle((unsigned long)-12, hOut);
                }
            }
            if (!given0) {
                void* hIn = CreateFileA("CONIN$", 0x80000000u | 0x40000000u, 0x1u | 0x2u,
                                        (void*)0, 3u, 0u, (void*)0);
                if (hIn != (void*)(intptr_t)-1) {
                    int fd = _open_osfhandle((intptr_t)hIn, 0);
                    if (fd >= 0) { _dup2(fd, 0); _close(fd); }
                    SetStdHandle((unsigned long)-10, hIn);
                }
            }
        }
    }
#endif
#if defined(_WIN32)
    // ...and, on Windows, put the standard streams in BINARY mode before a single byte moves.
    //
    // kama_raw_write is a BYTE writer — `print` means "these bytes, on this fd". The Windows CRT opens
    // fd 0/1/2 in TEXT mode, where _write silently rewrites every 0x0A to 0x0D 0x0A, so `println` emitted
    // CRLF and any program piping non-text (an image, a protocol frame, a tarball) had its 0x0A bytes
    // corrupted on the way out. check-print caught the visible half of that and printed two lines that
    // looked identical, because the only difference was the carriage returns.
    //
    // LF-only is also what the neighbours do: Go's os.Stdout and Rust's println! both write the bytes
    // given and translate nothing. Console hosts (conhost, Windows Terminal, cmd, PowerShell) render a
    // bare LF as a newline, so this costs nothing on the display side.
    //
    // `main` is the one place this can go — it must happen before any output, exactly once — and this is
    // what already runs first there. _setmode/_O_BINARY are declared at block scope rather than pulled in
    // with <io.h>/<fcntl.h>, the same way _write is above, so the header stays dependency-light and
    // `--no-std`-clean. _O_BINARY is 0x8000 in every Microsoft CRT (msvcrt, UCRT) and in mingw-w64.
    {
        extern int _setmode(int, int);
        _setmode(0, 0x8000); _setmode(1, 0x8000); _setmode(2, 0x8000);
    }
#endif
}
// ---- the command line as UTF-8, converted ON FIRST USE (Windows) -----------------------------------------
// The CRT hands `main` the UTF-16 command line re-encoded through the process ANSI code page, so a non-ASCII
// argument — a path the user typed — arrives as mojibake, the defect the filesystem seam had (kama_os.h;
// utf8everywhere.org). This re-reads it wide and converts it ONCE, the first time anything asks (`args()`,
// `programName()`, `programInvocation()`) — not in kama_args_init, and not with CommandLineToArgvW. Measured
// on the Windows box at `0.9.384` (KR-73): the eager conversion drew two funnel blocks before `main`, so a
// declared `@globalAllocator` lost two slots to code the program never wrote, and a `--no-heap` program
// allocated at startup — the one thing the flag promises it will not. CommandLineToArgvW would have kept a
// second, FOREIGN allocation (it returns LocalAlloc memory), so the splitting is done here by the rules it
// implements (Microsoft, "Parsing C command-line arguments"; tools/check-winargv.sh proves the two agree on
// every case it lists), into ONE funnel block holding the vector and every string, which lives for the
// process as the CRT's own argv does. A program that never asks allocates nothing — what POSIX always did.
//
// Lone surrogates become U+FFFD, the same policy as kama__utf8 (kama_os.h) and what WideCharToMultiByte did.
#if defined(_WIN32)
typedef struct kama__u8sink { char* out; size_t n; } kama__u8sink;   // out NULL: count only
static inline void kama__u8put(kama__u8sink* k, unsigned b) { if (k->out) k->out[k->n] = (char)b; k->n++; }
static inline void kama__u8cp(kama__u8sink* k, unsigned cp) {
    if (cp < 0x80u) { kama__u8put(k, cp); return; }
    if (cp < 0x800u) { kama__u8put(k, 0xC0u | (cp >> 6)); kama__u8put(k, 0x80u | (cp & 0x3Fu)); return; }
    if (cp < 0x10000u) { kama__u8put(k, 0xE0u | (cp >> 12)); kama__u8put(k, 0x80u | ((cp >> 6) & 0x3Fu)); kama__u8put(k, 0x80u | (cp & 0x3Fu)); return; }
    kama__u8put(k, 0xF0u | (cp >> 18)); kama__u8put(k, 0x80u | ((cp >> 12) & 0x3Fu));
    kama__u8put(k, 0x80u | ((cp >> 6) & 0x3Fu)); kama__u8put(k, 0x80u | (cp & 0x3Fu));
}
// One UTF-16 unit (or a surrogate pair) at s[*i], advanced past.
static inline void kama__u8putw(kama__u8sink* k, const wchar_t* s, size_t* i) {
    unsigned c = (unsigned)s[*i];
    if (c >= 0xD800u && c <= 0xDBFFu && (unsigned)s[*i + 1] >= 0xDC00u && (unsigned)s[*i + 1] <= 0xDFFFu) {
        kama__u8cp(k, 0x10000u + ((c - 0xD800u) << 10) + ((unsigned)s[*i + 1] - 0xDC00u)); *i += 2; return;
    }
    kama__u8cp(k, (c >= 0xD800u && c <= 0xDFFFu) ? 0xFFFDu : c); *i += 1;
}
// Split a command line the way CommandLineToArgvW does. Counts when `k->out` is NULL, writes otherwise;
// `slots` (when given) receives each argument's start. Returns argc.
//   argv[0]: no escapes at all — quoted, it runs to the next quote (or the end); bare, to the first space/tab.
//   The rest: space/tab separate; 2n backslashes + `"` give n backslashes and the `"` toggles quoting;
//   2n+1 backslashes + `"` give n backslashes and a literal `"`; backslashes not before a `"` are literal;
//   inside quotes `""` is a literal `"` and quoting ENDS — measured against CommandLineToArgvW, which keeps the
//   pre-2008 CRT rule here (`"a"" b" c` is `a"`, `b c`), where the newer CRT would stay quoted.
static inline int kama__cmdline_split(const wchar_t* s, kama__u8sink* k, char** slots) {
    int argc = 0; size_t i = 0;
    if (!s[0]) return 0;
    if (slots) slots[argc] = k->out + k->n;
    argc++;
    if (s[i] == L'"') { ++i; while (s[i] && s[i] != L'"') kama__u8putw(k, s, &i); if (s[i] == L'"') ++i; }
    else { while (s[i] && s[i] != L' ' && s[i] != L'\t') kama__u8putw(k, s, &i); }
    kama__u8put(k, 0);
    for (;;) {
        while (s[i] == L' ' || s[i] == L'\t') ++i;
        if (!s[i]) break;
        if (slots) slots[argc] = k->out + k->n;
        argc++;
        int inq = 0;
        while (s[i]) {
            const wchar_t c = s[i];
            if (c == L'\\') {
                size_t nb = 0; while (s[i] == L'\\') { ++nb; ++i; }
                if (s[i] != L'"') { while (nb--) kama__u8put(k, '\\'); continue; }
                for (size_t b = 0; b < nb / 2; ++b) kama__u8put(k, '\\');
                if (nb % 2) { kama__u8put(k, '"'); ++i; }
                else if (inq && s[i + 1] == L'"') { kama__u8put(k, '"'); i += 2; inq = 0; }
                else { inq = !inq; ++i; }
                continue;
            }
            if (c == L'"') {
                if (inq && s[i + 1] == L'"') { kama__u8put(k, '"'); i += 2; inq = 0; }
                else { inq = !inq; ++i; }
                continue;
            }
            if (!inq && (c == L' ' || c == L'\t')) break;
            kama__u8putw(k, s, &i);
        }
        kama__u8put(k, 0);
    }
    return argc;
}
static inline void kama__argv_ensure(void) {
    int st = __atomic_load_n(&kama__argv_state, __ATOMIC_ACQUIRE);
    if (st == 2) return;
    int expected = 0;
    if (st == 0 && __atomic_compare_exchange_n(&kama__argv_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        extern wchar_t* __stdcall GetCommandLineW(void);
        const wchar_t* cmd = GetCommandLineW();
        if (cmd) {
            kama__u8sink count = { (char*)0, 0 };
            const int argc = kama__cmdline_split(cmd, &count, (char**)0);
            if (argc > 0) {
                const size_t vbytes = ((size_t)argc + 1) * sizeof(char*);
                char** v = (char**)kama_alloc(vbytes + count.n, _Alignof(char*));
                if (v) {   // on any failure the narrow argv stays, which is still right for ASCII
                    kama__u8sink w = { (char*)(v + argc + 1), 0 };
                    kama__cmdline_split(cmd, &w, v);
                    v[argc] = (char*)0;
                    kama_argc = argc; kama_argv = v;
                }
            }
        }
        __atomic_store_n(&kama__argv_state, 2, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&kama__argv_state, __ATOMIC_ACQUIRE) != 2) { }   // another thread is converting
}
#else
static inline void kama__argv_ensure(void) { }
#endif
// `kama run` of an iOS app (KR-281 decision 10c): neither `simctl launch` nor `devicectl` reports how an app ended, so
// the run names a file in $KAMA_EXIT_STATUS_FILE and the program leaves its status there, in its own temporary
// directory ($TMPDIR, the app container's tmp/), when `main` returns or std::app's `quit` runs; `kama run` reads it back
// from the container. Only `kama run` sets the variable, so a shipped app writes nothing. Elsewhere it is the status.
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__APPLE__) && TARGET_OS_IOS
static inline int kama__exit_status(int code) {
    extern char* getenv(const char*);
    const char* name = getenv("KAMA_EXIT_STATUS_FILE");
    const char* dir = getenv("TMPDIR");
    if (name && *name && dir && *dir) {
        char path[1024];
        const int n = snprintf(path, sizeof path, "%s/%s", dir, name);
        FILE* f = n > 0 && (size_t)n < sizeof path ? fopen(path, "w") : (FILE*)0;
        if (f) { fprintf(f, "%d\n", code); fclose(f); }
    }
    return code;
}
#else
#define kama__exit_status(code) (code)
#endif
// The process's run, the platform seam `KAMA_PLATFORM_RUN`: the generated `main` stashes argv and hands everything
// else, kama's own start-up and the program, to this, and returns what it returns. A platform whose runtime must start
// before any code and stop after it (the GDK's `XGameRuntimeInitialize`) wraps the call, as SDL's `SDL_RunApp` does on
// the GDK. A program that ends through `exit` (`std::process::exit`) leaves through the C runtime, past the wrapper's
// return; a platform that must stop there registers it with `atexit`.
#if defined(KAMA_PLATFORM_RUN)
int kama_platform_run(int argc, char** argv, int (*program)(int argc, char** argv));
#else
static inline int kama_platform_run(int argc, char** argv, int (*program)(int argc, char** argv)) { return program(argc, argv); }
#endif
static inline int  kama_args_count(void) { kama__argv_ensure(); return kama_argc > 1 ? kama_argc - 1 : 0; }   // drop argv[0]
// The i-th user arg (0-based over argv[1..argc)) as a FRESH owned kama_string; out-of-range -> "".
static inline kama_string kama_args_at(int i) {
    if (i < 0 || i >= kama_args_count()) return kama_string_lit("", 0);
    extern size_t strlen(const char*);
    const char* a = kama_argv[i + 1];
    return kama_string_from_raw((const uint8_t*)a, 0, (int32_t)strlen(a));
}
// The raw invocation — argv[0] VERBATIM (exactly how the program was launched: `./app`, `/usr/bin/app`,
// or a bare `app`), as a fresh owned copy; 1 if present, else 0 + "". The unmodified string, for
// fidelity/logging or code ported from Go's os.Args[0] / Rust's args().next(). basename -> program_name;
// resolved path -> program_path.
static inline int kama_program_invocation(kama_string* out) {
    kama__argv_ensure();
    if (kama_argc < 1 || !kama_argv[0]) { *out = kama_string_lit("", 0); return 0; }
    extern size_t strlen(const char*);
    *out = kama_string_from_raw((const uint8_t*)kama_argv[0], 0, (int32_t)strlen(kama_argv[0]));
    return 1;
}
// The program name — the basename of argv[0] (the last path segment, splitting on BOTH '/' and '\\' so it
// is correct cross-platform), as a fresh owned copy; 1 if present, else 0 + "". This is "the name the
// program was invoked as" (usage messages, busybox-style applet dispatch): `/usr/bin/app` -> `app`,
// `.\app.exe` -> `app.exe`, a bare `app` -> `app`.
static inline int kama_program_name(kama_string* out) {
    kama__argv_ensure();
    if (kama_argc < 1 || !kama_argv[0]) { *out = kama_string_lit("", 0); return 0; }
    extern size_t strlen(const char*);
    const char* a = kama_argv[0];
    size_t len = strlen(a), start = 0;
    for (size_t i = 0; i < len; ++i) { if (a[i] == '/' || a[i] == '\\') start = i + 1; }
    *out = kama_string_from_raw((const uint8_t*)(a + start), 0, (int32_t)(len - start));
    return 1;
}
// The OS-RESOLVED absolute path to the running executable (NOT argv[0] — that is unreliable: a PATH launch
// passes a bare name and a caller can spoof it). Reliable on the hosted desktop/server platforms; returns 0
// (-> None in kama) where there is no such notion or no portable query — wasm (runs in a JS/browser host),
// bare metal (the embedded stub below), and any platform without a branch here. Models the driver's selfExePath
// (kama.driver.cpp): _get_pgmptr / readlink /proc/self/exe / _NSGetExecutablePath, each declared at block scope so no
// platform header leaks. A platform port answers it itself through the seam `KAMA_PLATFORM_PROGRAM_PATH`: 1 with an
// owned string in `*out`, or 0 with `*out` empty.
#if defined(KAMA_PLATFORM_PROGRAM_PATH)
int kama_program_path(kama_string* out);
#else
#if defined(_WIN32)
struct HINSTANCE__;   // HMODULE's pointee — the tag <windows.h> defines, so a later include agrees with the declaration below
#endif
static inline int kama_program_path(kama_string* out) {
#if defined(__EMSCRIPTEN__)
    (void)out; *out = kama_string_lit("", 0); return 0;   // wasm host: no executable path
#elif defined(_WIN32)
    // GetModuleFileNameW, converted to UTF-8 — the narrow _get_pgmptr is the ANSI re-encoding of this
    // path (and its wide twin _wget_pgmptr is not in mingw-w64's UCRT import library at all). 32767 is
    // the NT path ceiling, so one heap buffer of that size never truncates.
    extern unsigned long __stdcall GetModuleFileNameW(struct HINSTANCE__*, wchar_t*, unsigned long);
    extern int __stdcall WideCharToMultiByte(unsigned, unsigned long, const wchar_t*, int, char*, int, const char*, int*);
    wchar_t* w = (wchar_t*)kama_alloc(32768u * sizeof(wchar_t), _Alignof(wchar_t));
    unsigned long got = GetModuleFileNameW((struct HINSTANCE__*)0, w, 32768u);
    int n = (got > 0 && got < 32768u) ? WideCharToMultiByte(65001u, 0, w, -1, (char*)0, 0, (const char*)0, (int*)0) : 0;
    if (n > 1) {
        char* s = kama__str_alloc((size_t)n);
        WideCharToMultiByte(65001u, 0, w, -1, s, n, (const char*)0, (int*)0);
        out->kama_data = s; out->kama_len = (size_t)n - 1; out->kama_cap = (size_t)n;                     // the from_raw shape
        kama_free(w, 32768u * sizeof(wchar_t), _Alignof(wchar_t)); return 1;
    }
    kama_free(w, 32768u * sizeof(wchar_t), _Alignof(wchar_t)); *out = kama_string_lit("", 0); return 0;
#elif defined(__linux__)
    extern long readlink(const char*, char*, size_t);   // ssize_t; does not NUL-terminate
    char buf[4096];
    long n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n > 0 && n < (long)sizeof buf) { *out = kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)n); return 1; }
    *out = kama_string_lit("", 0); return 0;
#elif defined(__APPLE__)
    extern int _NSGetExecutablePath(char*, unsigned int*);   // <mach-o/dyld.h>; NUL-terminates on success
    extern size_t strlen(const char*);
    char buf[4096]; unsigned int sz = sizeof buf;
    if (_NSGetExecutablePath(buf, &sz) == 0) { *out = kama_string_from_raw((const uint8_t*)buf, 0, (int32_t)strlen(buf)); return 1; }
    *out = kama_string_lit("", 0); return 0;
#else
    (void)out; *out = kama_string_lit("", 0); return 0;   // no portable query on this platform
#endif
}
#endif // KAMA_PLATFORM_PROGRAM_PATH
// Look up env var `name` (a NUL-terminated C string). Writes an OWNED copy to *out and returns 1 if set,
// else leaves *out = "" and returns 0.
static inline int kama_env_lookup(const char* name, kama_string* out) {
#if defined(_WIN32)
    // Wide, then UTF-8 — getenv's value is the ANSI re-encoding of the same block (see kama_args_init).
    extern int __stdcall MultiByteToWideChar(unsigned, unsigned long, const char*, int, wchar_t*, int);
    extern int __stdcall WideCharToMultiByte(unsigned, unsigned long, const wchar_t*, int, char*, int, const char*, int*);
    extern unsigned long __stdcall GetEnvironmentVariableW(const wchar_t*, wchar_t*, unsigned long);
    *out = kama_string_lit("", 0);
    int wn = MultiByteToWideChar(65001u, 0, name, -1, (wchar_t*)0, 0);
    if (wn <= 0) return 0;
    wchar_t* wname = (wchar_t*)kama_alloc((size_t)wn * sizeof(wchar_t), _Alignof(wchar_t));
    MultiByteToWideChar(65001u, 0, name, -1, wname, wn);
    unsigned long need = GetEnvironmentVariableW(wname, (wchar_t*)0, 0);            // incl. NUL; 0 = unset
    if (need == 0) { kama_free(wname, (size_t)wn * sizeof(wchar_t), _Alignof(wchar_t)); return 0; }
    wchar_t* wval = (wchar_t*)kama_alloc((size_t)need * sizeof(wchar_t), _Alignof(wchar_t));
    unsigned long got = GetEnvironmentVariableW(wname, wval, need);
    kama_free(wname, (size_t)wn * sizeof(wchar_t), _Alignof(wchar_t));
    int n = (got > 0 && got < need) ? WideCharToMultiByte(65001u, 0, wval, -1, (char*)0, 0, (const char*)0, (int*)0) : 0;
    if (n > 0) {
        char* s = kama__str_alloc((size_t)n);
        WideCharToMultiByte(65001u, 0, wval, -1, s, n, (const char*)0, (int*)0);
        out->kama_data = s; out->kama_len = (size_t)n - 1; out->kama_cap = (size_t)n;                 // the from_raw shape
    }
    kama_free(wval, (size_t)need * sizeof(wchar_t), _Alignof(wchar_t));
    return n > 0;
#else
    extern char* getenv(const char*);
    extern size_t strlen(const char*);
    const char* v = getenv(name);
    if (!v) { *out = kama_string_lit("", 0); return 0; }
    *out = kama_string_from_raw((const uint8_t*)v, 0, (int32_t)strlen(v));
    return 1;
#endif
}
#else
// Freestanding: no argv, no environ, no executable path. Stubs so the prelude surface still COMPILES on
// --target embedded (args() -> empty, programInvocation()/programName()/programPath()/env() -> None) with
// zero libc linkage — same discipline as kama_panic's embedded arm.
static inline void        kama_args_init(int argc, char** argv) { (void)argc; (void)argv; }
static inline int         kama_args_count(void) { return 0; }
static inline kama_string kama_args_at(int i) { (void)i; return kama_string_lit("", 0); }
static inline int         kama_program_invocation(kama_string* out) { *out = kama_string_lit("", 0); return 0; }
static inline int         kama_program_name(kama_string* out) { *out = kama_string_lit("", 0); return 0; }
static inline int         kama_program_path(kama_string* out) { *out = kama_string_lit("", 0); return 0; }
static inline int         kama_env_lookup(const char* name, kama_string* out) { (void)name; *out = kama_string_lit("", 0); return 0; }
#endif

#endif // KAMA_RUNTIME_H
