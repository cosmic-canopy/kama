/* A `cflags` entry gated on the C compiler's family reaches this unit only when the compiler that builds it is of
   that family (KR-483), so the macro the gate passes must agree with the compiler's own: clang (and emcc, zig cc,
   Apple's clang) sets `__clang__`, gcc sets `__GNUC__` alone. 42 when they agree, on whichever compiler a leg uses.
   `-fbracket-depth` is clang's, which gcc refuses by name: under gcc the build fails unless the gate held it back. */
#include "family.h"

#if defined(__clang__)
#  define KAMA_TEST_WANT 1
#elif defined(__GNUC__)
#  define KAMA_TEST_WANT 2
#else
#  define KAMA_TEST_WANT 0
#endif
#ifndef KAMA_TEST_FAM
#  define KAMA_TEST_FAM (-1)
#endif
/* `!CC_GCC` holds exactly where the compiler is not gcc. */
#if defined(__clang__) == defined(KAMA_TEST_NOT_GCC)
#  define KAMA_TEST_NEG_OK 1
#else
#  define KAMA_TEST_NEG_OK 0
#endif

int kama_test_family(void) { return KAMA_TEST_FAM == KAMA_TEST_WANT && KAMA_TEST_NEG_OK ? 42 : 1; }
