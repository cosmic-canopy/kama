/* A C struct with a typed writable pointer, one with a read-only one and one with C's own handle. */
#include <stdint.h>
typedef struct { int32_t* p; int32_t n; } CellC;
typedef struct { const int32_t* p; int32_t n; } RoC;
typedef struct { void* h; int32_t n; } HndC;
static inline void cellPut(CellC c) { c.p[0] = c.p[0] + 1; }
static inline int32_t cellRead(CellC c) { return c.p[0] * c.n; }
static inline int32_t cellAt(const CellC* c) { return c->p[0]; }
static inline int32_t hndRead(HndC c) { return *(int32_t*)c.h; }
