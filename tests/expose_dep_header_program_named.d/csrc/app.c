/* The program's own C, and the program's header: it declares the program's `two`, which the package's leaves out. */
#include "app.h"
#include "cb.kama.h"

int32_t app_c(void) { return cb_two() * 2 - 2; }   /* 2 */
