#pragma once
#if __has_include("config.h") && !__has_include("beta_none.h")
#include <config.h>
#endif
static inline int beta_here(void) { return UNIT; }
