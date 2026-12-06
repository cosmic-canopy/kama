/* The package's own C includes the package's `cb.kama.h`, though the program's header has the same name. */
#include "cb.h"
#include "cb.kama.h"

/* The program's `expose fn two` is `cb_two`. The package's header leaves it out; were the program's found here
   instead, this would not compile ("static declaration follows non-static declaration"). */
static double cb_two(double x) { return x; }

int32_t vcb_c_run(void) { return cb_tick() * 9 + (int32_t)cb_two(4.0); }   /* 36 + 4 */
