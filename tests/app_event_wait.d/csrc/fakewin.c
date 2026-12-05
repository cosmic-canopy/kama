#include "fakewin.h"
#include <time.h>

/* A lock, a condvar and a deadline on each OS's own: Win32's on both Windows ABIs, as kama's runtime takes them
   (kama_channel.h), since the MSVC ABI has no pthreads; pthreads elsewhere. A timed wait answers false once its
   deadline has passed. */
#if defined(_WIN32)
#include <windows.h>
typedef SRWLOCK fw_mutex;
typedef CONDITION_VARIABLE fw_cond;
typedef ULONGLONG fw_deadline;   /* GetTickCount64's milliseconds */
#define FW_MUTEX_INIT SRWLOCK_INIT
#define FW_COND_INIT CONDITION_VARIABLE_INIT
static inline void fw_lock(fw_mutex* m) { AcquireSRWLockExclusive(m); }
static inline void fw_unlock(fw_mutex* m) { ReleaseSRWLockExclusive(m); }
static inline void fw_signal(fw_cond* c) { WakeConditionVariable(c); }
static inline void fw_wait(fw_cond* c, fw_mutex* m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }
static inline fw_deadline fw_after(int64_t ns) { return GetTickCount64() + (ULONGLONG)((ns + 999999) / 1000000); }
static inline bool fw_wait_until(fw_cond* c, fw_mutex* m, fw_deadline at) {
    const ULONGLONG now = GetTickCount64();
    if (now >= at) return false;
    return SleepConditionVariableSRW(c, m, (DWORD)(at - now), 0) || GetLastError() != ERROR_TIMEOUT;
}
#else
#include <pthread.h>
typedef pthread_mutex_t fw_mutex;
typedef pthread_cond_t fw_cond;
typedef struct timespec fw_deadline;
#define FW_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define FW_COND_INIT PTHREAD_COND_INITIALIZER
static inline void fw_lock(fw_mutex* m) { pthread_mutex_lock(m); }
static inline void fw_unlock(fw_mutex* m) { pthread_mutex_unlock(m); }
static inline void fw_signal(fw_cond* c) { pthread_cond_signal(c); }
static inline void fw_wait(fw_cond* c, fw_mutex* m) { pthread_cond_wait(c, m); }
static inline fw_deadline fw_after(int64_t ns) {
    struct timespec at;
    clock_gettime(CLOCK_REALTIME, &at);
    at.tv_sec += (time_t)(ns / 1000000000); at.tv_nsec += (long)(ns % 1000000000);
    if (at.tv_nsec >= 1000000000) { at.tv_sec += 1; at.tv_nsec -= 1000000000; }
    return at;
}
static inline bool fw_wait_until(fw_cond* c, fw_mutex* m, fw_deadline at) { return pthread_cond_timedwait(c, m, &at) == 0; }
#endif

static fw_mutex m = FW_MUTEX_INIT;
static fw_cond c = FW_COND_INIT;
static int posted, withDeadline, forever_, posts;

void fakewin_wait(int64_t ns, bool forever) {
    fw_lock(&m);
    if (forever) ++forever_; else ++withDeadline;
    if (ns < 0) ns = 0;
    const fw_deadline at = fw_after(ns);
    while (!posted) {
        if (forever) fw_wait(&c, &m);
        else if (!fw_wait_until(&c, &m, at)) break;   /* the timeout: an event loop's wait returns */
    }
    posted = 0;
    fw_unlock(&m);
}
void fakewin_post(void) { fw_lock(&m); posted = 1; ++posts; fw_signal(&c); fw_unlock(&m); }
int32_t fakewin_waits_with_deadline(void) { fw_lock(&m); int v = withDeadline; fw_unlock(&m); return v; }
int32_t fakewin_waits_forever(void) { fw_lock(&m); int v = forever_; fw_unlock(&m); return v; }
int32_t fakewin_posts(void) { fw_lock(&m); int v = posts; fw_unlock(&m); return v; }
