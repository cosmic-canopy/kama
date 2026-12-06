/* A header beside a `csources` entry, named like the C library's. The folders kama adds for the program's own headers
   (each entry's folder, the entry file's, the one a build runs in) are on the quoted include path only (`-iquote`),
   so `#include <math.h>` (the program's C, root.c, std's) never reaches one. Until 0.9.1078 they were `-I`, and each
   replaced the C library's <math.h> in every file of the build. */
#error "csrc/math.h, beside a csources entry, was included in place of the C library's <math.h>"
