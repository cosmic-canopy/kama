#ifndef KAMA_STOP_H
#define KAMA_STOP_H
// kama_stop.h — a request to stop, as one item on a channel: `std::process::stopRequest()` (lib/std/process/stop.kama).
//
// On POSIX a signal handler may do almost nothing, so it writes the signal's number to a pipe. A detached thread waits on the pipe,
// sends the item and ends, and every way a `Receiver` waits is the channel's own. (A `Waker` is no way out of a handler:
// `kevent` is not on POSIX's list of what one may call.)
//
//   - A second request ends the program at once, by that signal: it was told once and has not finished.
//   - A request nobody is left to receive ends it too, so a dropped `Receiver` is the default again.
//   - A signal ignored when the program started stays ignored (`nohup`, a script's `server &`).
//   - Only where kama's own `main` ran: a library's signals are its host's, and `kama_argv` is what `main` sets.
//
// The state is this unit's alone, since only stop.kama declares this header.
#include "kama_channel.h"
#include "kama_os.h"        /* kama_pipe: both ends close-on-exec, made under the fork gate */

#define KAMA__STOP_FAILED      (-1)   /* errno says why */
#define KAMA__STOP_TAKEN       1      /* somebody listens already */
#define KAMA__STOP_UNSUPPORTED 2

#if defined(__EMSCRIPTEN__) || (defined(_WIN32) && !KAMA__WIN_DESKTOP)
static inline int32_t kama_stop_listen(void* ch) { (void)ch; return KAMA__STOP_UNSUPPORTED; }
#elif defined(_WIN32)
// Windows: the console calls this on a thread of its own, so it sends the item itself. FALSE hands the event to the next
// handler, and the last of them, the system's, ends the process: that is the second request, and the one with nobody to
// receive it. Ctrl+C is `Interrupt`; Ctrl+Break, which is what `terminate()` sends, is `Terminate`, and so are the console
// closing, a logoff and a shutdown. After one of those three Windows ends the process as soon as this returns, or a few
// seconds on, so this does not return: the program's own end is what ends the wait. A Ctrl+C the process was started
// without (a group of its own) stays unheard, as an ignored signal does elsewhere.
static int   kama__stop_taken;
static int   kama__stop_seen;
static void* kama__stop_ch;
static BOOL WINAPI kama__stop_on(DWORD what) {
    if (__atomic_fetch_add(&kama__stop_seen, 1, __ATOMIC_ACQ_REL) != 0) return FALSE;
    const uint8_t item = what == CTRL_C_EVENT;   // `StopRequest`: Terminate 0, Interrupt 1
    if (kama_channel_try_send(kama__stop_ch, &item) != 0) return FALSE;
    if (kama_channel_close_sender(kama__stop_ch)) kama_channel_free((kama_channel_t*)kama__stop_ch);
    if (what != CTRL_C_EVENT && what != CTRL_BREAK_EVENT) Sleep(INFINITE);
    return TRUE;
}
static inline int32_t kama_stop_listen(void* ch) {
    if (!kama_argv) return KAMA__STOP_UNSUPPORTED;
    if (__atomic_exchange_n(&kama__stop_taken, 1, __ATOMIC_ACQ_REL)) return KAMA__STOP_TAKEN;
    kama__stop_ch = ch;
    kama_channel_add_sender(ch);
    if (SetConsoleCtrlHandler(kama__stop_on, TRUE)) return 0;
    const DWORD e = GetLastError();
    (void)kama_channel_close_sender(ch);         // the caller's channel stays its own
    __atomic_store_n(&kama__stop_taken, 0, __ATOMIC_RELEASE);
    kama__os_fail(e, EINVAL);
    return KAMA__STOP_FAILED;
}
#else
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

static int   kama__stop_taken;       // somebody listens: set once, for good
static int   kama__stop_seen;        // requests so far
static int   kama__stop_rd = -1, kama__stop_wr = -1;
static pid_t kama__stop_pid;

