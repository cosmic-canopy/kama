/* A C API whose callback may be absent, in every place one crosses: a struct's field, the same struct behind a pointer,
   an array member, a parameter and a result. Each reads a null pointer as "none". */
#include <stdint.h>
typedef int32_t (*HookFn)(int32_t);
typedef struct Info { void* next; HookFn on; int32_t mode; } Info;
typedef struct Pair { int32_t k; HookFn both[2]; } Pair;

typedef struct Row { int32_t k; HookFn both[2]; } Row;
static inline int32_t c_row(Row r) { return (r.both[0] ? r.both[0](r.k) : 100) + (r.both[1] ? r.both[1](r.k) : 200); }

static inline int32_t c_call(Info i) { return i.on ? i.on(i.mode) : -1; }
static inline int32_t c_call_at(const Info* i) { return i->on ? i->on(i->mode) : -1; }
static inline int32_t c_pair(const Pair* p) { return (p->both[0] ? p->both[0](p->k) : 100) + (p->both[1] ? p->both[1](p->k) : 200); }
static inline int32_t c_direct(HookFn f, int32_t x) { return f ? f(x) : -7; }
static inline HookFn c_pick(int32_t k, HookFn f) { return k ? f : 0; }
static inline void c_clear(Info* i) { i->on = 0; i->mode = 9; }
