/* `<math.h>` from a source whose own folder holds a `math.h`: the includer's folder is searched for `"…"` alone. */
#include <math.h>
#include "root.h"

int kama_test_root(int x) { return (int)sqrt((double)x); }
