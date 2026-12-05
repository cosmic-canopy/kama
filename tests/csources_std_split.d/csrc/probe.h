/* Included by BOTH translation units: `gnu.c` (a `csources` entry, compiled as GNU C) and kama's own
   generated C (through `extern "probe.h"`, compiled as ISO C11), so each TU reports the mode it was actually
   compiled in. GNU C's `typeof` keyword is what tells the two apart: in ISO C11 it is an ordinary identifier.
   `__STRICT_ANSI__` does not, on every target: clang defines it under neither mode on the MSVC ABI, whose
   compatibility mode is always on (measured, clang 23). */
#ifndef KAMA_TEST_PROBE_H
#define KAMA_TEST_PROBE_H
#if __is_identifier(typeof)
#define KAMA_TEST_THIS_TU_IS_ISO 1
#else
#define KAMA_TEST_THIS_TU_IS_ISO 0
#endif
static inline int kama_test_kama_tu_is_iso(void) { return KAMA_TEST_THIS_TU_IS_ISO; }
int kama_test_csources_tu_is_iso(void);
#endif