// End by `sig`, as the default would have. `raise`, not `kill(getpid(), …)`: it is this thread's, so it is delivered before
// it returns, and in a child just forked macOS can still answer the parent's id to `getpid`. PID 1 has no default action,
// so there it returns, and the exit status a shell gives a signal says what happened.
static void kama__stop_die(int sig) {
    struct sigaction dfl;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, NULL);
    sigset_t one;
    sigemptyset(&one); sigaddset(&one, sig);
    pthread_sigmask(SIG_UNBLOCK, &one, NULL);
    raise(sig);
    _exit(128 + sig);
}
static void kama__stop_on(int sig) {
    const int e = errno;
    if (getpid() != kama__stop_pid) kama__stop_die(sig);   // a `fork` in the program's own C: the pipe is the parent's
    if (__atomic_fetch_add(&kama__stop_seen, 1, __ATOMIC_RELAXED) != 0) kama__stop_die(sig);
    const uint8_t b = (uint8_t)sig;
    if (write(kama__stop_wr, &b, 1) != 1) kama__stop_die(sig);
    errno = e;
}
static void* kama__stop_wait(void* ch) {
    uint8_t sig;
    ssize_t n;
    while ((n = read(kama__stop_rd, &sig, 1)) < 0 && errno == EINTR) { }
    if (n != 1) return NULL;   // the program closed a descriptor it does not own
    const uint8_t item = sig == SIGINT;   // `StopRequest`: Terminate 0, Interrupt 1
    if (kama_channel_try_send(ch, &item) != 0) kama__stop_die(sig);
    if (kama_channel_close_sender(ch)) kama_channel_free((kama_channel_t*)ch);   // an item left behind owns nothing
    return NULL;
}

// Send the first request to `ch`, a channel of one `StopRequest`: 0, or one of the answers above.
static inline int32_t kama_stop_listen(void* ch) {
    if (!kama_argv) return KAMA__STOP_UNSUPPORTED;
    if (__atomic_exchange_n(&kama__stop_taken, 1, __ATOMIC_ACQ_REL)) return KAMA__STOP_TAKEN;
    int32_t rd, wr;
    int rc = 0;
    if (kama_pipe(0, &rd, &wr) != 0) rc = errno;
    else {
        kama__stop_rd = rd; kama__stop_wr = wr; kama__stop_pid = getpid();
        kama_channel_add_sender(ch);
        // 256 KiB is above every platform's least (128 KiB on Linux arm64), and only what is touched is ever used. The
        // thread takes no signal: one a program expects is for its own threads.
        pthread_attr_t a;
        pthread_t t;
        sigset_t all, was;
        sigfillset(&all);
        if ((rc = pthread_attr_init(&a)) == 0) {
            (void)pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
            (void)pthread_attr_setstacksize(&a, (size_t)256 << 10);
            pthread_sigmask(SIG_SETMASK, &all, &was);
            rc = pthread_create(&t, &a, kama__stop_wait, ch);
            pthread_sigmask(SIG_SETMASK, &was, NULL);
            pthread_attr_destroy(&a);
        }
        if (rc != 0) { (void)kama_channel_close_sender(ch); close(rd); close(wr); }   // the caller's channel stays its own
    }
    if (rc != 0) { __atomic_store_n(&kama__stop_taken, 0, __ATOMIC_RELEASE); errno = rc; return KAMA__STOP_FAILED; }
    // SA_RESTART: a wait goes on as if no signal came. SA_ONSTACK: a fiber's stack is small, and a thread that runs fibers
    // has a signal stack (kama_fiber.h).
    static const int sigs[2] = { SIGTERM, SIGINT };
    for (int i = 0; i < 2; ++i) {
        struct sigaction on, old;
        if (sigaction(sigs[i], NULL, &old) == 0 && old.sa_handler == SIG_IGN) continue;
        memset(&on, 0, sizeof on);
        on.sa_handler = kama__stop_on;
        on.sa_flags = SA_RESTART | SA_ONSTACK;
        sigemptyset(&on.sa_mask);
        sigaction(sigs[i], &on, NULL);
    }
    return 0;
}
#endif
#endif
