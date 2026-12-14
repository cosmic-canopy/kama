// The C half of tests/secure_heap_os.d: what the OS says about a block, and the limit the fixture lowers.
// Bit 1: the page holding `p` is locked (Windows' working-set Locked bit, Linux's `lo`, Mach's wired count).
// Bit 2: it is kept out of core dumps, where the OS can say so (Linux's `dd`).
int secure_os_state(void* p);
// 1 when a lock limit does not bind this process (root has CAP_IPC_LOCK on Linux); 0 otherwise, and on Windows.
int secure_os_privileged(void);
// POSIX: `hard` 0 sets the soft RLIMIT_MEMLOCK to 0 and keeps the hard limit; 1 sets both to 0, which an unprivileged
// process cannot undo. 0 on success. Windows: -1.
int secure_os_lower(int hard);
// 1 when this build runs under a sanitizer. Each one's runtime takes `mlock` over and does nothing with it
// ("AddressSanitizer ignores mlock/mlockall/munlock/munlockall", and ThreadSanitizer and MemorySanitizer say the same),
// so no page is ever locked and no lock limit is ever reached.
int secure_os_sanitized(void);
