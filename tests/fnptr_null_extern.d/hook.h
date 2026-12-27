/* A C API that clears its callback with a null pointer, as `signal`, `sqlite3_trace` and most `set_handler`s do. */
#include <stddef.h>
typedef int (*HookFn)(int);
static HookFn hook_fn;
static inline void hook_set(HookFn cb) { hook_fn = cb; }
static inline int hook_fire(int x) { return hook_fn ? hook_fn(x) : 100; }
